#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline mocks of the actual host post/scan methods, not a GPU or runtime test."""
import argparse
from pathlib import Path
import subprocess

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--rvg", type=Path, help="existing reims-vgpu checkout (read only)")
parser.add_argument("--out", type=Path)
args = parser.parse_args()
root = Path(__file__).resolve().parents[2]
rvg = args.rvg or root / "work/src/reims-vgpu"
out = args.out or root / "build/perf-gpu-merge-check"
out.mkdir(parents=True, exist_ok=True)
source = (root / "gpu/host/gpu-host.cpp").read_text()
assert not any(flag in source for flag in ["g_slow_ms", "g_slow_call_ms", "g_diag_every_s", "rvg_write_counts", "<<<<<<<", ">>>>>>>"])
def section(text, begin, end):
    start = text.index(begin)
    return text[start:text.index(end, start)]
official = subprocess.check_output(["git", "show", "refs/remotes/upstream/main:gpu/host/gpu-host.cpp"], cwd=root, text=True)
# These official blocks are intentionally untouched by the diagnostic transplant.
for begin, end in [
    ("  static bool in_blocks(", "  // ---- a client"),
    ("  void post_run(", "  // A pipeline"),
    ("  void note_delivery(", "  // Whether the buffer"),
    ("  void wait_for_surface_writers(", "  // The kext"),
    ("  int32_t present(", "  // The control ring"),
]:
    assert section(source, begin, end) == section(official, begin, end), begin
