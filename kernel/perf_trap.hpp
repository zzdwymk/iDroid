// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Opt-in handler-local timing. No allocation, locks, stdio, or guest memory access.
// Config is set before guest threads start, and is then immutable.
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <signal.h>
#include <time.h>

namespace idroid::trap::perf {
inline constexpr unsigned kMaxIds = 8;
inline constexpr unsigned kMaxRecords = 4096;
struct Config {
  int32_t ids[kMaxIds]{};
  unsigned count = 0;
  unsigned limit = 64;
};

// Grammar: negative numeric trap IDs, optionally followed by :record-limit.
// Reject zero/positive IDs, duplicates, trailing junk and overflow; leave out unchanged.
inline bool parse(const char* text, Config& out) {
  Config next{};
  const char* p = text;
  if (!p || !*p) return false;
  for (;;) {
    if (*p++ != '-' || *p < '0' || *p > '9' || next.count == kMaxIds) return false;
    uint64_t value = 0;
    do {
      value = value * 10 + static_cast<unsigned>(*p++ - '0');
      if (value > INT32_MAX) return false;
    } while (*p >= '0' && *p <= '9');
    if (!value) return false;
    int32_t id = -static_cast<int32_t>(value);
    for (unsigned i = 0; i < next.count; ++i) if (next.ids[i] == id) return false;
    next.ids[next.count++] = id;
    if (*p != ',') break;
    ++p;
  }
  if (*p == ':') {
    ++p;
    if (*p < '0' || *p > '9') return false;
    unsigned value = 0;
    do {
      value = value * 10 + static_cast<unsigned>(*p++ - '0');
      if (value > kMaxRecords) return false;
    } while (*p >= '0' && *p <= '9');
    if (!value) return false;
    next.limit = value;
  }
  if (*p) return false;
  out = next;
  return true;
}
inline bool matches(const Config& config, int32_t id) {
  for (unsigned i = 0; i < config.count; ++i) if (config.ids[i] == id) return true;
  return false;
}

struct Stamp { uint64_t ns = 0; bool valid = false; };
struct Record {
  int32_t trap_id = 0;
  int32_t tid = 0;
  unsigned sequence = 0;
  unsigned limit = 0;
  bool limit_notice = false;
  Stamp start{}, wall{}, cpu{};
};
struct State {
  // Same-thread signals can interrupt between any statements. A sig_atomic_t guard
  // is acquired before touching counters/clocks and retained through the writer.
  // Nested calls skip (never spin); no other thread accesses this state.
  volatile sig_atomic_t busy = 0;
  unsigned emitted = 0;
  bool limit_reported = false;
};
struct Token { Record record{}; Stamp cpu_start{}; bool active = false; };

using Clock = int (*)(clockid_t, timespec*);
inline Stamp read_clock(Clock clock, clockid_t id) {
  timespec ts{};
  if (clock(id, &ts) != 0 || ts.tv_sec < 0 || ts.tv_nsec < 0 || ts.tv_nsec >= 1000000000)
    return {};
  constexpr uint64_t billion = 1000000000;
  uint64_t seconds = static_cast<uint64_t>(ts.tv_sec);
  if (seconds > (UINT64_MAX - static_cast<uint64_t>(ts.tv_nsec)) / billion) return {};
  return {seconds * billion + static_cast<uint64_t>(ts.tv_nsec), true};
}
inline Stamp delta(Stamp first, Stamp last) {
  if (!first.valid || !last.valid || last.ns < first.ns) return {};
  return {last.ns - first.ns, true};
}

inline Token begin(const Config& config, State& state, int32_t id, int32_t tid, Clock clock) {
  // The disabled branch touches no TLS in the caller and performs no clock/syscall.
  if (!config.count || !matches(config, id) || state.busy) return {};
  state.busy = 1;
  std::atomic_signal_fence(std::memory_order_seq_cst);
  Token token{};
  if (state.emitted == config.limit && state.limit_reported) {
    state.busy = 0;
    return token;
  }
  token.active = true;
  token.record = {id, tid, state.emitted + 1, config.limit, state.emitted == config.limit};
  if (token.record.limit_notice) {
    state.limit_reported = true;
    return token;  // one truncation notice, no clocks
  }
  ++state.emitted;
  int saved = errno;
  token.record.start = read_clock(clock, CLOCK_MONOTONIC);
  token.cpu_start = read_clock(clock, CLOCK_THREAD_CPUTIME_ID);
  errno = saved;
  return token;
}

// Writer takes one completed immutable stack record. It must not allocate/lock;
// production uses integer-only stack formatting and one write to the kernel log fd.
// Keep the guard through output, so even a signal inside the writer cannot recurse.
template <typename Writer>
inline void finish(Token& token, State& state, Clock clock, Writer writer) {
  if (!token.active) return;
  int saved = errno;  // preserve handler's errno, not the entry errno
  if (!token.record.limit_notice) {
    Stamp cpu_end = read_clock(clock, CLOCK_THREAD_CPUTIME_ID);
    Stamp wall_end = read_clock(clock, CLOCK_MONOTONIC);
    token.record.cpu = delta(token.cpu_start, cpu_end);
    token.record.wall = delta(token.record.start, wall_end);
  }
  writer(token.record);
  errno = saved;
  token.active = false;
  std::atomic_signal_fence(std::memory_order_seq_cst);
  state.busy = 0;
}

// No general-purpose printf: only fixed text and bounded decimal integer conversion.
struct Line {
  char bytes[768]{};
  size_t size = 0;
  void text(const char* p) { while (*p && size < sizeof bytes) bytes[size++] = *p++; }
  void number(uint64_t value) {
    char digits[20];
    unsigned count = 0;
    do { digits[count++] = static_cast<char>('0' + value % 10); value /= 10; } while (value);
    while (count && size < sizeof bytes) bytes[size++] = digits[--count];
  }
  void signed_number(int32_t value) {
    if (value < 0) { text("-"); number(static_cast<uint64_t>(-static_cast<int64_t>(value))); }
    else number(static_cast<uint32_t>(value));
  }
  void stamp(Stamp value) { if (value.valid) number(value.ns); else text("null"); }
};
inline Line format(const Record& r) {
  Line line{};
  line.text("IDROID_TRAP_PERF {\"schema\":\"idroid.trap-perf.v1\",\"kind\":\"");
  line.text(r.limit_notice ? "limit" : "sample");
  line.text("\",\"scope\":\"mach_handler\",\"trap_id\":"); line.signed_number(r.trap_id);
  line.text(",\"tid\":"); if (r.tid > 0) line.signed_number(r.tid); else line.text("null");
  line.text(",\"sequence\":"); line.number(r.sequence);
  line.text(",\"record_limit\":"); line.number(r.limit);
  line.text(",\"limit_scope\":\"host_thread_lifetime\",\"host_start_ns\":"); line.stamp(r.start);
  line.text(",\"wall_ns\":"); line.stamp(r.wall);
  line.text(",\"cpu_ns\":"); line.stamp(r.cpu);
  line.text(",\"wall_valid\":"); line.text(r.wall.valid ? "true" : "false");
  line.text(",\"cpu_valid\":"); line.text(r.cpu.valid ? "true" : "false");
  line.text(",\"start_valid\":"); line.text(r.start.valid ? "true" : "false");
  line.text(",\"wall_clock\":\"CLOCK_MONOTONIC\",\"cpu_clock\":\"CLOCK_THREAD_CPUTIME_ID\"");
  line.text(",\"truncated\":"); line.text(r.limit_notice ? "true" : "false");
  line.text("}\n");
  return line;
}
}  // namespace idroid::trap::perf
