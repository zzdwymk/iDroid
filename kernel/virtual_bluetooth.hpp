// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Clean-room test backend. Interface facts: Bluetooth Core Specification,
// Vol 4 Parts A/E (H4/HCI), Vol 3 Parts A/F (L2CAP/ATT). See docs/virtual-bluetooth.md.
// No radio, Android API, Apple implementation, authentication, or private IOKit ABI.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace idroid::virtual_bluetooth {
using Address = std::array<uint8_t, 6>; // HCI wire order, least significant octet first.
inline constexpr size_t kMaxPeripherals = 4;
inline constexpr size_t kMaxAttributes = 8;
inline constexpr size_t kQueueCapacity = 32;
inline constexpr uint16_t kAclLength = 27; // 4-byte L2CAP header + fixed ATT MTU 23.
inline constexpr uint16_t kAttMtu = 23;
inline constexpr uint16_t kConnectionHandle = 1;

enum class Source { Simulated };
enum class SubmitResult { Accepted, Disabled, Malformed, Unsupported, QueueFull, NoCredit };
struct Packet {
    Source source = Source::Simulated;
    std::array<uint8_t, 260> bytes{};
    size_t size = 0;
    std::span<const uint8_t> view() const { return {bytes.data(), size}; }
};
struct Attribute {
    uint16_t handle = 0;
    uint16_t uuid = 0; // Only 16-bit attribute types in this deliberately small subset.
    bool readable = false;
    bool writable = false;
    std::array<uint8_t, 64> value{};
    size_t size = 0;
};
struct Peripheral {
    Address address{}; // Static random only; never a real device address.
    std::array<uint8_t, 31> advertising{};
    size_t advertising_size = 0;
    std::array<Attribute, kMaxAttributes> attributes{};
    size_t attribute_count = 0;
    int8_t rssi = -40;

    // Advertised name cannot lose its SIMULATED prefix. No default peripheral exists.
    static std::optional<Peripheral> named(Address address, std::string_view suffix) {
        if (suffix.size() > 16) return std::nullopt;
        for (char c : suffix) if (c < 0x20 || c > 0x7e) return std::nullopt;
        Peripheral p;
        p.address = address;
        constexpr std::string_view prefix = "SIMULATED-";
        p.advertising[0] = 2;
        p.advertising[1] = 1;
        p.advertising[2] = 6; // General discoverable, BR/EDR not supported.
        p.advertising[3] = static_cast<uint8_t>(1 + prefix.size() + suffix.size());
        p.advertising[4] = 9; // Complete local name.
        std::copy(prefix.begin(), prefix.end(), p.advertising.begin() + 5);
        std::copy(suffix.begin(), suffix.end(), p.advertising.begin() + 5 + prefix.size());
        p.advertising_size = 5 + prefix.size() + suffix.size();
        return p;
    }
};
struct Config {
    std::array<Peripheral, kMaxPeripherals> peripherals{};
    size_t peripheral_count = 0;
};

class Controller {
public:
    static constexpr std::string_view source() { return "SIMULATED"; }
    static constexpr std::string_view deviceName() { return "iDroid SIMULATED HCI"; }
    // Synthetic local test address, not an assigned Apple/real controller identity.
    static constexpr Address localAddress() { return {1, 0, 0, 0, 0, 2}; }
    bool enabled() const { return enabled_; }
    bool scanning() const { return scanning_; }
    bool connected() const { return connected_; }
    size_t queued() const { return count_; }
    unsigned aclCredits() const { return enabled_ && !acl_outstanding_ ? 1 : 0; }

    // Explicit opt-in is the API name, not a constructor default or host radio state.
    // Invalid config and repeated enable leave the current instance completely unchanged.
    bool enableSimulation(const Config& config) {
        if (enabled_ || !validConfig(config)) return false;
        config_ = config;
        initial_ = config;
        enabled_ = true;
        resetState();
        return true;
    }
    void disable() {
        enabled_ = false;
        resetState();
        config_ = {};
        initial_ = {};
    }