post = section(source, "  template <typename Gone>\n  int32_t post(", "  // Posts `count`")
scan = section(source, "  bool note_completed(", "  // A completion")
cpp = [
    "#include <algorithm>",
    "#include <assert.h>",
    "#include <chrono>",
    "#include <condition_variable>",
    "#include <cstdarg>",
    "#include <cstdio>",
    "#include <cstring>",
    "#include <map>",
    "#include <mutex>",
    "#include <string>",
    "#include <thread>",
    "#include <unordered_map>",
    "#include <vector>",
    "#include <time.h>",
    "#include \"reims_graphics_wire.h\"",
    "static int clock_reads = 0;",
    "static int fake_clock(clockid_t, timespec* ts) { ts->tv_sec = 1; ts->tv_nsec = ++clock_reads; return 0; }",
    "#define clock_gettime fake_clock",
    "#include \"phase2_timing.hpp\"",
    "#undef clock_gettime",
    "bool g_trace = false, g_trace_draws = false, g_phase2_timing = false, g_verbose = false;",
    "std::vector<std::string> messages;",
    "void say(const char* fmt, ...) { char line[4096]; va_list ap; va_start(ap, fmt); vsnprintf(line, sizeof line, fmt, ap); va_end(ap); messages.emplace_back(line); }",
    "double trace_now_ms() { return 0; }",
    "constexpr auto kProducer = offsetof(RgfxRingHeader, producer), kConsumer = offsetof(RgfxRingHeader, consumer), kConsumerIdle = offsetof(RgfxRingHeader, consumer_idle);",
    "constexpr int32_t kIOReturnSuccess = 0, kIOReturnAborted = -1;",
    "uint64_t load64(volatile uint8_t* p) { uint64_t n; memcpy(&n, const_cast<uint8_t*>(p), sizeof n); return n; }",
    "uint32_t load32(volatile uint8_t* p) { uint32_t n; memcpy(&n, const_cast<uint8_t*>(p), sizeof n); return n; }",
    "void store64(volatile uint8_t* p, uint64_t n) { memcpy(const_cast<uint8_t*>(p), &n, sizeof n); }",
    "void store32(volatile uint8_t* p, uint32_t n) { memcpy(const_cast<uint8_t*>(p), &n, sizeof n); }",
    "struct Queue { RgfxQueueCreate create{}; uint64_t last_producer = 0, completed = 0, posted_seen = 0; };",
    "struct Client { uint64_t id = 7; uint32_t context = 3; std::string name = \"mock\"; uint64_t posted_buffers = 0, posted_bytes = 0, passes = 0, computes = 0, blits = 0, draws = 0, dispatches = 0; };",
    "struct Host {",
    "  std::vector<uint8_t> storage = std::vector<uint8_t>(1u << 20), control = std::vector<uint8_t>(RGFX_RING_HEADER_SIZE + RGFX_CONTROL_RING_DATA_SIZE);",
    "  volatile uint8_t* region_ = storage.data(); uint64_t size_ = storage.size();",
    "  std::vector<uint8_t> posted_scratch_ = {99};",
    "  std::mutex trace_lock_, post_lock_, lock_; std::condition_variable replies_changed_;",
    "  std::map<uint64_t, std::pair<uint32_t, uint32_t>> sizes_;",
    "  std::unordered_map<uint64_t, std::string> names_;",
    "  std::unordered_map<uint64_t, uint32_t> formats_; std::unordered_map<uint64_t, char> kinds_;",
    "  std::unordered_map<uint64_t, uint64_t> where_; std::unordered_map<std::string, int> shown_;",
    "  std::map<std::pair<uint64_t, uint64_t>, std::string> posted_text_; uint64_t trace_base_ns_ = 0;",
    "  struct Waiter { uint32_t type; std::vector<uint8_t> reply; bool done; uint32_t command; };",
    "  std::map<uint64_t, Waiter> waiters_; uint64_t produced_ = 0, seqno_ = 0; int doorbells = 0, delivered = 0, gpu_times = 0;",
    "  volatile uint8_t* ring0_submit() { return control.data(); }",
    "  void write_reg(uint32_t, uint32_t) { ++doorbells; assert(load64(ring0_submit() + kProducer) > 0); for (auto& one : waiters_) one.second.done = true, one.second.reply = {1, 2}; }",
    "  void note_delivery(Client&, uint64_t, uint64_t) { ++delivered; }",
    "  void note_gpu_time(Client&, uint64_t, uint64_t) { ++gpu_times; }",
    post, scan, "};",
    "void posted(bool trace, bool timing, bool indirect) {",
    "  Host host; Client client; Queue q; q.create.obj_id = 123; q.create.submit_data_size = 512; q.posted_seen = 8;",
    "  const size_t length = indirect ? 512u << 10 : sizeof(RgfxCommandBuffer) + 5 * sizeof(RgfxOpHeader);",
    "  std::vector<uint8_t> command(length); RgfxCommandBuffer cb{}; cb.header.type = RGFX_CMD_COMMAND_BUFFER; cb.header.size = length; cb.header.seqno = 41; memcpy(command.data(), &cb, sizeof cb);",
    "  uint32_t tags[] = {1, 4102, 2, 8205, 3}; for (size_t i = 0; i < 5; ++i) { RgfxOpHeader op{}; op.tag = tags[i]; op.len = sizeof op; memcpy(command.data() + sizeof cb + i * sizeof op, &op, sizeof op); }",
    "  uint64_t producer = 8; if (indirect) { RgfxCommandBufferInRegion ref{}; ref.header.type = RGFX_CMD_COMMAND_BUFFER_IN_REGION; ref.header.size = sizeof ref; ref.header.seqno = 41; ref.region_offset = 1024; ref.byte_length = length; memcpy(host.storage.data() + RGFX_RING_HEADER_SIZE + 8, &ref, sizeof ref); memcpy(host.storage.data() + 1024, command.data(), length); producer += sizeof ref; } else { memcpy(host.storage.data() + RGFX_RING_HEADER_SIZE + 8, command.data(), length); producer += length; }",
    "  store64(host.region_ + kProducer, producer); g_trace = trace; g_phase2_timing = timing; clock_reads = 0; messages.clear(); host.note_posted(client, q);",
    "  assert(client.posted_buffers == 1 && client.posted_bytes == length && client.passes == 1 && client.draws == 1 && client.computes == 1 && client.blits == 1);",
    "  assert(q.posted_seen == producer && clock_reads == (timing ? 4 : 0));",
    "  if (!trace) assert(host.posted_scratch_ == std::vector<uint8_t>{99} && host.posted_text_.empty()); else assert(host.posted_text_.size() == 1);",
    "  if (timing) { assert(messages.size() == 1 && messages[0].find(\"seq=41 event=posted\") != std::string::npos && messages[0].find(\"bytes=\" + std::to_string(length)) != std::string::npos); } else assert(messages.empty());",
    "}",
    "void completed(bool timing) {",
    "  Host host; Client client; Queue q; q.create.obj_id = 123; q.create.complete_data_size = 512; uint64_t at = 0;",
    "  for (uint32_t type : {RGFX_EVT_CB_SUBMITTED, RGFX_EVT_CB_SCHEDULED}) { RgfxMsgHeader h{}; h.type = type; h.size = sizeof h; h.seqno = 42; memcpy(host.storage.data() + RGFX_RING_HEADER_SIZE + at, &h, sizeof h); at += sizeof h; }",
    "  RgfxCbComplete done{}; done.header.type = RGFX_EVT_CB_COMPLETE; done.header.size = sizeof done; done.header.seqno = 42; done.gpu_start_ns = 100; done.gpu_end_ns = 200; memcpy(host.storage.data() + RGFX_RING_HEADER_SIZE + at, &done, sizeof done); at += sizeof done;",
    "  g_trace = false; g_phase2_timing = timing; g_verbose = true; clock_reads = 0; messages.clear(); assert(host.note_completed(client, q, host.region_, at)); assert(q.completed == 42 && host.delivered == 1 && host.gpu_times == 1);",
    "  assert(clock_reads == (timing ? 6 : 0) && messages.size() == (timing ? 3u : 0u)); if (timing) assert(messages[0].find(\"event=submitted\") != std::string::npos && messages[1].find(\"event=scheduled\") != std::string::npos && messages[2].find(\"gpu_start_ns=100 gpu_end_ns=200\") != std::string::npos);",
    "}",
    "void lifecycle(bool timing, bool reply) {",
    "  Host host; RgfxMsgHeader header{}; header.type = 7; std::vector<uint8_t> bytes(sizeof header); memcpy(bytes.data(), &header, sizeof header); store32(host.ring0_submit() + kConsumerIdle, 1); phase2::Lifecycle life; clock_reads = 0; uint64_t seq = 0; std::vector<uint8_t> answer;",
    "  assert(host.post(bytes, reply ? 2 : 0, &answer, &seq, [] { return false; }, timing ? &life : nullptr) == kIOReturnSuccess); assert(seq == 1 && host.doorbells == 1 && host.produced_ == sizeof header && host.waiters_.empty());",
    "  assert(clock_reads == (timing ? (reply ? 10 : 8) : 0)); if (timing) assert(life.seqno == seq && life.post_lock.wall > 0 && life.ring_room.cpu > 0 && life.publish.wall > 0 && life.reply_wait.wall == (reply ? 2 : 0)); if (reply) assert(answer == (std::vector<uint8_t>{1, 2}));",
    "}",
    "void skipped(bool trace, int kind) {",
    "  Host host; Client client; Queue q; q.create.submit_data_size = 512; q.posted_seen = kind == 0 ? 0 : 8; uint64_t producer = kind == 1 ? 700 : 16;",
    "  uint32_t pad[2] = {RGFX_MSG_PAD, kind == 2 ? 8u : 32u}; memcpy(host.storage.data() + RGFX_RING_HEADER_SIZE + 8, pad, sizeof pad);",
    "  if (kind == 3) { RgfxCommandBufferInRegion ref{}; ref.header.type = RGFX_CMD_COMMAND_BUFFER_IN_REGION; ref.header.size = sizeof ref; ref.region_offset = host.size_ - 8; ref.byte_length = 64; memcpy(host.storage.data() + RGFX_RING_HEADER_SIZE + 8, &ref, sizeof ref); producer = 8 + sizeof ref; }",
    "  store64(host.region_ + kProducer, producer); g_trace = trace; g_phase2_timing = true; clock_reads = 0; messages.clear(); host.note_posted(client, q); assert(clock_reads == 0 && messages.empty() && client.posted_buffers == 0 && host.posted_scratch_ == std::vector<uint8_t>{99});",
    "}",
    "int main() { for (bool trace : {false, true}) for (int kind = 0; kind < 5; ++kind) skipped(trace, kind); for (bool trace : {false, true}) for (bool timing : {false, true}) for (bool indirect : {false, true}) posted(trace, timing, indirect); for (bool timing : {false, true}) { completed(timing); for (bool reply : {false, true}) lifecycle(timing, reply); } puts(\"phase2 host mocks: 8 posted variants, 10 skipped-ring cases, 2 completion modes, 4 lifecycle modes passed; default clocks and nontrace snapshots absent\"); }",
]
fixture = out / "phase2-host-mock.cpp"
fixture.write_text("\n".join(cpp) + "\n")
command = ["g++", "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread", "-I", str(root / "gpu/host"), "-I", str(rvg / "crates/reims-vgpu-graphics/include"), str(fixture), "-o", str(out / "phase2-host-mock") ]
for label, command in [("mock-build", command), ("mock-test", [str(out / "phase2-host-mock")])]:
    result = subprocess.run(command, cwd=root, capture_output=True, text=True)
    (out / (label + ".log")).write_text(result.stdout + result.stderr)
    print(result.stdout + result.stderr, end="")
    result.check_returncode()
print("official blocks/cache/delivery/ordering/present source checks passed")
