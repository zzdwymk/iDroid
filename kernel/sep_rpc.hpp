// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Native-private ISSP v1 framing, owned by iDroid (tools/sepemu/rpc.go), never
// accepted directly from a guest. Explicit LE codec, fixed buffers, no secret
// model memory in the kernel arena. Caller serializes the complete transaction.
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <poll.h>
#include <span>
#include <sys/socket.h>
#include <time.h>

namespace idroid::sep_rpc {
inline constexpr size_t kHeader = 48, kMaxFrame = 1024, kHandle = 64, kData = 264;
enum Op : uint16_t { Info = 1, Boot, Off, Lock, TestUnlock, Reset, Wrap, Unwrap,
                     GenerateP256, SignP256, PublicP256, Delete, VerifyP256 };
enum Status : uint32_t { OK, BadFrame, Unsupported, InvalidInput, PoweredOff,
    Locked, TestUnlockDisabled, InvalidHandle, WrongOwner, WrongClass, KeyType,
    Capacity, Entropy, Tampered, Stale, Internal };
struct Reply {
    Status status = Internal;
    uint16_t handle_length = 0, data_length = 0;
    std::array<uint8_t, kHandle> handle{};
    std::array<uint8_t, kData> data{};
};
inline void put(std::span<uint8_t> b, size_t p, uint64_t v, unsigned n) {
    for (unsigned i = 0; i < n; ++i) b[p + i] = static_cast<uint8_t>(v >> (8 * i));
}
inline uint64_t get(std::span<const uint8_t> b, size_t p, unsigned n) {
    uint64_t v = 0;
    for (unsigned i = 0; i < n; ++i) v |= uint64_t{b[p + i]} << (8 * i);
    return v;
}
inline int64_t milliseconds() {
    timespec ts{};
    if (clock_gettime(CLOCK_MONOTONIC, &ts)) return -1;
    return int64_t{ts.tv_sec} * 1000 + ts.tv_nsec / 1000000;
}
inline bool transfer(int fd, std::span<uint8_t> bytes, bool write, int64_t deadline) {
    size_t at = 0;
    while (at < bytes.size()) {
        const int64_t now = milliseconds();
        if (now < 0 || now >= deadline) { errno = ETIMEDOUT; return false; }
        ssize_t n = write ? send(fd, bytes.data() + at, bytes.size() - at,
                                 MSG_NOSIGNAL | MSG_DONTWAIT) :
                            recv(fd, bytes.data() + at, bytes.size() - at, MSG_DONTWAIT);
        if (n > 0) { at += static_cast<size_t>(n); continue; }
        if (!n) { errno = EPIPE; return false; }
        if (errno == EINTR) continue;
        if (errno != EAGAIN && errno != EWOULDBLOCK) return false;
        pollfd p{fd, static_cast<short>(write ? POLLOUT : POLLIN), 0};
        int r = poll(&p, 1, static_cast<int>(deadline - now));
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { if (!r) errno = ETIMEDOUT; return false; }
        // HUP may accompany the last buffered response: recv determines EOF.
        if (p.revents & POLLNVAL) { errno = EBADF; return false; }
    }
    return true;
}
inline bool exchange(int fd, Op op, uint64_t id, uint64_t owner, uint32_t cls,
                     uint32_t domain, std::span<const uint8_t> handle,
                     std::span<const uint8_t> data, Reply& reply, int timeout_ms = 2000) {
    if (!id || !owner || handle.size() > kHandle || data.size() > kData || timeout_ms < 1) {
        errno = EINVAL; return false;
    }
    std::array<uint8_t, kMaxFrame> frame{};
    memcpy(frame.data(), "ISSP", 4);
    put(frame, 4, 1, 2); put(frame, 6, op, 2); put(frame, 8, id, 8);
    put(frame, 16, owner, 8); put(frame, 24, cls, 4); put(frame, 28, domain, 4);
    put(frame, 32, handle.size(), 2); put(frame, 34, data.size(), 2);
    if (!handle.empty()) memcpy(frame.data() + kHeader, handle.data(), handle.size());
    if (!data.empty()) memcpy(frame.data() + kHeader + handle.size(), data.data(), data.size());
    const int64_t now = milliseconds();
    if (now < 0) return false;
    const int64_t deadline = now + timeout_ms;
    if (!transfer(fd, {frame.data(), kHeader + handle.size() + data.size()}, true, deadline) ||
        !transfer(fd, {frame.data(), kHeader}, false, deadline)) return false;
    const auto h = std::span<const uint8_t>(frame.data(), kHeader);
    const size_t hn = get(h, 32, 2), dn = get(h, 34, 2);
    const auto status = get(h, 36, 4);
    if (memcmp(h.data(), "ISSP", 4) || get(h, 4, 2) != 1 || get(h, 6, 2) != op ||
        get(h, 8, 8) != id || get(h, 16, 8) != owner || get(h, 24, 4) != cls ||
        get(h, 28, 4) != domain || get(h, 40, 8) || hn > kHandle || dn > kData ||
        kHeader + hn + dn > kMaxFrame || status > Internal || (status && (hn || dn))) {
        errno = EPROTO; return false;
    }
    if (!transfer(fd, {frame.data() + kHeader, hn + dn}, false, deadline)) return false;
    reply = {};
    reply.status = static_cast<Status>(status);
    reply.handle_length = static_cast<uint16_t>(hn);
    reply.data_length = static_cast<uint16_t>(dn);
    if (hn) memcpy(reply.handle.data(), frame.data() + kHeader, hn);
    if (dn) memcpy(reply.data.data(), frame.data() + kHeader + hn, dn);
    return true;
}
} // namespace idroid::sep_rpc
