// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdint.h>
#include <time.h>

// Diagnostic clocks only: wall time includes sleep and scheduling; CPU is this
// calling thread, never the library's worker threads or the GPU. -1 is unknown.
namespace phase2 {
struct Stamp { int64_t wall = -1, cpu = -1; };
inline int64_t clock_ns(clockid_t clock) {
  timespec ts{};
  return clock_gettime(clock, &ts) == 0 ? int64_t{ts.tv_sec} * 1000000000 + ts.tv_nsec : -1;
}
inline Stamp now() { return {clock_ns(CLOCK_MONOTONIC), clock_ns(CLOCK_THREAD_CPUTIME_ID)}; }
// The two clocks are sampled sequentially, not atomically.
template <typename Read> inline Stamp sample(bool enabled, Read read) { return enabled ? read() : Stamp{}; }
inline int64_t delta(int64_t start, int64_t end) { return start >= 0 && end >= start ? end - start : -1; }
inline Stamp between(Stamp start, Stamp end) { return {delta(start.wall, end.wall), delta(start.cpu, end.cpu)}; }
struct Lifecycle {
  Stamp began, post_lock{0, 0}, ring_room{0, 0}, publish{0, 0}, reply_wait{0, 0};
  uint32_t type = 0, reply_type = 0;
  uint64_t object = 0, seqno = 0;
  const char* route = "rejected";
};
}  // namespace phase2