    // One complete H4 command or ACL frame per call. No unbounded stream buffer.
    // QueueFull/NoCredit: frame was NOT consumed; transport must apply backpressure.
    SubmitResult submitH4(std::span<const uint8_t> frame) {
        if (!enabled_) return SubmitResult::Disabled;
        if (frame.empty()) return SubmitResult::Malformed;
        if (frame[0] == 2) return submitAcl(frame);
        if (frame[0] != 1) return SubmitResult::Unsupported;
        if (frame.size() < 3) return SubmitResult::Malformed;
        const uint16_t opcode = u16(frame, 1);
        if (frame.size() < 4 || frame.size() != size_t{4} + frame[3]) {
            if (!room(1)) return SubmitResult::QueueFull;
            reject(opcode, 0x12);
            return SubmitResult::Malformed;
        }
        const auto p = frame.subspan(4);
        const auto length = commandLength(opcode);
        if (!length) {
            if (!room(1)) return SubmitResult::QueueFull;
            complete(opcode, 1); // Unknown HCI Command, no capabilities fabricated.
            return SubmitResult::Accepted;
        }
        if (p.size() != *length) {
            if (!room(1)) return SubmitResult::QueueFull;
            reject(opcode, 0x12);
            return SubmitResult::Malformed;
        }
        if (opcode == 0x0c03) { // Reset is a barrier; even a full old queue is discarded.
            resetState();
            config_ = initial_;
            complete(opcode, 0);
            return SubmitResult::Accepted;
        }
        // Reserve the maximum output transaction before changing any state.
        const size_t needed = opcode == 0x200d || opcode == 0x0406 ? 2 : 1;
        if (!room(needed)) return SubmitResult::QueueFull;
        switch (opcode) {
        case 0x0c01: event_mask_ = u64(p); complete(opcode, 0); break;
        case 0x2001: le_mask_ = u64(p); complete(opcode, 0); break;
        case 0x1001: {
            // 4.0 HCI framing revision only, NOT Bluetooth qualification/compliance.
            const std::array<uint8_t, 8> data{6, 1, 0, 6, 0xff, 0xff, 1, 0};
            complete(opcode, 0, data); break;
        }
        case 0x1002: complete(opcode, 0, supportedCommands()); break;
        case 0x1003: {
            const std::array<uint8_t, 8> features{0, 0, 0, 0, 0x60, 0, 0, 0};
            complete(opcode, 0, features); break; // LE supported, BR/EDR unsupported.
        }
        case 0x1005: {
            const std::array<uint8_t, 7> buffers{};
            complete(opcode, 0, buffers); break; // No classic ACL/SCO buffers.
        }
        case 0x1009: complete(opcode, 0, localAddress()); break;
        case 0x2002: {
            const std::array<uint8_t, 3> buffers{static_cast<uint8_t>(kAclLength), 0, 1};
            complete(opcode, 0, buffers); break;
        }
        case 0x2003: {
            const std::array<uint8_t, 8> features{};
            complete(opcode, 0, features); break; // No encryption/privacy/PHY extensions.
        }
        case 0x201c: {
            // Only passive scanning and initiating. No concurrent-state combinations.
            const std::array<uint8_t, 8> states{0x50, 0, 0, 0, 0, 0, 0, 0};
            complete(opcode, 0, states); break;
        }
        case 0x200b: setScanParameters(opcode, p); break;
        case 0x200c: setScanEnable(opcode, p); break;
        case 0x200d: createConnection(opcode, p); break;
        case 0x0406: disconnect(opcode, p); break;
        default: break; // commandLength and dispatch are tested together.
        }
        return SubmitResult::Accepted;
    }

    bool pollH4(Packet& packet) {
        if (!count_) return false;
        packet = queue_[head_];
        head_ = (head_ + 1) % kQueueCapacity;
        --count_;
        // The single host ACL credit returns only when its completion is delivered.
        if (packet.size >= 3 && packet.bytes[0] == 4 && packet.bytes[1] == 0x13)
            acl_outstanding_ = false;
        return true;
    }

    // One logical scan cycle, NOT wall-clock RF simulation. At most four reports/call.
    // Queue saturation preserves pending reports/duplicate state for the next cycle.
    size_t advance() {
        if (!enabled_ || !scanning_ || !leEventEnabled(2)) return 0;
        size_t emitted = 0;
        for (size_t i = 0; i < config_.peripheral_count && room(1); ++i) {
            if (filter_duplicates_ && seen_[i]) continue;
            const auto& p = config_.peripherals[i];
            Packet event = eventPacket(0x3e);
            append(event, 2); // LE Advertising Report subevent.
            append(event, 1); // Exactly one report.
            append(event, 0); // ADV_IND: virtual connectable undirected peripheral.
            append(event, 1); // Random address.
            append(event, p.address);
            append(event, static_cast<uint8_t>(p.advertising_size));
            append(event, {p.advertising.data(), p.advertising_size});
            append(event, static_cast<uint8_t>(p.rssi));
            finishEvent(event);
            enqueue(event);
            seen_[i] = true;
            ++emitted;
        }
        return emitted;
    }

