// SPDX-License-Identifier: GPL-3.0-or-later

// Run as a launchd job with idroid-dns, configd and mDNSResponder. Diagnose
// libc, the Android resolver sysctl and the local UDP bridge independently.
// No HTTP connection is made. See docs/architecture.md.
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <unistd.h>

static ssize_t exchange(int fd, const uint8_t* request, size_t size, uint8_t* response) {
  struct sockaddr_in server = {.sin_len = sizeof server, .sin_family = AF_INET, .sin_port = htons(53),
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
  if (sendto(fd, request, size, 0, (struct sockaddr*)&server, sizeof server) != (ssize_t)size) {
    printf("UDP send: %s\n", strerror(errno));
    return -1;
  }
  struct pollfd ready = {.fd = fd, .events = POLLIN};
  int result;
  do { result = poll(&ready, 1, 15000); } while (result < 0 && errno == EINTR);
  if (result != 1 || !(ready.revents & POLLIN)) {
    printf("UDP wait: %s\n", result == 0 ? "timeout" : strerror(errno));
    return -1;
  }
  ssize_t n = recv(fd, response, 512, 0);
  if (n < 12 || memcmp(request, response, 2) || !(response[2] & 0x80)) {
    puts("UDP response: malformed or wrong transaction");
    return -1;
  }
  return n;
}

// AAAA has no records; labels that cannot pass verbatim must receive FORMERR.
static int query(int fd, uint8_t middle, int rcode) {
  static uint8_t transaction = 0;
  uint8_t request[] = {0x12, ++transaction, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0,
                       3, 'a', middle, 'b', 0, 0, rcode ? 1 : 28, 0, 1};
  uint8_t response[512];
  ssize_t n = exchange(fd, request, sizeof request, response);
  int ok = n == (rcode ? 12 : (ssize_t)sizeof request) && (response[3] & 15) == rcode &&
           response[5] == !rcode && !response[6] && !response[7];
  printf("UDP framing label=0x%02x expected_rcode=%d: %s\n", middle, rcode, ok ? "ok" : "FAILED");
  return ok;
}

static int udp_lookup(int fd, const char* name) {
  uint8_t request[512] = {0x56, 0x78, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0};
  size_t len = 12, name_len = strlen(name);
  if (name_len && name[name_len - 1] == '.') --name_len;
  if (!name_len || name_len > 253) return 0;
  for (size_t at = 0; at < name_len;) {
    size_t end = at;
    while (end < name_len && name[end] != '.') ++end;
    size_t label = end - at;
    if (!label || label > 63) return 0;
    request[len++] = (uint8_t)label;
    memcpy(request + len, name + at, label);
    len += label;
    at = end + 1;
  }
  request[len++] = 0;
  request[len++] = 0; request[len++] = 1;
  request[len++] = 0; request[len++] = 1;
  uint8_t response[512];
  ssize_t n = exchange(fd, request, len, response);
  if (n < 0) return 0;
  int rcode = response[3] & 15;
  printf("UDP A(%s): rcode=%d answers=%u%s\n", name, rcode,
         (unsigned)(response[6] << 8 | response[7]),
         rcode == 2 ? " SERVFAIL (resolver/transport failure)" : rcode == 3 ? " NXDOMAIN" : "");
  if (rcode || (response[2] & 2) || !response[7] || n < (ssize_t)len + 16 ||
      memcmp(request + 12, response + 12, len - 12)) return 0;
  const uint8_t* rr = response + len;
  if (rr[0] != 0xc0 || rr[1] != 12 || rr[2] || rr[3] != 1 || rr[4] || rr[5] != 1 ||
      rr[10] || rr[11] != 4) return 0;
  char ip[INET_ADDRSTRLEN];
  if (!inet_ntop(AF_INET, rr + 12, ip, sizeof ip)) return 0;
  printf("UDP A(%s): %s\n", name, ip);
  return 1;
}

int main(int argc, char** argv) {
  const char* name = argc > 1 ? argv[1] : "example.com.";
  setvbuf(stdout, NULL, _IONBF, 0);
  if (argc > 2) sleep((unsigned)atoi(argv[2]));
  // libc remains first: a direct query must not hide a failure to start at boot.
  struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *list = NULL;
  int err = getaddrinfo(name, NULL, &hints, &list);
  int libc_ok = 0;
  if (!err && list && list->ai_family == AF_INET && list->ai_addr) {
    char ip[INET_ADDRSTRLEN];
    struct sockaddr_in* addr = (struct sockaddr_in*)list->ai_addr;
    libc_ok = addr->sin_addr.s_addr && inet_ntop(AF_INET, &addr->sin_addr, ip, sizeof ip);
    if (libc_ok) printf("libc getaddrinfo(%s): %s\n", name, ip);
  }
  if (!libc_ok) printf("libc getaddrinfo(%s): %s\n", name, err ? gai_strerror(err) : "no IPv4 result");
  if (list) freeaddrinfo(list);

  uint32_t addresses[16];
  size_t bytes = sizeof addresses;
  int kernel_error = sysctlbyname("net.idroid.resolve4", addresses, &bytes, (void*)name, strlen(name)) ? errno : 0;
  int kernel_ok = !kernel_error && bytes >= 4 && bytes <= sizeof addresses && !(bytes % 4);
  if (kernel_error) printf("kernel resolve4(%s): errno=%d %s\n", name, kernel_error, strerror(kernel_error));
  else printf("kernel resolve4(%s): %zu bytes%s\n", name, bytes, bytes ? "" : " NO_DATA");
  if (kernel_ok) {
    char ip[INET_ADDRSTRLEN];
    if (inet_ntop(AF_INET, addresses, ip, sizeof ip)) printf("kernel resolve4(%s): %s\n", name, ip);
  }

  int fd = socket(AF_INET, SOCK_DGRAM, 0);
  int udp_ok = 0, framing_ok = fd >= 0;
  if (fd < 0) printf("UDP socket: %s\n", strerror(errno));
  else {
    udp_ok = udp_lookup(fd, name);
    const uint8_t labels[] = {'z', '.', 0, '"', '\\', ' '};
    for (size_t i = 0; i < sizeof labels; ++i)
      if (!query(fd, labels[i], i ? 1 : 0)) framing_ok = 0;
    close(fd);
  }
  printf("stages: libc=%s kernel=%s UDP=%s framing=%s\n", libc_ok ? "ok" : "FAILED",
         kernel_ok ? "ok" : "FAILED", udp_ok ? "ok" : "FAILED", framing_ok ? "ok" : "FAILED");
  int ok = libc_ok && kernel_ok && udp_ok && framing_ok;
  puts(ok ? "done" : "FAILED");
  return !ok;
}
