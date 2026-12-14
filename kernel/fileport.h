// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <sys/resource.h>

#include <cstdint>
#include <cerrno>
#include <fcntl.h>

namespace idroid::fileport {

// High host descriptors must fit before log initialization and the first fork.
inline constexpr int kPrivate = 2000;
inline constexpr rlim_t kOpenFiles = 32768;
bool raise_open_files(rlimit& was, rlimit& now);
bool is_endpoint(int fd);
// Native-private channels registered exactly once before any guest fork.
// No entire descriptor range is reserved; native callers still own their fd.
bool register_native_endpoint(int fd);
bool is_native_endpoint(int fd);

// Portable exact registry, immutable after pre-fork setup. Tests exercise this
// same implementation without importing arm64 signal/ucontext internals.
namespace detail {
struct NativeEndpoints {
  int fds[8]{};
  unsigned count = 0;
  bool contains(int fd) const {
    for (unsigned i = 0; i < count; ++i) if (fds[i] == fd) return true;
    return false;
  }
  bool add(int fd) {
    if (fd < kPrivate || fcntl(fd, F_GETFD) < 0) return false;
    if (contains(fd)) return true;
    if (count == 8) { errno = ENOSPC; return false; }
    fds[count++] = fd;
    return true;
  }
};
}

// Called once before the first guest fork. Pidfd hosts need no relay.
void init(bool try_pidfd = true);
void before_fork();
void after_fork(bool child);
void collect();

// Keep an open file description for a Mach fileport, or return 0 with errno set.
uint64_t keep(int fd);
int copy(uint64_t key);
void port_gone(uint64_t key);

}  // namespace idroid::fileport
