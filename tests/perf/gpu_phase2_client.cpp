// SPDX-License-Identifier: GPL-3.0-or-later
// Independent Android-native gpulink client; never connects to the production socket.
// Uses reims-vgpu's clean public wire/kext ABI headers, not firmware-derived source.
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <climits>
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <string>
#include <vector>
#include "gpu_link.h"
#include "reims_graphics_wire.h"
#include "RgfxUserClientABI.hpp"

namespace gpulink = idroid::gpulink;
static_assert(sizeof(gpulink::Request) == 176 && sizeof(gpulink::Reply) == 176, "gpulink ABI");
static_assert(sizeof(RgfxCommandBuffer) == RGFX_COMMAND_BUFFER_OPS_OFFSET, "CB wire ABI");
static int fd = -1, region_fd = -1;
static uint8_t* region = nullptr;
static size_t region_size = 0;
static uint64_t context_object = 0;
static unsigned iterations = 128, warmup = 16, buffers = 16;
static uint64_t io_deadline = 0;

[[noreturn]] static void fail(const char* what) {
  std::fprintf(stderr, "phase2 client: %s (errno=%d %s)\n", what, errno, std::strerror(errno));
  std::exit(2);
}
static uint64_t now(clockid_t clock) {
  timespec t{};
  if (clock_gettime(clock, &t) != 0) fail("clock unavailable");
  return uint64_t(t.tv_sec) * 1000000000ULL + uint64_t(t.tv_nsec);
}
static uint64_t load(uint8_t* address) {
  return __atomic_load_n(reinterpret_cast<uint64_t*>(address), __ATOMIC_SEQ_CST);
}
static void store(uint8_t* address, uint64_t value) {
  __atomic_store_n(reinterpret_cast<uint64_t*>(address), value, __ATOMIC_SEQ_CST);
}
static void store32(uint8_t* address, uint32_t value) {
  __atomic_store_n(reinterpret_cast<uint32_t*>(address), value, __ATOMIC_SEQ_CST);
}
static void transport_timeout() {
  const uint64_t current = now(CLOCK_MONOTONIC);
  if (io_deadline && current >= io_deadline) fail("transport/CB absolute deadline");
  const uint64_t remaining = io_deadline ? io_deadline - current : 5000000000ULL;
  const uint64_t micros = (remaining + 999) / 1000;
  timeval limit{time_t(micros / 1000000), suseconds_t(micros % 1000000)};
  if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit)) ||
      setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit))) fail("transport timeout setup");
}
struct Response { gpulink::Reply header{}; std::vector<uint8_t> data; };
static Response exchange(gpulink::Request request, const void* bytes = nullptr, size_t size = 0) {
  if (size > gpulink::kStructMax) fail("oversized request");
  request.magic = gpulink::kMagic;
  request.struct_in_size = uint32_t(size);
  std::vector<uint8_t> outgoing(sizeof(request) + size);
  std::memcpy(outgoing.data(), &request, sizeof(request));
  if (size) std::memcpy(outgoing.data() + sizeof(request), bytes, size);
  transport_timeout();
  ssize_t sent;
  do { sent = send(fd, outgoing.data(), outgoing.size(), MSG_NOSIGNAL); } while (sent < 0 && errno == EINTR);
  if (sent != ssize_t(outgoing.size())) fail("send packet");
  std::vector<uint8_t> incoming(sizeof(gpulink::Reply) + gpulink::kStructMax);
  iovec iov{incoming.data(), incoming.size()};
  alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int) * 4)]{};
  msghdr message{};
  message.msg_iov = &iov; message.msg_iovlen = 1;
  message.msg_control = control; message.msg_controllen = sizeof(control);
  transport_timeout();
  ssize_t received;
  do { received = recvmsg(fd, &message, MSG_CMSG_CLOEXEC); } while (received < 0 && errno == EINTR);
  if (received < ssize_t(sizeof(gpulink::Reply)) || (message.msg_flags & (MSG_TRUNC | MSG_CTRUNC))) fail("receive packet");
  for (cmsghdr* c = CMSG_FIRSTHDR(&message); c; c = CMSG_NXTHDR(&message, c)) {
    if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS || c->cmsg_len < CMSG_LEN(0)) continue;
    const size_t count = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
    const int* descriptors = reinterpret_cast<const int*>(CMSG_DATA(c));
    for (size_t i = 0; i < count; ++i) {
      if (request.op == gpulink::kOpen && region_fd == -1) region_fd = descriptors[i];
      else close(descriptors[i]);
    }
  }
  Response response;
  std::memcpy(&response.header, incoming.data(), sizeof(response.header));
  if (response.header.scalars_out > gpulink::kScalars ||
      sizeof(gpulink::Reply) + response.header.struct_out_size != size_t(received)) fail("invalid reply size");
  response.data.assign(incoming.begin() + sizeof(gpulink::Reply), incoming.begin() + received);
  if (response.header.result != 0) fail("host dispatch failed");
  if (request.op == gpulink::kMethod && response.header.scalars_out != request.scalars_out) fail("reply scalar count");
  return response;
}
static Response method(uint32_t selector, unsigned output, const std::vector<uint64_t>& input = {},
                       const void* data = nullptr, size_t size = 0, size_t max = 0) {
  if (input.size() > gpulink::kScalars) fail("too many scalars");
  gpulink::Request request{};
  request.op = gpulink::kMethod; request.selector = selector;
  request.scalars_in = uint32_t(input.size()); request.scalars_out = output;
  request.struct_out_max = max;
  for (size_t i = 0; i < input.size(); ++i) request.in[i] = input[i];
  return exchange(request, data, size);
}
static void query(bool unique) {
  for (unsigned i = 0; i < iterations + warmup; ++i) {
    RgfxHeapTextureSizeAndAlign request{};
    request.header.type = RGFX_CMD_HEAP_TEXTURE_SIZE_AND_ALIGN;
    request.header.size = sizeof(request);
    request.obj_id = context_object + 9;
    request.desc.pixel_format = 80; request.desc.texture_type = 2;
    request.desc.width = unique ? (i < warmup ? 64 + i : 256 + i - warmup) : 64;
    request.desc.height = 64; request.desc.depth = 1;
    request.desc.mipmap_level_count = 1; request.desc.array_length = 1;
    request.desc.sample_count = 1; request.desc.usage = 1; request.desc.options = 32;
    const uint64_t wall = now(CLOCK_MONOTONIC), cpu = now(CLOCK_THREAD_CPUTIME_ID);
    auto response = method(kRgfxAccelMethodSubmit, 1, {}, &request, sizeof(request), sizeof(RgfxSizeAndAlign));
    const uint64_t cpu_end = now(CLOCK_THREAD_CPUTIME_ID), wall_end = now(CLOCK_MONOTONIC);
    if (response.data.size() != sizeof(RgfxSizeAndAlign)) fail("query reflection size");
    RgfxSizeAndAlign answer{};
    std::memcpy(&answer, response.data.data(), sizeof(answer));
    if (answer.header.type != RGFX_EVT_SIZE_AND_ALIGN || answer.header.size != sizeof(answer) ||
        answer.header.seqno != response.header.out[0] || answer.status != RGFX_STATUS_OK ||
        answer.size == 0 || answer.align == 0 || (answer.align & (answer.align - 1))) fail("query semantic result");
    if (i >= warmup) {
      if ((unique && !answer.header.seqno) || (!unique && answer.header.seqno)) fail("query cache route/seq mismatch");
      std::printf("{\"schema\":\"idroid.phase2.client.v1\",\"kind\":\"sample\",\"case\":\"%s\",\"iteration\":%u,\"wall_ns\":%llu,\"caller_cpu_ns\":%llu,\"size\":%llu,\"align\":%llu,\"reply_seq\":%llu}\n",
                  unique ? "heap_unique" : "heap_cached", i - warmup,
                  (unsigned long long)(wall_end - wall), (unsigned long long)(cpu_end - cpu),
                  (unsigned long long)answer.size, (unsigned long long)answer.align, (unsigned long long)answer.header.seqno);
    }
  }
}
static void command_buffers() {
  constexpr uint64_t block_size = 0x20000, ring_size = 0x4000;
  auto allocation = method(kRgfxAccelMethodAlloc, 1, {block_size, 0x4000});
  const uint64_t base = allocation.header.out[0];
  if (base == 0 || base > region_size || block_size > region_size - base ||
      allocation.header.map_offset != base || allocation.header.map_size < block_size) fail("own block grant span");
  const uint64_t submission = base, completion = base + 0x8000;
  std::memset(region + base, 0, block_size);
  // Submitted is offered by the feature word; scheduled is deliberately optional.
  auto* complete_header = region + completion;
  store32(complete_header + offsetof(RgfxRingHeader, armed), 1);
  store32(complete_header + offsetof(RgfxRingHeader, raise_all), 1);
  const uint64_t queue = context_object + 1;
  auto created = method(kRgfxAccelMethodQueueCreate, 1, {queue, submission, completion, ring_size, ring_size, 0});
  if (created.header.out[0] != RGFX_STATUS_OK) fail("queue create semantic result");
  uint64_t produced = 0, consumed = 0, wakes = 0;
  for (unsigned i = 0; i < buffers; ++i) {
    struct Packet { RgfxCommandBuffer cb; RgfxOpHeader submitted; } packet{};
    packet.cb.header.type = RGFX_CMD_COMMAND_BUFFER; packet.cb.header.size = sizeof(packet);
    packet.cb.header.seqno = 1000 + i; packet.cb.queue_obj_id = queue; packet.cb.cb_obj_id = context_object + 2;
    packet.cb.op_bytes = sizeof(packet.submitted);
    packet.submitted.tag = RGFX_OP_SUBMITTED; packet.submitted.len = sizeof(packet.submitted);
    const uint64_t wall = now(CLOCK_MONOTONIC), cpu = now(CLOCK_THREAD_CPUTIME_ID);
    io_deadline = wall + 5000000000ULL;
    if (produced + sizeof(packet) > ring_size) fail("bounded ring smoke unexpectedly wrapped");
    std::memcpy(region + submission + RGFX_RING_HEADER_SIZE + produced, &packet, sizeof(packet));
    produced += sizeof(packet);
    store(region + submission + offsetof(RgfxRingHeader, producer), produced);
    method(kRgfxAccelMethodDoorbell, 0, {submission});
    bool done = false;
    RgfxCbComplete result{};
    const uint64_t deadline = wall + 5000000000ULL;
    while (!done) {
      if (now(CLOCK_MONOTONIC) >= deadline) fail("CB absolute completion deadline");
      uint64_t available = load(complete_header + offsetof(RgfxRingHeader, producer));
      if (available < consumed || available - consumed > ring_size) fail("completion ring overrun");
      while (available - consumed >= sizeof(RgfxMsgHeader)) {
        const uint64_t at = consumed % ring_size;
        RgfxMsgHeader header{};
        std::memcpy(&header, complete_header + RGFX_RING_HEADER_SIZE + at, sizeof(header));
        if (header.size < sizeof(header) || header.size % 8 || header.size > available - consumed || header.size > ring_size - at) fail("completion record span");
        if (header.type == RGFX_EVT_CB_COMPLETE && header.seqno == packet.cb.header.seqno) {
          if (header.size < sizeof(result)) fail("short CB completion");
          std::memcpy(&result, complete_header + RGFX_RING_HEADER_SIZE + at, sizeof(result));
          done = true;
        }
        consumed += header.size;
      }
      store(complete_header + offsetof(RgfxRingHeader, consumer), consumed);
      store32(complete_header + offsetof(RgfxRingHeader, armed), 1);
      if (!done) {
        if (now(CLOCK_MONOTONIC) >= deadline) fail("CB completion timeout");
        timespec pause{0, 100000}; nanosleep(&pause, nullptr);
      }
    }
    const uint64_t cpu_end = now(CLOCK_THREAD_CPUTIME_ID), wall_end = now(CLOCK_MONOTONIC);
    if (wall_end > deadline || result.status != RGFX_CB_OK || result.error_code != 0 ||
        result.cb_obj_id != packet.cb.cb_obj_id) fail("CB completion semantic result/deadline");
    // A separate wake-selector call, only AFTER the current CB is verified complete.
    // Its wall time is not the GPU/CB completion latency.
    const uint64_t wait_wall = now(CLOCK_MONOTONIC);
    auto awake = method(kRgfxAccelMethodWaitCompletions, 1, {wakes});
    const uint64_t wait_end = now(CLOCK_MONOTONIC);
    wakes = awake.header.out[0];
    io_deadline = 0;
    std::printf("{\"schema\":\"idroid.phase2.client.v1\",\"kind\":\"sample\",\"case\":\"empty_cb\",\"iteration\":%u,\"seq\":%llu,\"wall_ns\":%llu,\"caller_cpu_ns\":%llu,\"wait_completions_call_wall_ns\":%llu,\"gpu_start_ns\":%llu,\"gpu_end_ns\":%llu,\"status\":%u}\n", i,
                (unsigned long long)packet.cb.header.seqno, (unsigned long long)(wall_end - wall),
                (unsigned long long)(cpu_end - cpu), (unsigned long long)(wait_end - wait_wall),
                (unsigned long long)result.gpu_start_ns, (unsigned long long)result.gpu_end_ns, result.status);
  }
  method(kRgfxAccelMethodQueueDestroy, 0, {queue});
  method(kRgfxAccelMethodFree, 0, {base});
}
static unsigned number(const char* text, unsigned limit) {
  char* end = nullptr; errno = 0;
  unsigned long value = strtoul(text, &end, 10);
  if (errno || !end || end == text || *end || text[0] == '-' || value > limit) fail("invalid bounded argument");
  return unsigned(value);
}
int main(int argc, char** argv) {
  if (argc == 2 && std::strcmp(argv[1], "--self-test") == 0) {
    if (number("128", 512) != 128 || sizeof(RgfxHeapTextureSizeAndAlign) % 8) fail("self-test");
    std::puts("phase2 client ABI/bounds self-test passed; no socket action"); return 0;
  }
  if (argc < 3 || argc > 6) { std::fprintf(stderr, "usage: CLIENT @idroid.perf.phase2.UNIQUE EXPECTED_HOST_PID [ITERATIONS [WARMUP [BUFFERS]]]\n"); return 2; }
  const std::string socket_name = argv[1];
  if (socket_name.rfind("@idroid.perf.phase2.", 0) != 0 || socket_name.size() <= std::strlen("@idroid.perf.phase2.") || socket_name.size() >= sizeof(sockaddr_un::sun_path)) fail("refuse non-test socket");
  const unsigned host_pid = number(argv[2], INT_MAX);
  if (argc >= 4) iterations = number(argv[3], 512);
  if (argc >= 5) warmup = number(argv[4], 64);
  if (argc >= 6) buffers = number(argv[5], 64);
  if (!host_pid || !iterations || !buffers || !warmup) fail("zero count/PID or missing cache warmup");
  signal(SIGPIPE, SIG_IGN); alarm(45);
  fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
  if (fd < 0) fail("socket");
  timeval timeout{5, 0};
  if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) || setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout))) fail("socket timeout");
  sockaddr_un address{}; address.sun_family = AF_UNIX;
  std::memcpy(address.sun_path, socket_name.data(), socket_name.size()); address.sun_path[0] = 0;
  if (connect(fd, reinterpret_cast<sockaddr*>(&address), socklen_t(offsetof(sockaddr_un, sun_path) + socket_name.size()))) fail("connect test host");
  ucred peer{}; socklen_t length = sizeof(peer);
  if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) || peer.pid != pid_t(host_pid) || peer.uid != getuid()) fail("test host peer identity");
  gpulink::Request hello{}; hello.op = gpulink::kHello;
  auto record = exchange(hello);
  struct DeviceRecord { uint32_t magic, version; uint64_t size, features, taken;
                        uint32_t ext, info_size, caps_size, reserved; } device{};
  if (record.data.size() < sizeof(device)) fail("short device record");
  std::memcpy(&device, record.data.data(), sizeof(device));
  if (device.magic != 0x56444749 || device.version != RGFX_VERSION ||
      uint64_t(sizeof(device)) + device.info_size + device.caps_size != record.data.size() ||
      !(device.features & RGFX_FEATURE_CB_SUBMITTED)) fail("device wire/version/submitted feature");
  region_size = device.size;
  gpulink::Request open{}; open.op = gpulink::kOpen; exchange(open);
  if (region_fd < 0 || !region_size || region_size > 2ULL * 1024 * 1024 * 1024) fail("region descriptor/size");
  struct stat backing{};
  if (fstat(region_fd, &backing) || backing.st_size < 0 || uint64_t(backing.st_size) < region_size) fail("region backing length");
  void* mapped = mmap(nullptr, region_size, PROT_READ | PROT_WRITE, MAP_SHARED, region_fd, 0);
  if (mapped == MAP_FAILED) fail("map own host region");
  region = static_cast<uint8_t*>(mapped);
  auto context = method(kRgfxAccelMethodOpenContext, 6);
  context_object = context.header.out[1];
  if (!context_object || !context.header.out[0] || context_object != (context.header.out[0] << RGFX_CONTEXT_OBJ_ID_SHIFT)) fail("context object range");
  std::printf("{\"schema\":\"idroid.phase2.client.v1\",\"kind\":\"meta\",\"iterations\":%u,\"warmup\":%u,\"buffers\":%u,\"scope\":\"Android-native gpulink caller; not guest or ikernel\"}\n", iterations, warmup, buffers);
  query(true); query(false); command_buffers();
  std::puts("{\"schema\":\"idroid.phase2.client.v1\",\"kind\":\"end\",\"status\":\"complete\"}");
  munmap(region, region_size); close(region_fd); close(fd); return 0;
}
