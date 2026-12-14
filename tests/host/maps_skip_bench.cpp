// SPDX-License-Identifier: GPL-3.0-or-later

// Standalone synthetic CPU microbenchmark, not an App FPS, launch-latency, or device benchmark:
//   g++ -std=c++20 -O2 -Wall -Wextra -Werror tests/host/maps_skip_bench.cpp -o /tmp/maps_skip_bench
//   /tmp/maps_skip_bench [rounds-per-sample=8]
// It includes visit_maps-style 64KiB streaming and first-1023-byte line retention, but no /proc I/O.
// Mixed-address first-callback lookups and worst-case no-skips full scans are reported separately.
#include <sys/mman.h>
#include <time.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <random>
#include <string>
#include <vector>

#include "../../kernel/maps_skip.h"

namespace {

constexpr uint64_t kMax = std::numeric_limits<uint64_t>::max();
constexpr uint64_t kBase = 0x100000000ull, kStride = 0x4000;
constexpr size_t kMappings = 2048, kSamples = 5;
std::atomic<uint64_t> g_sink{0};

struct Event {
  uint64_t lo, hi, offset;
  int prot;
  bool shared;
  std::string path;
  bool operator==(const Event&) const = default;
};

struct Counts {
  uint64_t scans = 0, sscanf_calls = 0, callbacks = 0, checksum = 0, prefix_checks = 0;
};

uint64_t mix(uint64_t hash, uint64_t value) {
  return (hash ^ value) * 1099511628211ull;
}

uint64_t cpu_ns() {
  struct timespec ts {};
  if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) {
    perror("clock_gettime(CLOCK_THREAD_CPUTIME_ID)");
    exit(2);
  }
  return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<uint64_t>(ts.tv_nsec);
}

// Two compiled paths share the original full sscanf parser. The helper is the sole parsing
// difference. noinline and an observable checksum sink prevent specializing away timed scans.
// Optional event collection is only used outside timing to compare COMPLETE callback sequences.
template <bool Optimized>
[[gnu::noinline]] Counts scan(const std::string& text, uint64_t addr, bool first_only,
                             std::vector<Event>* events = nullptr) {
  static thread_local char line[1024];
  size_t ll = 0;
  bool done = false;
  [[maybe_unused]] bool before_candidate = Optimized;
  Counts counts;
  counts.checksum = mix(1469598103934665603ull, addr);
  auto parse_line = [&]() {
    line[ll] = 0;
    ll = 0;
    ++counts.scans;
    if constexpr (Optimized) {
      if (before_candidate) {
        ++counts.prefix_checks;
        if (idroid::memobj::maps_line_ends_before(line, addr)) return;
        before_candidate = false;
      }
    }
    unsigned long long lo = 0, hi = 0, off = 0;
    char perms[8] = {};
    int pos = 0;
    ++counts.sscanf_calls;
    // Keep pos=0 if four assignments succeed but a suppressed dev/inode conversion fails.
    if (sscanf(line, "%llx-%llx %7s %llx %*s %*s%n", &lo, &hi, perms, &off, &pos) < 4)
      return;
    if (hi <= addr) return;
    const int prot = (perms[0] == 'r' ? PROT_READ : 0) | (perms[1] == 'w' ? PROT_WRITE : 0) |
                     (perms[2] == 'x' ? PROT_EXEC : 0);
    const bool shared = perms[3] == 's';
    ++counts.callbacks;
    counts.checksum = mix(mix(mix(counts.checksum, lo), hi), off);
    counts.checksum = mix(mix(counts.checksum, static_cast<unsigned>(prot)), shared);
    for (const char* p = line + pos; *p != 0; ++p)
      counts.checksum = mix(counts.checksum, static_cast<unsigned char>(*p));
    // Delimit path strings so a sequence of callbacks cannot merely concatenate the same bytes.
    counts.checksum = mix(counts.checksum, 0xff00ff00ull);
    if (events != nullptr) events->push_back({lo, hi, off, prot, shared, line + pos});
    done = first_only;
  };
  for (size_t offset = 0; !done && offset < text.size();) {
    const size_t got = std::min(size_t{64 << 10}, text.size() - offset);
    for (size_t i = 0; i < got && !done; ++i) {
      const char c = text[offset + i];
      if (c != '\n') {
        if (ll < sizeof line - 1) line[ll++] = c;
        continue;
      }
      parse_line();
    }
    offset += got;
  }
  if (!done && ll != 0) parse_line();
  counts.checksum = mix(counts.checksum, counts.callbacks);
  return counts;
}