    static constexpr std::array<uint8_t, 64> supportedCommands() {
        std::array<uint8_t, 64> bits{};
        bits[0] = 0x20;  // Disconnect.
        bits[5] = 0xc0;  // Set Event Mask, Reset.
        bits[14] = 0xa8; // Version, features, buffers. Bit 4 is RESERVED, not self-query.
        bits[15] = 0x02; // Read BD_ADDR.
        bits[25] = 0x07; // LE mask, LE buffers v1, LE features.
        bits[26] = 0x1c; // LE scan parameters, scan enable, create connection.
        bits[28] = 0x08; // LE supported states.
        return bits;
    }

private:
    bool enabled_ = false;
    bool scanning_ = false;
    bool connected_ = false;
    bool filter_duplicates_ = false;
    bool acl_outstanding_ = false;
    Config config_{};
    Config initial_{};
    std::array<bool, kMaxPeripherals> seen_{};
    size_t peer_ = 0;
    std::array<Packet, kQueueCapacity> queue_{};
    size_t head_ = 0;
    size_t count_ = 0;
    uint64_t event_mask_ = 0x00001fffffffffffULL;
    uint64_t le_mask_ = 0x1f;

    static uint16_t u16(std::span<const uint8_t> p, size_t offset) {
        return static_cast<uint16_t>(p[offset] | (uint16_t{p[offset + 1]} << 8));
    }
    static uint64_t u64(std::span<const uint8_t> p) {
        uint64_t value = 0;
        for (unsigned i = 0; i != 8; ++i) value |= uint64_t{p[i]} << (i * 8);
        return value;
    }
    static std::optional<size_t> commandLength(uint16_t op) {
        switch (op) {
        case 0x0406: return 3;
        case 0x0c01: case 0x2001: return 8;
        case 0x0c03: case 0x1001: case 0x1002: case 0x1003: case 0x1005:
        case 0x1009: case 0x2002: case 0x2003: case 0x201c: return 0;
        case 0x200b: return 7;
        case 0x200c: return 2;
        case 0x200d: return 25;
        default: return std::nullopt;
        }
    }
    static bool validConfig(const Config& c) {
        if (c.peripheral_count > kMaxPeripherals) return false;
        for (size_t i = 0; i < c.peripheral_count; ++i) {
            const auto& p = c.peripherals[i];
            if ((p.address[5] & 0xc0) != 0xc0 || p.attribute_count > kMaxAttributes ||
                p.rssi < -127 || p.rssi > 20 || p.advertising_size < 15 ||
                p.advertising_size > 31) return false;
            auto random_part = p.address;
            random_part[5] &= 0x3f;
            if (std::all_of(random_part.begin(), random_part.end(), [](auto b) { return b == 0; }) ||
                (random_part[5] == 0x3f && std::all_of(random_part.begin(), random_part.begin() + 5,
                                                    [](auto b) { return b == 0xff; }))) return false;
            constexpr std::array<uint8_t, 5> prefix{2, 1, 6, 0, 9};
            if (p.advertising[0] != prefix[0] || p.advertising[1] != prefix[1] ||
                p.advertising[2] != prefix[2] || p.advertising[4] != prefix[4] ||
                p.advertising[3] != p.advertising_size - 4) return false;
            constexpr std::string_view name = "SIMULATED-";
            if (!std::equal(name.begin(), name.end(), p.advertising.begin() + 5)) return false;
            for (size_t n = 5; n < p.advertising_size; ++n)
                if (p.advertising[n] < 0x20 || p.advertising[n] > 0x7e) return false;
            for (size_t j = 0; j < i; ++j)
                if (p.address == c.peripherals[j].address) return false;
            uint16_t last = 0;
            for (size_t a = 0; a < p.attribute_count; ++a) {
                const auto& attr = p.attributes[a];
                if (attr.handle <= last || !attr.uuid || attr.size > attr.value.size()) return false;
                last = attr.handle;
            }
        }
        return true;
    }
    void resetState() {
        scanning_ = connected_ = filter_duplicates_ = acl_outstanding_ = false;
        seen_ = {};
        peer_ = head_ = count_ = 0;
        event_mask_ = 0x00001fffffffffffULL;
        le_mask_ = 0x1f;
    }
    bool room(size_t n) const { return n <= kQueueCapacity - count_; }
    void enqueue(const Packet& p) { queue_[(head_ + count_++) % kQueueCapacity] = p; }
    static void append(Packet& p, uint8_t byte) { p.bytes[p.size++] = byte; }
    static void append(Packet& p, std::span<const uint8_t> bytes) {
        std::copy(bytes.begin(), bytes.end(), p.bytes.begin() + p.size);
        p.size += bytes.size();
    }
    static void append16(Packet& p, uint16_t value) {
        append(p, static_cast<uint8_t>(value));
        append(p, static_cast<uint8_t>(value >> 8));
    }
    static Packet eventPacket(uint8_t code) {
        Packet p;
        append(p, 4); append(p, code); append(p, 0);
        return p;
    }
    static void finishEvent(Packet& p) { p.bytes[2] = static_cast<uint8_t>(p.size - 3); }
    void complete(uint16_t op, uint8_t status, std::span<const uint8_t> data = {}) {
        Packet p = eventPacket(0x0e);
        append(p, 1); append16(p, op); append(p, status); append(p, data);
        finishEvent(p); enqueue(p);
    }
    void commandStatus(uint16_t op, uint8_t status) {
        Packet p = eventPacket(0x0f);
        append(p, status); append(p, 1); append16(p, op);
        finishEvent(p); enqueue(p);
    }
    void reject(uint16_t op, uint8_t status) {
        if (op == 0x0406 || op == 0x200d) commandStatus(op, status);
        else complete(op, status);
    }
    bool eventEnabled(unsigned code) const { return (event_mask_ & (uint64_t{1} << (code - 1))) != 0; }
    bool leEventEnabled(unsigned subevent) const {
        return eventEnabled(0x3e) && (le_mask_ & (uint64_t{1} << (subevent - 1))) != 0;
    }
    void setScanParameters(uint16_t op, std::span<const uint8_t> p) {
        if (scanning_ || connected_) { complete(op, 0x0c); return; }
        const auto interval = u16(p, 1), window = u16(p, 3);
        if (p[0] > 1 || interval < 4 || interval > 0x4000 || window < 4 ||
            window > interval || p[5] > 3 || p[6] > 3) { complete(op, 0x12); return; }
        // Active scanning, random local addresses, allowlists/privacy are not implemented.
        if (p[0] || p[5] || p[6]) { complete(op, 0x11); return; }
        complete(op, 0);
    }
    void setScanEnable(uint16_t op, std::span<const uint8_t> p) {
        if (p[0] > 1 || p[1] > 1) { complete(op, 0x12); return; }
        if (connected_ && p[0]) { complete(op, 0x0c); return; }
        // Repeated enable with unchanged duplicate policy preserves the duplicate cache.
        if (!scanning_ || filter_duplicates_ != (p[1] != 0)) seen_ = {};
        scanning_ = p[0] != 0;
        filter_duplicates_ = p[1] != 0;
        if (!scanning_) seen_ = {};
        complete(op, 0);
    }
    void createConnection(uint16_t op, std::span<const uint8_t> p) {
        if (connected_ || scanning_) { commandStatus(op, 0x0c); return; }
        const auto scan_interval = u16(p, 0), scan_window = u16(p, 2);
        const auto min = u16(p, 13), max = u16(p, 15), latency = u16(p, 17), timeout = u16(p, 19);
        if (scan_interval < 4 || scan_interval > 0x4000 || scan_window < 4 ||
            scan_window > scan_interval || p[4] > 1 || p[5] > 1 || p[12] > 3 ||
            min < 6 || max > 0x0c80 || min > max || latency > 0x01f3 ||
            timeout < 10 || timeout > 0x0c80 || uint32_t{timeout} * 4 <= uint32_t{max} * (latency + 1) ||
            u16(p, 21) > u16(p, 23)) { commandStatus(op, 0x12); return; }
        if (p[4] || p[12]) { commandStatus(op, 0x11); return; }
        size_t found = config_.peripheral_count;
        for (size_t i = 0; i < config_.peripheral_count; ++i)
            if (p[5] == 1 && std::equal(p.begin() + 6, p.begin() + 12, config_.peripherals[i].address.begin()))
                found = i;
        commandStatus(op, 0);
        connected_ = found < config_.peripheral_count;
        if (connected_) peer_ = found;
        if (!leEventEnabled(1)) return;
        Packet e = eventPacket(0x3e);
        append(e, 1); append(e, connected_ ? 0 : 0x3e);
        append16(e, connected_ ? kConnectionHandle : 0);
        append(e, 0); // Local role central.
        append(e, p[5]); append(e, p.subspan(6, 6));
        append16(e, connected_ ? min : 0); append16(e, connected_ ? latency : 0);
        append16(e, connected_ ? timeout : 0); append(e, 0); // Simulated 251-500 ppm clock.
        finishEvent(e); enqueue(e);
    }
    void disconnect(uint16_t op, std::span<const uint8_t> p) {
        const uint8_t reason = p[2];
        if (reason != 0x05 && reason != 0x13 && reason != 0x14 && reason != 0x15 &&
            reason != 0x1a && reason != 0x29 && reason != 0x3b) { commandStatus(op, 0x12); return; }
        if (!connected_ || u16(p, 0) != kConnectionHandle) { commandStatus(op, 2); return; }
        commandStatus(op, 0);
        connected_ = false;
        if (!eventEnabled(5)) return;
        Packet e = eventPacket(5);
        append(e, 0); append16(e, kConnectionHandle); append(e, 0x16); // Local host terminated.
        finishEvent(e); enqueue(e);
    }

