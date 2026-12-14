// SPDX-License-Identifier: GPL-3.0-or-later

// Standalone regression test; no firmware, device, or kernel link is needed:
//   g++ -std=c++20 -O2 -Wall -Wextra -Werror tests/host/maps_skip_test.cpp -o /tmp/maps_skip_test
// This tests the optimization of visit_maps, NOT MapsReader: PROT_NONE mappings are callbacks here.
#include <sys/mman.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "../../kernel/maps_skip.h"

namespace {

constexpr uint64_t kMax = std::numeric_limits<uint64_t>::max();
int g_fails = 0;
uint64_t g_comparisons = 0, g_old_sscanf = 0, g_new_sscanf = 0;

void check(bool ok, const char* what) {
  printf("  %-66s %s\n", what, ok ? "ok" : "FAIL");
  if (!ok) ++g_fails;
}

struct Event {
  uint64_t lo, hi, offset;
  int prot;
  bool shared;
  std::string path;  // Preserve raw callback text, including leading spaces and pos=0 fallback.
  bool operator==(const Event&) const = default;
};

struct Result {
  std::vector<Event> callbacks;
  uint64_t lines = 0, sscanf_calls = 0, prefix_checks = 0;
  bool stopped = false;
};

// Faithful in-memory version of kernel/memobj.cpp's original visit_maps. Chunk boundaries model
// read() boundaries; long physical lines keep their FIRST 1023 bytes and discard the rest until
// newline. Only the conditional helper call differs between old and optimized. stop_after=0 visits
// everything; other values model callbacks returning false after the first or several VMAs.
Result visit(const std::string& text, uint64_t addr, bool optimized, size_t chunk_size,
             size_t stop_after = 0, size_t first_chunk = 0) {
  Result result;
  char line[1024];
  size_t ll = 0;
  bool done = false;
  bool before_candidate = optimized;
  auto parse_line = [&]() {
    line[ll] = 0;
    ll = 0;
    ++result.lines;
    if (before_candidate) {
      ++result.prefix_checks;
      if (idroid::memobj::maps_line_ends_before(line, addr)) return;
      before_candidate = false;
    }
    unsigned long long lo = 0, hi = 0, off = 0;
    char perms[8] = {};
    int pos = 0;
    ++result.sscanf_calls;
    // Suppressed conversions and %n do not contribute to the return count. In particular,
    // four assignments can succeed while dev/inode are missing, leaving pos initialized to 0.
    if (sscanf(line, "%llx-%llx %7s %llx %*s %*s%n", &lo, &hi, perms, &off, &pos) < 4)
      return;
    if (hi <= addr) return;
    const int prot = (perms[0] == 'r' ? PROT_READ : 0) | (perms[1] == 'w' ? PROT_WRITE : 0) |
                     (perms[2] == 'x' ? PROT_EXEC : 0);
    result.callbacks.push_back({lo, hi, off, prot, perms[3] == 's', line + pos});
    done = stop_after != 0 && result.callbacks.size() >= stop_after;
  };
  size_t offset = 0;
  while (!done && offset < text.size()) {
    const size_t requested = offset == 0 && first_chunk != 0 ? first_chunk : chunk_size;
    const size_t got = std::min(requested, text.size() - offset);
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
  if (!done && ll > 0) parse_line();
  result.stopped = done;
  return result;
}

bool same(const std::string& text, uint64_t addr, size_t chunk, size_t stop_after = 0,
          size_t first_chunk = 0) {
  const Result old = visit(text, addr, false, chunk, stop_after, first_chunk);
  const Result fast = visit(text, addr, true, chunk, stop_after, first_chunk);
  // Also compare with the original parser reading one whole chunk, independently of partitioning.
  const Result whole = visit(text, addr, false, std::max(size_t{1}, text.size()), stop_after);
  ++g_comparisons;
  g_old_sscanf += old.sscanf_calls;
  g_new_sscanf += fast.sscanf_calls;
  const bool ok = old.callbacks == fast.callbacks && old.callbacks == whole.callbacks &&
                  old.stopped == fast.stopped && old.lines == fast.lines &&
                  fast.sscanf_calls <= old.sscanf_calls;
  if (!ok && g_fails < 8) {
    fprintf(stderr, "differential mismatch: addr=%#llx bytes=%zu chunk=%zu first=%zu stop=%zu "
                    "old_callbacks=%zu new_callbacks=%zu old_lines=%llu new_lines=%llu\n",
            static_cast<unsigned long long>(addr), text.size(), chunk, first_chunk, stop_after,
            old.callbacks.size(), fast.callbacks.size(), static_cast<unsigned long long>(old.lines),
            static_cast<unsigned long long>(fast.lines));
  }
  return ok;
}

bool matrix(const std::string& text, const std::vector<uint64_t>& addresses) {
  bool ok = true;
  for (uint64_t addr : addresses)
    for (size_t chunk : {size_t{1}, size_t{3}, size_t{97}, size_t{4096}, size_t{65536}})
      for (size_t stop : {size_t{0}, size_t{1}, size_t{2}, size_t{7}})
        ok = same(text, addr, chunk, stop) && ok;
  return ok;
}

std::string mapping(uint64_t lo, uint64_t hi, const char* perms, uint64_t off,
                    const std::string& path = "") {
  char prefix[160];
  snprintf(prefix, sizeof prefix, "%llx-%llx %s %llx 00:01 17", static_cast<unsigned long long>(lo),
           static_cast<unsigned long long>(hi), perms, static_cast<unsigned long long>(off));
  return std::string(prefix) + "    " + path;
}

void test_prefix_bounds() {
  check(!idroid::memobj::maps_line_ends_before(nullptr, kMax), "null input safely falls back");
  // Exact-sized allocations make premature reads past the NUL detectable with ASan. Every prefix
  // length is exercised, rather than relying on std::string's spare capacity or literal padding.
  const std::string valid = "0123456789abcdef-fedcba9876543210 rw-p 0 00:00 0";
  bool safe = true;
  for (int length = 0; length <= static_cast<int>(valid.size()); ++length) {
    const size_t n = static_cast<size_t>(length);
    auto exact = std::make_unique<char[]>(n + 1);
    memcpy(exact.get(), valid.data(), n);
    exact[n] = 0;
    safe = same(std::string(exact.get(), n), 0, 1) && safe;
    safe = same(std::string(exact.get(), n), kMax, 1) && safe;
    const bool skipped = idroid::memobj::maps_line_ends_before(exact.get(), kMax);
    if (n < 34) safe = !skipped && safe;
  }
  check(safe, "all exact-sized NUL-terminated prefix lengths (ASan guards)");

  bool canonical = true;
  for (size_t a = 1; a <= 16; ++a)
    for (size_t b = 1; b <= 16; ++b) {
      const std::string line = std::string(a, '0') + "-" + std::string(b - 1, '0') + "f ";
      canonical = idroid::memobj::maps_line_ends_before(line.c_str(), 15) && canonical;
      canonical = !idroid::memobj::maps_line_ends_before(line.c_str(), 14) && canonical;
      canonical = same(line, 0, 1) && canonical;
    }
  check(canonical, "canonical 1..16 digit widths and inclusive hi<=addr boundary");
  check(!idroid::memobj::maps_line_ends_before("0-ffffffffffffffff ", kMax - 1) &&
            idroid::memobj::maps_line_ends_before("0-ffffffffffffffff ", kMax),
        "UINT64_MAX upper endpoint, without overflow");
}

void test_callbacks() {
  const std::string text = mapping(0, 0x1000, "---p", 0, "[reserved]") + "\n" +
      mapping(0x1000, 0x2000, "rw-s", 0x100, "/dev/shm/shared block (deleted)") + "\n" +
      mapping(0x2000, 0x3000, "r--p", 0x2000, "/a path with spaces") + "\n" +
      mapping(0x4000, 0x5000, "r-xp", 0x9000, "[vdso]");  // deliberately no final newline
  const std::vector<uint64_t> addresses{0, 1, 0xfff, 0x1000, 0x1fff, 0x2000, 0x2fff,
      0x3000, 0x3fff, 0x4000, 0x4fff, 0x5000, kMax};
  check(matrix(text, addresses), "complete callbacks: boundaries, holes, shared, EOF without newline");
  const auto all = visit(text, 0, false, 65536).callbacks;
  check(all.size() == 4 && all[0].prot == PROT_NONE && !all[0].shared &&
            all[1].prot == (PROT_READ | PROT_WRITE) && all[1].shared &&
            all[1].offset == 0x100 && all[1].path == "    /dev/shm/shared block (deleted)" &&
            all[2].path == "    /a path with spaces" && all[3].prot == (PROT_READ | PROT_EXEC),
        "oracle explicitly preserves PROT_NONE, shared, offset, raw path text");
  const auto hole = visit(text, 0x3000, true, 7, 1).callbacks;
  check(hole.size() == 1 && hole[0].lo == 0x4000 && hole[0].hi == 0x5000,
        "map_info-style first callback follows a hole (does not cover addr)");
  bool cuts = true;
  for (size_t split = 1; split <= text.size(); ++split)
    for (size_t stop : {size_t{0}, size_t{1}, size_t{2}})
      cuts = same(text, 0x1000, 65536, stop, split) && cuts;
  check(cuts, "every single split, including mid-prefix and after newline");

  std::string permissions;
  for (int bits = 0; bits < 8; ++bits)
    for (char sharing : {'p', 's'}) {
      const char perm[]{bits & 1 ? 'r' : '-', bits & 2 ? 'w' : '-', bits & 4 ? 'x' : '-', sharing, 0};
      permissions += mapping(0x1000, 0x2000, perm, 0) + "\n";
    }
  bool perms_ok = matrix(permissions, {0, 0x1000, 0x1fff, 0x2000});
  const auto events = visit(permissions, 0, false, 11).callbacks;
  perms_ok = events.size() == 16 && perms_ok;
  for (size_t i = 0; i < events.size(); ++i)
    perms_ok = events[i].prot == static_cast<int>(i / 2) && events[i].shared == (i % 2 != 0) && perms_ok;
  check(perms_ok, "all protection bit combinations, private and shared");
}

void test_fallback() {
  // These may be accepted, partially accepted, or rejected by sscanf. Do not impose a new parser's
  // grammar on the oracle, or assume a portable numeric result for out-of-range scanf input.
  const std::vector<std::string> lines{
      "", " ", "-", "0", "0-", "0-1", "0-1 ", "0-1 r", "0-1 rw-p", "0-1 rw-p 0",
      "1000-2000 rw-p 0", "1000-2000 rw-p 0 00:00", "1000-2000 rw-p 0 00:00 0",
      "1000-2000 rw-p 0 00:00 0    /p (deleted)", "1000-2000 rw-p 0x20 00:00 0 /prefix",
      "ABCD-EFFF rw-s 0 00:00 0 /upper", "0xabcd-0xefff rw-p 0 00:00 0 /0x",
      "+abcd-+efff rw-p +0 00:00 0 /plus", "-1--1 rw-p 0 00:00 0 /minus",
      "  abcd-efff rw-p 0 00:00 0 /leading-space", "\tabcd-efff rw-p 0 00:00 0 /tab",
      "abcd-efff\trw-p 0 00:00 0 /tab-separator", "abcd-efff\rrw-p 0 00:00 0 /cr",
      "abcd-efff\vrw-p 0 00:00 0 /vertical-tab", "abcd-efff\frw-p 0 00:00 0 /form-feed",
      "abcd-efffrw-p 0 00:00 0 /no-space", "abcd-efff rw-p\t0\t00:00\t0\t/tab-path",
      "00000000000000000-00000000000000001 rw-p 0 00:00 0 /17-digits",
      "1-10000000000000000 rw-p 0 00:00 0 /overflow-hi",
      "10000000000000000-2 rw-p 0 00:00 0 /overflow-lo",
      "ffffffffffffffff-ffffffffffffffff rw-p ffffffffffffffff 00:00 0 /max",
      "ffffffffffffffff-fffffffffffffffff rw-p 0 00:00 0 /overflow",
      "2000-1000 rw-p 0 00:00 0 /reversed", "1000-1000 ---s 0 00:00 0 /empty-range",
      "1000-2000 rw-p 10000000000000000 00:00 0 /overflow-off",
      "1000-2000 r 0 00:00 0 /short-perms", "1000-2000 rw-sxxx 0 00:00 0 /wide-perms",
      "1000-2000 rw-sxxxx 0 00:00 0 /too-wide-perms", "1000-2000 rw-p z 00:00 0 /bad-off",
      "g000-2000 rw-p 0 00:00 0 /bad-lo", "1000-g000 rw-p 0 00:00 0 /bad-hi",
      "1000--2000 rw-p 0 00:00 0 /signed-hi", "1000-2000?rw-p 0 00:00 0 /punctuation",
      std::string("1000-2000 rw-p 0 00:00 0 /before\0/after", 39)};
  std::string text;
  for (const auto& line : lines) text += line + "\n";
  check(matrix(text, {0, 1, 0x1000, 0x1fff, 0x2000, 0xabcd, 0xefff, kMax - 1, kMax}),
        "sscanf fallback: uppercase/0x/signs/overflow/malformed/whitespace/NUL");
  const std::string missing = "1000-2000 rw-p 0\n1000-2000 rw-p 0 00:00\n1000-2000 rw-p 0 00:00 0";
  const auto raw = visit(missing, 0, false, 1).callbacks;
  check(raw.size() == 3 && raw[0].path == "1000-2000 rw-p 0" &&
            raw[1].path == "1000-2000 rw-p 0 00:00" && raw[2].path.empty() &&
            same(missing, 0, 1) && same(missing, 0x2000, 3),
        "four assignments with missing %*s keep pos=0; executed %n advances it");

  bool conservative = true;
  for (const char* prefix : {"", "0-", "0-1", "0-1\t", "A-f ", "a-F ", "0x1-2 ",
                            "1-0x2 ", "+1-2 ", "1-+2 ", "-1-2 ", " 1-2 ",
                            "00000000000000000-2 ", "1-10000000000000000 "})
    conservative = !idroid::memobj::maps_line_ends_before(prefix, kMax) && conservative;
  check(conservative, "noncanonical prefixes conservatively use the original parser");
}

void test_truncation_and_chunks() {
  bool truncated = true;
  const std::string prefix = "1000-2000 rw-s 20 00:00 1    /";
  for (size_t length : {size_t{1022}, size_t{1023}, size_t{1024}, size_t{1025}, size_t{4097}, size_t{70000}}) {
    const std::string long_line = prefix + std::string(length - prefix.size(), 'x');
    for (const std::string& ending : {std::string{}, std::string{"\n"}}) {
      const std::string text = long_line + ending;
      truncated = matrix(text, {0, 0x1000, 0x1fff, 0x2000, kMax}) && truncated;
      const auto events = visit(text, 0, false, 65536).callbacks;
      const std::string kept = long_line.substr(0, 1023);
      const size_t pos = prefix.find("    /");
      truncated = events.size() == 1 && events[0].path == kept.substr(pos) && truncated;
    }
  }
  // Truncation before suppressed fields finish must retain the original pos=0 behavior too.
  const std::string incomplete = "1000-2000 rw-p 0 " + std::string(3000, 'x');
  const auto raw = visit(incomplete, 0, false, 5).callbacks;
  truncated = raw.size() == 1 && raw[0].path == incomplete.substr(0, 1023) &&
              same(incomplete, 0, 3) && truncated;
  check(truncated, "1022/1023/1024-byte edges, first-1023 truncation, long fields, EOF");

  std::string many;
  for (uint64_t i = 0; i < 1800; ++i)
    many += mapping(0x100000 + i * 0x2000, 0x101000 + i * 0x2000,
                    i % 3 == 0 ? "---p" : (i % 3 == 1 ? "rw-s" : "r-xp"), i * 0x1000,
                    i % 73 == 0 ? std::string(1400, 'p') : "/many vmas (deleted)") + "\n";
  many += mapping(0x2000000, 0x2001000, "rw-p", 0, "/final without newline");
  bool chunks = many.size() > 2 * 65536 && matrix(many, {0, 0x100000, 0x777000, 0x2000000, kMax});
  for (size_t split : {size_t{1023}, size_t{1024}, size_t{65535}, size_t{65536}, size_t{65537}})
    chunks = same(many, 0x777000, 65536, 0, split) && chunks;
  check(chunks, "multiple 64KiB chunks, multiple VMAs, split around chunk/line limits");
}

void test_candidate_phase() {
  std::string text;
  for (uint64_t i = 1; i <= 128; ++i) text += mapping(i * 0x1000, (i + 1) * 0x1000, "rw-p", 0) + "\n";
  const auto old = visit(text, 0, false, 97);
  const auto fast = visit(text, 0, true, 97);
  check(old.callbacks == fast.callbacks && fast.prefix_checks == 1 && fast.sscanf_calls == old.sscanf_calls,
        "full no-skip scan checks the extra prefix only once");
  const std::string unordered = mapping(0x9000, 0xa000, "---p", 0) + "\n" +
                                mapping(0x1000, 0x2000, "rw-s", 0) + "\n" +
                                mapping(0x7000, 0x8000, "r-xp", 0);
  check(matrix(unordered, {0, 0x5000, 0x7000, kMax}),
        "phase change does not rely on sorted mappings");
  check(matrix("not a mapping\n" + text, {0, 0x7000, kMax}),
        "noncanonical first line leaves later lines on original parser");
}

void test_random() {
  std::mt19937_64 rng(0x6d6170735f736b69ull);
  bool structured = true, bytes = true;
  const char* perms[]{"---p", "---s", "rw-p", "rw-s", "r-xp", "r--p", "-w-p", "rwxp", "r", "rw-sxxx"};
  for (int round = 0; round < 500; ++round) {
    std::string text;
    std::vector<uint64_t> addresses{0, kMax, rng(), rng() & 0xffff};
    const int count = 1 + static_cast<int>(rng() % 24);
    for (int i = 0; i < count; ++i) {
      const uint64_t lo = rng() % 3 == 0 ? rng() : rng() & 0xffff;
      const uint64_t hi = rng() % 3 == 0 ? rng() : lo + (rng() & 0xffff);
      std::string line = mapping(lo, hi, perms[rng() % 10], rng(),
                                 rng() % 7 == 0 ? std::string(1300, 'x') : "/random path (deleted)");
      if (i < 2) addresses.insert(addresses.end(), {lo, hi, hi == 0 ? 0 : hi - 1});
      switch (rng() % 7) {
        case 0: line.resize(rng() % (line.size() + 1)); break;
        case 1: line.insert(0, rng() % 2 == 0 ? "0x" : "+"); break;
        case 2:
          for (char& c : line) if (c >= 'a' && c <= 'f') c = static_cast<char>(c - 'a' + 'A');
          break;
        case 3: if (!line.empty()) line[rng() % line.size()] = static_cast<char>(rng() & 0xff); break;
        default: break;
      }
      text += line;
      if (i + 1 < count || rng() % 2 == 0) text += '\n';
    }
    for (uint64_t at : addresses)
      for (size_t chunk : {size_t{1}, size_t{7}, size_t{97}, size_t{65536}})
        for (size_t stop : {size_t{0}, size_t{1}, size_t{3}})
          structured = same(text, at, chunk, stop) && structured;
  }
  check(structured, "500 seeded structured fuzz maps: numeric edges, mutation, callbacks stopping");
  for (int round = 0; round < 1000; ++round) {
    std::string text;
    if (round % 2 == 0) text = mapping(rng() & 0xff, rng() & 0xffff, "rw-s", rng()) + "\n";
    for (size_t i = 0, n = rng() % 2048; i < n; ++i) text += static_cast<char>(rng() & 0xff);
    for (uint64_t at : {uint64_t{0}, rng(), kMax})
      bytes = same(text, at, 1 + rng() % 257, round % 3) && bytes;
  }
  check(bytes, "1000 seeded raw-byte fuzz streams including NUL and high bytes");
}

}  // namespace

int main() {
  printf("maps_skip_test (complete original visit_maps callbacks as oracle):\n");
  test_prefix_bounds();
  test_callbacks();
  test_fallback();
  test_truncation_and_chunks();
  test_candidate_phase();
  test_random();
  check(g_new_sscanf < g_old_sscanf, "differential suite actually exercises early skips");
  printf("maps_skip_test: %s; comparisons=%llu sscanf old=%llu optimized=%llu\n",
         g_fails ? "FAILED" : "all ok", static_cast<unsigned long long>(g_comparisons),
         static_cast<unsigned long long>(g_old_sscanf), static_cast<unsigned long long>(g_new_sscanf));
  return g_fails ? 1 : 0;
}
