// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>

// Clean-room decoder for the already supported synchronous IOConnectCallMethod
// 10/11 test signatures. This is not a general Apple SEP ABI. The frame starts
// after the MIG NDR record, as supplied by mig::Request; all fields are LE.
// Pure and allocation-free: validate the whole inline frame before any RPC.
namespace idroid::software_sep_test {
enum class Result { NotHandled, Ready, BadArgument, NoSpace, Unsupported };
struct Decoded {
    bool unwrap = false;
    uint32_t domain = 0;
    std::span<const uint8_t> input{};
    uint32_t output_size = 0, scalar_count = 0; // actual reply counts, not capacities
};
inline constexpr uint32_t kWrappedKeyMagic = 0x574b4449; // existing iDroid IDKW
inline uint64_t little(std::span<const uint8_t> b, std::size_t offset, std::size_t count) {
    uint64_t v = 0;
    for (std::size_t i = 0; i < count; ++i) v |= uint64_t{b[offset + i]} << (8 * i);
    return v;
}
inline Result decode(bool enabled, uint32_t message_id, std::span<const uint8_t> frame,
                     Decoded& out) {
    out = {};
    if (!enabled) return Result::NotHandled;
    // Async has a different reference-array layout. Do not guess a selector or
    // let any opted-in asynchronous AKS call reach the legacy plaintext branch.
    if (message_id == 2866) return Result::Unsupported;
    if (message_id != 2865) return Result::NotHandled;
    if (frame.size() < 4) return Result::BadArgument;
    const uint32_t selector = static_cast<uint32_t>(little(frame, 0, 4));
    if (selector != 10 && selector != 11) return Result::NotHandled;
    if (frame.size() < 68 || little(frame, 4, 4) != 2) return Result::BadArgument;
    // The first scalar is the original bag handle, not an owner or real keybag.
    // Only the second scalar is used, as a domain; owner comes from native getpid.
    const uint64_t domain = little(frame, 16, 8);
    const uint64_t length = little(frame, 24, 4), padded = (length + 3) & ~uint64_t{3};
    if (length > 72 || padded + 68 != frame.size() || domain > UINT32_MAX)
        return Result::BadArgument;
    const std::size_t tail = static_cast<std::size_t>(28 + padded);
    if (little(frame, tail, 8) || little(frame, tail + 8, 8) ||
        little(frame, tail + 24, 8) || little(frame, tail + 32, 8))
        return Result::BadArgument; // no OOL input/output, even for legacy envelopes
    const auto input = frame.subspan(28, static_cast<std::size_t>(length));
    // Only a complete matching old envelope falls back to the unchanged Reader.
    // New wrap, malformed frames and unsupported new sizes never become plaintext.
    if (selector == 11 && length > 8 && little(input, 0, 4) == kWrappedKeyMagic &&
        little(input, 4, 4) == domain) return Result::NotHandled;
    const bool unwrap = selector == 11;
    if (!domain || length != (unwrap ? 40u : 32u)) return Result::BadArgument;
    const uint32_t output_size = unwrap ? 32 : 40, scalar_count = unwrap ? 0 : 1;
    if (little(frame, tail + 16, 4) < output_size ||
        little(frame, tail + 20, 4) < scalar_count) return Result::NoSpace;
    out = {unwrap, static_cast<uint32_t>(domain), input, output_size, scalar_count};
    return Result::Ready;
}
} // namespace idroid::software_sep_test