std::string make_maps() {
  std::string text;
  const char* perms[]{"r-xp", "rw-s", "---p", "r--p", "rw-p"};
  for (size_t i = 0; i < kMappings; ++i) {
    const uint64_t lo = kBase + i * kStride, hi = lo + 0x3000;
    char prefix[160];
    snprintf(prefix, sizeof prefix, "%016llx-%016llx %s %08llx 00:01 %zu    ",
             static_cast<unsigned long long>(lo), static_cast<unsigned long long>(hi), perms[i % 5],
             static_cast<unsigned long long>(i * 0x1000), i + 1);
    text += prefix;
    if (i % 127 == 0) text += "/long/" + std::string(1500, 'x');
    else if (i % 4 == 0) text += "/dev/shm/shared object (deleted)";
    else if (i % 4 == 1) text += "/system/path with spaces/libexample.so";
    else if (i % 4 == 2) text += "[anon:reserved]";
    // Leave the last physical line without newline to include EOF handling.
    if (i + 1 != kMappings) text += '\n';
  }
  return text;
}

struct Scenario {
  const char* name;
  std::vector<uint64_t> addresses;
  bool first_only;
};

Scenario mixed_addresses() {
  Scenario scenario{"mixed-address / first callback", {}, true};
  std::mt19937_64 rng(0x62656e63685f6d61ull);
  // Query sequence is fixed and not sorted: start, middle, tail, holes, and absent-after-tail.
  for (size_t i = 0; i < 256; ++i) {
    const uint64_t lo = kBase + (rng() % kMappings) * kStride;
    switch (i % 8) {
      case 0: scenario.addresses.push_back(0); break;
      case 1: scenario.addresses.push_back(lo); break;
      case 2: scenario.addresses.push_back(lo + 0x1000); break;
      case 3: scenario.addresses.push_back(lo + 0x2fff); break;
      case 4: scenario.addresses.push_back(lo + 0x3000); break;
      case 5: scenario.addresses.push_back(lo + 0x3800); break;
      case 6: scenario.addresses.push_back(kBase + kMappings * kStride); break;
      case 7: scenario.addresses.push_back(kMax); break;
    }
  }
  return scenario;
}

bool validate(const std::string& text, const Scenario& scenario) {
  for (uint64_t addr : scenario.addresses) {
    std::vector<Event> old_events, fast_events;
    const auto old = scan<false>(text, addr, scenario.first_only, &old_events);
    const auto fast = scan<true>(text, addr, scenario.first_only, &fast_events);
    if (old_events != fast_events || old.scans != fast.scans || old.callbacks != fast.callbacks ||
        old.checksum != fast.checksum || fast.sscanf_calls > old.sscanf_calls) {
      fprintf(stderr, "preflight mismatch: %s addr=%#llx\n", scenario.name,
              static_cast<unsigned long long>(addr));
      return false;
    }
  }
  return true;
}

struct Run {
  Counts counts;
  uint64_t queries = 0, cpu = 0;
};

template <bool Optimized>
Run run(const std::string& text, const Scenario& scenario, unsigned rounds) {
  Run result;
  result.counts.checksum = 1469598103934665603ull;
  const uint64_t start = cpu_ns();
  for (unsigned round = 0; round < rounds; ++round)
    for (uint64_t addr : scenario.addresses) {
      const Counts c = scan<Optimized>(text, addr, scenario.first_only);
      ++result.queries;
      result.counts.scans += c.scans;
      result.counts.sscanf_calls += c.sscanf_calls;
      result.counts.prefix_checks += c.prefix_checks;
      result.counts.callbacks += c.callbacks;
      result.counts.checksum = mix(result.counts.checksum, c.checksum);
    }
  result.cpu = cpu_ns() - start;
  g_sink.fetch_add(result.counts.checksum, std::memory_order_relaxed);
  return result;
}

bool compare_counts(const Run& old, const Run& fast) {
  return old.queries == fast.queries && old.counts.scans == fast.counts.scans &&
         old.counts.callbacks == fast.counts.callbacks && old.counts.checksum == fast.counts.checksum &&
         fast.counts.sscanf_calls <= old.counts.sscanf_calls;
}

