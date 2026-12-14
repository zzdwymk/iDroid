// SPDX-License-Identifier: GPL-3.0-or-later
#include "phase2_timing.hpp"
#include <assert.h>
#include <stdio.h>
#include <thread>
#include <chrono>

int main() {
  int clock_reads = 0;
  auto clock = [&] { ++clock_reads; return phase2::Stamp{123, 45}; };
  const auto off = phase2::sample(false, clock);
  assert(clock_reads == 0 && off.wall == -1 && off.cpu == -1);
  const auto on = phase2::sample(true, clock);
  assert(clock_reads == 1 && on.wall == 123 && on.cpu == 45);
  assert(phase2::delta(10, 25) == 15);
  assert(phase2::delta(-1, 25) == -1);
  assert(phase2::delta(25, 10) == -1);
  const auto fixed = phase2::between({10, 5}, {25, 9});
  assert(fixed.wall == 15 && fixed.cpu == 4);
  const auto invalid = phase2::between({10, -1}, {25, 9});
  assert(invalid.wall == 15 && invalid.cpu == -1);
  assert(phase2::clock_ns(static_cast<clockid_t>(-1000)) == -1);
  const auto before = phase2::now();
  std::this_thread::sleep_for(std::chrono::milliseconds(10));
  const auto after = phase2::now();
  const auto slept = phase2::between(before, after);
  assert(before.wall > 0 && before.cpu >= 0);
  assert(slept.wall >= 1000000 && slept.cpu >= 0);
  phase2::Lifecycle life;
  assert(life.post_lock.wall == 0 && life.reply_wait.cpu == 0);
  puts("phase2 clocks: disabled-no-clock/enabled/fixed/invalid/sleep/default checks passed");
}
