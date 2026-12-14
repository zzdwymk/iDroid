// SPDX-License-Identifier: GPL-3.0-or-later

// Portable host-only link boundary: fileport.cpp imports the fixed Android ARM64
// signal/ucontext layout. Reuse its exact production NativeEndpoints registry,
// with real fcntl validation, for socket guard tests on other Linux hosts.
// No fileport transport, keep/copy, guest signal, or always-false guard is supplied.
// The NDK host runner links kernel/fileport.cpp instead of this translation unit.
#include "../../kernel/fileport.h"

namespace idroid::fileport {
namespace {
detail::NativeEndpoints native;
}
bool register_native_endpoint(int fd) { return native.add(fd); }
bool is_native_endpoint(int fd) { return native.contains(fd); }
}  // namespace idroid::fileport

#ifdef IDROID_CONNECTIVITY_PORTABLE_LOCK
// Standalone non-arm64 socket run only: the NECP test needs a process-shared
// lock, but shm.cpp uses ARM counter/yield instructions. This futex lock fixture
// does not claim to exercise the production owner-death recovery or allocator.
#include "../../kernel/shm.h"
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace idroid::shm {
void Lock::lock() {
  uint32_t zero = 0;
  while (!s_.compare_exchange_weak(zero, 1, std::memory_order_acquire)) {
    zero = 0;
    syscall(SYS_futex, &s_, FUTEX_WAIT, 1, nullptr, nullptr, 0);
  }
}
void Lock::unlock() {
  s_.store(0, std::memory_order_release);
  syscall(SYS_futex, &s_, FUTEX_WAKE, 1, nullptr, nullptr, 0);
}
}  // namespace idroid::shm
#endif