bool benchmark(const std::string& text, const Scenario& scenario, unsigned rounds) {
  if (!validate(text, scenario)) return false;
  printf("\n%s: preflight complete callbacks identical; queries/sample=%zu x %u\n",
         scenario.name, scenario.addresses.size(), rounds);
  // Both paths warm up. Alternating measurement order limits systematic cache/frequency bias.
  run<false>(text, scenario, 1);
  run<true>(text, scenario, 1);
  std::vector<uint64_t> old_cpu, fast_cpu;
  Run old, fast;
  for (size_t sample = 0; sample < kSamples; ++sample) {
    if (sample % 2 == 0) {
      old = run<false>(text, scenario, rounds);
      fast = run<true>(text, scenario, rounds);
    } else {
      fast = run<true>(text, scenario, rounds);
      old = run<false>(text, scenario, rounds);
    }
    if (!compare_counts(old, fast)) {
      fprintf(stderr, "timed result mismatch: %s sample=%zu\n", scenario.name, sample);
      return false;
    }
    old_cpu.push_back(old.cpu);
    fast_cpu.push_back(fast.cpu);
    printf("  sample %zu CPU ms: old=%.3f optimized=%.3f; checksum=%016llx same\n", sample + 1,
           old.cpu / 1e6, fast.cpu / 1e6, static_cast<unsigned long long>(old.counts.checksum));
  }
  std::sort(old_cpu.begin(), old_cpu.end());
  std::sort(fast_cpu.begin(), fast_cpu.end());
  const double old_ms = old_cpu[kSamples / 2] / 1e6, fast_ms = fast_cpu[kSamples / 2] / 1e6;
  printf("  median THREAD CPU ms: old=%.3f optimized=%.3f optimized/old=%.3f\n",
         old_ms, fast_ms, fast_ms / old_ms);
  printf("  per sample queries=%llu scans old=%llu optimized=%llu callbacks old=%llu optimized=%llu\n",
         static_cast<unsigned long long>(old.queries), static_cast<unsigned long long>(old.counts.scans),
         static_cast<unsigned long long>(fast.counts.scans), static_cast<unsigned long long>(old.counts.callbacks),
         static_cast<unsigned long long>(fast.counts.callbacks));
  printf("  per sample sscanf old=%llu optimized=%llu reduction=%.2f%% checksum=%016llx identical\n",
         static_cast<unsigned long long>(old.counts.sscanf_calls),
         static_cast<unsigned long long>(fast.counts.sscanf_calls),
         100.0 * (1.0 - static_cast<double>(fast.counts.sscanf_calls) / old.counts.sscanf_calls),
         static_cast<unsigned long long>(old.counts.checksum));
  printf("  optimized prefix checks=%llu (phase ends at first full-parser candidate)\n",
         static_cast<unsigned long long>(fast.counts.prefix_checks));
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  unsigned rounds = 8;
  if (argc > 2) {
    fprintf(stderr, "usage: %s [rounds-per-sample 1..1000]\n", argv[0]);
    return 2;
  }
  if (argc == 2) {
    char* end = nullptr;
    const unsigned long requested = strtoul(argv[1], &end, 10);
    if (end == argv[1] || *end != 0 || requested == 0 || requested > 1000) {
      fprintf(stderr, "rounds-per-sample must be 1..1000\n");
      return 2;
    }
    rounds = static_cast<unsigned>(requested);
  }
  const std::string text = make_maps();
  printf("maps_skip_bench: synthetic %zu VMAs, %zu bytes, %zu alternating samples\n",
         kMappings, text.size(), kSamples);
  printf("clock=CLOCK_THREAD_CPUTIME_ID; no wall time, device, firmware, or /proc I/O\n");
  bool ok = benchmark(text, mixed_addresses(), rounds);
  // All endpoints exceed these addresses; every line therefore needs the original full parser.
  // This deliberately exposes helper overhead instead of hiding it in the favorable workload.
  const Scenario worst{"worst-case / no skips / all callbacks", {0, 1, 0x1000, kBase - 1}, false};
  ok = benchmark(text, worst, rounds) && ok;
  printf("\n%s; observable sink=%016llx\n", ok ? "all results identical" : "FAILED",
         static_cast<unsigned long long>(g_sink.load(std::memory_order_relaxed)));
  printf("Only local parsing CPU cost is measured. This is NOT App FPS or an App-open latency claim.\n");
  return ok ? 0 : 1;
}
