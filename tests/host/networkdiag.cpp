// SPDX-License-Identifier: GPL-3.0-or-later
// Explicit app-UID diagnostic: one public DNS lookup, zero-data endpoint check,
// and the installed guest daemon's existing IPv4/DNS/HTTPS check. No boot/install.
#include "dns_resolver.hpp"
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static constexpr const char* kHome = "/data/user/0/dev.idroid.panel/files";

static int android_dns(size_t* count) {
  *count = 0;
  int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) return errno;
  timeval timeout{5, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
  sockaddr_un endpoint{};
  endpoint.sun_family = AF_UNIX;
  std::strcpy(endpoint.sun_path, "/dev/socket/dnsproxyd");
  int error = 0;
  if (connect(fd, reinterpret_cast<sockaddr*>(&endpoint), sizeof endpoint)) error = errno;
  else {
    const char query[] = "getaddrinfo example.com. ^ 0 2 1 6 0";
    error = idroid::dns::send_exact(fd, query, sizeof query);
    uint8_t addresses[64];
    size_t bytes = 0;
    if (!error) error = idroid::dns::read_android([fd](void* p, size_t n) {
      return idroid::dns::read_exact(fd, p, n);
    }, addresses, sizeof addresses, &bytes);
    if (!error) *count = bytes / 4;
  }
  close(fd);
  return error;
}

static int dns_endpoint() {
  int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  if (fd < 0) return errno;
  sockaddr_un endpoint{};
  endpoint.sun_family = AF_UNIX;
  std::snprintf(endpoint.sun_path, sizeof endpoint.sun_path, "%s/.ikernel-shm/udp53", kHome);
  int error = connect(fd, reinterpret_cast<sockaddr*>(&endpoint),
      static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + std::strlen(endpoint.sun_path) + 1)) ? errno : 0;
  close(fd); // No datagram or new pathname is created.
  return error;
}

static int64_t monotonic_ms() {
  timespec t{};
  if (clock_gettime(CLOCK_MONOTONIC, &t)) return -1;
  return static_cast<int64_t>(t.tv_sec) * 1000 + t.tv_nsec / 1000000;
}

static int guest_check(char (&stages)[4]) {
  stages[0] = 0;
  char path[128], fifo_path[128];
  std::snprintf(path, sizeof path, "%s/network-check.report", kHome);
  std::snprintf(fifo_path, sizeof fifo_path, "%s/quick-actions.fifo", kHome);
  // Match NetworkCheck.java: leave a concurrent user's existing report untouched.
  int report = open(path, O_CREAT | O_EXCL | O_RDONLY | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (report < 0) return errno;
  struct stat owned{};
  int error = fstat(report, &owned) ? errno : 0;
  if (!error && (!S_ISREG(owned.st_mode) || owned.st_uid != getuid() || owned.st_nlink != 1)) error = EACCES;
  int fifo = -1;
  if (!error) {
    fifo = open(fifo_path, O_WRONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fifo < 0) error = errno;
  }
  if (!error) {
    struct stat st{};
    if (fstat(fifo, &st)) error = errno;
    else if (!S_ISFIFO(st.st_mode) || st.st_uid != getuid() || (st.st_mode & 0077)) error = EACCES;
    else if (write(fifo, "D", 1) != 1) error = errno ? errno : EIO;
  }
  if (fifo >= 0) close(fifo);
  int64_t start = monotonic_ms();
  size_t used = 0;
  if (!error && start < 0) error = EIO;
  while (!error && used < 3) {
    ssize_t n = read(report, stages + used, 3 - used);
    if (n < 0 && errno != EINTR) { error = errno; break; }
    if (n > 0) used += static_cast<size_t>(n);
    stages[used] = 0;
    if (used && stages[0] == 'B') { error = EBUSY; break; }
    if (used == 3 || (used == 2 && stages[1] != '+')) break;
    int64_t now = monotonic_ms();
    if (now < 0 || now < start) { error = EIO; break; }
    if (now - start >= 22000) { error = ETIMEDOUT; break; }
    usleep(150000);
  }
  // Verify this absolute target still names our own inode before removing it.
  // A replacement/late Android check is never unlinked; open guest FDs stay valid.
  struct stat current{};
  if (!lstat(path, &current) && S_ISREG(current.st_mode) && current.st_uid == getuid()
      && current.st_dev == owned.st_dev && current.st_ino == owned.st_ino) {
    if (unlink(path) && !error) error = errno;
  }
  close(report);
  return error;
}

int main(int argc, char** argv) {
  const bool guest_only = argc == 2 && !std::strcmp(argv[1], "--guest-only");
  if (argc != 1 && !guest_only) {
    std::fprintf(stderr, "usage: networkdiag [--guest-only]\n");
    return 2;
  }
  char selection[128];
  std::snprintf(selection, sizeof selection, "%s/device", kHome);
  struct stat st{};
  if (!lstat(selection, &st) || errno != ENOENT) {
    std::fprintf(stderr, "Phone-only probe: explicit device selection is present or unreadable; refusing.\n");
    return 2;
  }
  // An independent allowed guest check, not a retry/fallback of a denied endpoint.
  // This branch never calls android_dns() or dns_endpoint().
  if (guest_only) {
    char stages[4];
    const int error = guest_check(stages);
    std::printf("installed_guest_check: errno=%d stages=%s (+ success, - failure, S TLS, H HTTP, T timeout)\n", error, stages);
    return error || std::strcmp(stages, "+++") ? 1 : 0;
  }
  size_t count = 0;
  int dns_error = android_dns(&count);
  int endpoint_error = dns_endpoint();
  char stages[4];
  int guest_error = guest_check(stages);
  std::printf("android_dns: errno=%d ipv4_records=%zu\n", dns_error, count);
  std::printf("private_dns_endpoint: errno=%d (zero-data connect only)\n", endpoint_error);
  std::printf("installed_guest_check: errno=%d stages=%s (+ success, - failure, S TLS, H HTTP, T timeout)\n", guest_error, stages);
  return dns_error || !count || endpoint_error || guest_error || std::strcmp(stages, "+++") ? 1 : 0;
}