    SubmitResult submitAcl(std::span<const uint8_t> f) {
        if (f.size() < 5 || f.size() != size_t{5} + u16(f, 3) || u16(f, 3) > kAclLength)
            return SubmitResult::Malformed;
        const auto header = u16(f, 1);
        // One complete non-flushable first packet; no fragments or broadcasts.
        if ((header & 0xf000) != 0) return SubmitResult::Unsupported;
        if (!connected_ || (header & 0x0fff) != kConnectionHandle) return SubmitResult::Unsupported;
        const auto l2 = f.subspan(5);
        if (l2.size() < 5 || u16(l2, 0) != l2.size() - 4) return SubmitResult::Malformed;
        if (u16(l2, 2) != 4) return SubmitResult::Unsupported; // Only fixed ATT CID.
        if (acl_outstanding_) return SubmitResult::NoCredit;
        if (!room(2)) return SubmitResult::QueueFull;
        const auto request = l2.subspan(4);
        Packet response;
        handleAtt(request, response);
        if (response.size) {
            Packet acl;
            append(acl, 2); append16(acl, kConnectionHandle | 0x2000); // Controller first packet PB=2.
            append16(acl, static_cast<uint16_t>(response.size + 4));
            append16(acl, static_cast<uint16_t>(response.size)); append16(acl, 4);
            append(acl, response.view()); enqueue(acl);
        }
        // Command Complete/Status and Number Of Completed Packets are never maskable.
        Packet credit = eventPacket(0x13);
        append(credit, 1); append16(credit, kConnectionHandle); append16(credit, 1);
        finishEvent(credit); enqueue(credit);
        acl_outstanding_ = true;
        return SubmitResult::Accepted;
    }
    static void attError(Packet& r, uint8_t op, uint16_t handle, uint8_t code) {
        append(r, 1); append(r, op); append16(r, handle); append(r, code);
    }
    void handleAtt(std::span<const uint8_t> p, Packet& r) {
        const uint8_t op = p[0];
        if (op == 2) { // MTU exchange; fixed 23, no larger-MTU feature claim.
            if (p.size() != 3 || u16(p, 1) < kAttMtu) { attError(r, op, 0, 4); return; }
            append(r, 3); append16(r, kAttMtu); return;
        }
        if (op != 0x0a && op != 0x0c && op != 0x12 && op != 0x52) {
            // Unsupported ATT commands have no response; requests get Request Not Supported.
            if (!(op & 0x40)) attError(r, op, 0, 6);
            return;
        }
        const bool command = op == 0x52;
        if (p.size() < 3 || (op == 0x0a && p.size() != 3) || (op == 0x0c && p.size() != 5)) {
            if (!command) attError(r, op, 0, 4);
            return;
        }
        const uint16_t handle = u16(p, 1);
        Attribute* attr = nullptr;
        auto& peripheral = config_.peripherals[peer_];
        for (size_t i = 0; i < peripheral.attribute_count; ++i)
            if (peripheral.attributes[i].handle == handle) attr = &peripheral.attributes[i];
        if (!attr) { if (!command) attError(r, op, handle, 1); return; }
        if (op == 0x0a || op == 0x0c) {
            if (!attr->readable) { attError(r, op, handle, 2); return; }
            const size_t offset = op == 0x0c ? u16(p, 3) : 0;
            if (offset > attr->size) { attError(r, op, handle, 7); return; }
            if (op == 0x0c && attr->size <= kAttMtu - 1) { attError(r, op, handle, 0x0b); return; }
            append(r, static_cast<uint8_t>(op + 1));
            append(r, {attr->value.data() + offset, std::min(attr->size - offset, size_t{kAttMtu - 1})});
        } else {
            if (!attr->writable) { if (!command) attError(r, op, handle, 3); return; }
            attr->size = p.size() - 3;
            std::copy(p.begin() + 3, p.end(), attr->value.begin());
            if (!command) append(r, 0x13);
        }
    }
};
} // namespace idroid::virtual_bluetooth
