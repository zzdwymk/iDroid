// SPDX-License-Identifier: GPL-3.0-or-later
// Offline: c++ -std=c++20 -O2 -Wall -Wextra -Werror tests/perf/test_perf_trap.cpp -o /tmp/perf-trap-test
#include "../../kernel/perf_trap.hpp"
#include <cassert>
#include <cstdio>
#include <string>
#include <vector>
using namespace idroid::trap::perf;
namespace {
unsigned calls = 0;
int failure = -1;
uint64_t values[4] = {1000, 100, 140, 1200};
int mock_clock(clockid_t clock, timespec* ts) {
  const clockid_t expected[4] = {CLOCK_MONOTONIC, CLOCK_THREAD_CPUTIME_ID,
                               CLOCK_THREAD_CPUTIME_ID, CLOCK_MONOTONIC};
  assert(calls < 4 && clock == expected[calls]);
  unsigned at = calls++;
  errno = EDOM;  // instrumentation must not leak this
  if (static_cast<int>(at) == failure) return -1;
  ts->tv_sec = values[at] / 1000000000;
  ts->tv_nsec = values[at] % 1000000000;
  return 0;
}
void reset() { calls = 0; failure = -1; values[0]=1000; values[1]=100; values[2]=140; values[3]=1200; }
timespec invalid_time{};
int invalid_clock(clockid_t, timespec* ts) { *ts=invalid_time; return 0; }
}
int main() {
  Config config{};
  assert(parse("-31,-33,-38,-3:2", config));
  assert(config.count == 4 && config.limit == 2 && matches(config, -3));
  for (const char* invalid : {"", "31", "-0", "-31,", "-31,-31", "-31:0", "-31:4097", "-31:1x",
                            "-2147483648", "-9999999999999999999999", "-31:9999999999999999999999",
                            "-1,-2,-3,-4,-5,-6,-7,-8,-9", "-31:1:1", " -31"}) {
    Config old = config;
    assert(!parse(invalid, config));
    assert(config.count == old.count && config.limit == old.limit && config.ids[0] == old.ids[0]);
  }
  assert(!parse(nullptr, config));
  Config boundary{};
  assert(parse("-2147483647:4096", boundary));
  assert(boundary.ids[0] == -INT32_MAX && boundary.limit == kMaxRecords);
  assert(parse("-1,-2,-3,-4,-5,-6,-7,-8:1", boundary));
  assert(boundary.count == kMaxIds && boundary.limit == 1);
  std::vector<Record> records;
  auto writer = [&](const Record& r) { records.push_back(r); errno = EIO; };
  State state{};
  Config off{};
  errno = EBUSY;
  auto disabled = begin(off, state, -31, 7, mock_clock);
  finish(disabled, state, mock_clock, writer);
  auto unmatched = begin(config, state, -44, 7, mock_clock);
  finish(unmatched, state, mock_clock, writer);
  assert(calls == 0 && records.empty() && errno == EBUSY);

  reset();
  auto first = begin(config, state, -31, 7, mock_clock);
  assert(errno == EBUSY && calls == 2 && state.busy);
  auto nested = begin(config, state, -33, 7, mock_clock);
  finish(nested, state, mock_clock, writer);
  assert(!nested.active && calls == 2 && records.empty());
  errno = EINTR;  // handler's final errno must survive finish, not restore EBUSY
  finish(first, state, mock_clock, [&](const Record& r) {
    assert(state.busy);
    auto during_write = begin(config, state, -31, 7, mock_clock);
    assert(!during_write.active && calls == 4);
    writer(r);
  });
  assert(errno == EINTR && calls == 4 && !state.busy && records.size() == 1);
  assert(records[0].wall.valid && records[0].wall.ns == 200);
  assert(records[0].cpu.valid && records[0].cpu.ns == 40);
  assert(records[0].start.ns == 1000 && records[0].sequence == 1);
  finish(first, state, mock_clock, writer);  // finished tokens cannot emit twice
  assert(calls == 4 && records.size() == 1 && !state.busy);
  reset();
  auto second = begin(config, state, -33, 7, mock_clock);
  finish(second, state, mock_clock, writer);
  assert(records.size() == 2);
  reset();
  auto limit = begin(config, state, -31, 7, mock_clock);
  finish(limit, state, mock_clock, writer);
  assert(calls == 0 && records.size() == 3 && records.back().limit_notice);
  assert(records.back().sequence == 3 && !records.back().wall.valid);
  for (unsigned i=0; i<100; ++i) {
    auto exhausted = begin(config, state, -31, 7, mock_clock);
    finish(exhausted, state, mock_clock, writer);
  }
  assert(calls == 0 && records.size() == 3 && !state.busy);
  reset();
  State other_thread{};  // limits/guards are not shared with another host thread
  auto independent = begin(config, other_thread, -31, 8, mock_clock);
  finish(independent, other_thread, mock_clock, writer);
  assert(records.size() == 4 && records.back().sequence == 1 && records.back().tid == 8);
  assert(!records.back().limit_notice && calls == 4 && !other_thread.busy);

  for (int fail=0; fail<4; ++fail) {
    reset(); failure = fail;
    State fresh{};
    auto t = begin(config, fresh, -38, 7, mock_clock);
    finish(t, fresh, mock_clock, writer);
    assert(calls == 4);
    const auto& r=records.back();
    assert(r.wall.valid == (fail != 0 && fail != 3));
    assert(r.cpu.valid == (fail != 1 && fail != 2));
  }
  invalid_time={-1,0}; assert(!read_clock(invalid_clock,CLOCK_MONOTONIC).valid);
  invalid_time={0,-1}; assert(!read_clock(invalid_clock,CLOCK_MONOTONIC).valid);
  invalid_time={0,1000000000}; assert(!read_clock(invalid_clock,CLOCK_MONOTONIC).valid);
  invalid_time={INT64_MAX,0}; assert(!read_clock(invalid_clock,CLOCK_MONOTONIC).valid);
  reset(); values[1]=0; values[2]=0;
  State zero{};
  auto z=begin(config,zero,-31,7,mock_clock);
  finish(z,zero,mock_clock,writer);
  assert(records.back().cpu.valid && records.back().cpu.ns==0);
  assert(!delta({5,true},{4,true}).valid);
  assert(delta({0,true},{0,true}).valid);  // genuine zero CPU is valid, never fabricate it
  reset(); values[2]=99; values[3]=999;
  State backwards{};
  auto t=begin(config,backwards,-3,0,mock_clock);
  finish(t,backwards,mock_clock,writer);
  assert(!records.back().cpu.valid && !records.back().wall.valid);
  Record max{};
  max.trap_id=-INT32_MAX; max.tid=INT32_MAX; max.sequence=kMaxRecords; max.limit=kMaxRecords;
  max.start=max.wall=max.cpu={UINT64_MAX,true};
  auto line=format(max);
  assert(line.size < sizeof line.bytes && line.bytes[line.size-1]=='\n');
  std::string text(line.bytes,line.size);
  assert(text.find("18446744073709551615")!=std::string::npos);
  assert(text.find("\"cpu_valid\":true")!=std::string::npos);
  // Print formatter output for the Python parser's end-to-end offline test.
  std::fwrite(line.bytes,1,line.size,stdout);
  std::puts("perf_trap mock-clock tests passed");
}
