// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Clean-room, bounded test modem. Public command names originate in 3GPP TS 27.007;
// this is a deliberately small subset, NOT cellular/3GPP conformance. RFC 791/792
// define the local IPv4/ICMP test format; RFC 5737 defines the permitted addresses.
// No Apple ABI, real SIM credentials, Android radio, socket, callback, heap or OS API.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string_view>
#include <type_traits>

namespace idroid::virtual_baseband {
inline constexpr size_t kCommandLimit = 160;
inline constexpr size_t kOutputCapacity = 32;
inline constexpr size_t kPacketCapacity = 8;
inline constexpr size_t kMaxContexts = 2;
inline constexpr size_t kMaxMtu = 576;
inline constexpr uint32_t kApiVersion = 1;
using Address = std::array<uint8_t, 4>;
enum class Source { SIMULATED };
enum class Result { Accepted, Disabled, Malformed, Unsupported, InvalidState,
                    QueueFull, InvalidConfig, StaleSession, SessionExhausted };
struct Status {
    Result result = Result::Accepted;
    Source source = Source::SIMULATED;
    explicit operator bool() const { return result == Result::Accepted; }
};
struct Metadata {
    Source source = Source::SIMULATED;
    uint64_t session = 0;
};
enum class Sim { Absent, VirtualTestSIM };
enum class Link { None, IPv4IcmpEcho };
struct Config {
    Sim sim = Sim::Absent;
    Link link = Link::None; // Explicit configuration is required even with a test SIM.
    Address local{192, 0, 2, 2}; // CID 2 uses local + 1 in the last octet.
    Address peer{192, 0, 2, 1};
    uint16_t mtu = kMaxMtu;
};
enum class OutputKind { Response, Urc };
struct Output {
    Metadata meta{};
    OutputKind kind = OutputKind::Response;
    std::array<char, 512> bytes{};
    size_t size = 0;
    std::string_view view() const { return {bytes.data(), size}; }
};
struct Packet {
    Metadata meta{};
    uint8_t cid = 0;
    std::array<uint8_t, kMaxMtu> bytes{};
    size_t size = 0;
    std::span<const uint8_t> view() const { return {bytes.data(), size}; }
};
struct Context {
    bool defined = false;
    bool active = false;
};
struct Snapshot {
    Metadata meta{};
    bool enabled = false;
    uint8_t cfun = 0;
    Sim sim = Sim::Absent;
    bool registered = false;
    bool attached = false;
    bool echo = false;
    uint8_t cmee = 0;
    uint8_t operator_mode = 0;
    uint8_t operator_format = 0;
    std::array<uint8_t, 3> reporting{};
    std::array<Context, kMaxContexts> contexts{};
};

class Modem {
public:
    static constexpr std::string_view sourceName() { return "SIMULATED"; }
    static constexpr std::string_view operatorName() { return "iDroidSIMULATED"; }
    static constexpr std::string_view testOperator() { return "00101"; }
    static constexpr std::string_view testApn() { return "idroid.simulated"; }
    Snapshot snapshot() const {
        return {{Source::SIMULATED, state_.session}, state_.enabled, state_.cfun,
                state_.sim, state_.registered, state_.attached, state_.echo,
                state_.cmee, state_.operator_mode, state_.operator_format,
                state_.reporting, state_.contexts};
    }
    size_t queuedOutputs() const { return outputs_.count; }
    size_t queuedPackets() const { return packets_.count; }

    Status enableSimulation(const Config& config) {
        if (state_.enabled || !validConfig(config)) return {Result::InvalidConfig};
        if (state_.session == std::numeric_limits<uint64_t>::max())
            return {Result::SessionExhausted};
        const uint64_t next = state_.session + 1;
        state_ = {};
        state_.enabled = true;
        state_.session = next;
        state_.sim = config.sim;
        initial_ = config;
        outputs_.clear();
        packets_.clear();
        return {};
    }
    // Explicit lifecycle barriers discard queues. Unlike AT commands, these do not
    // consume transport output credits. Session counters never wrap or get reused.
    Status reset() {
        if (!state_.enabled) return {Result::Disabled};
        if (state_.session == std::numeric_limits<uint64_t>::max())
            return {Result::SessionExhausted};
        const uint64_t next = state_.session + 1;
        state_ = {};
        state_.enabled = true;
        state_.session = next;
        state_.sim = initial_.sim;
        outputs_.clear();
        packets_.clear();
        return {};
    }
    void disable() {
        const uint64_t session = state_.session;
        state_ = {};
        state_.session = session;
        initial_ = {};
        outputs_.clear();
        packets_.clear();
    }

    // Test-harness inputs, not network events. Registration NEVER happens merely
    // because CFUN=1, a SIM was inserted, or COPS selected the test operator.
    Status setVirtualRegistration(bool registered) {
        if (!state_.enabled) return {Result::Disabled};
        if (registered && (state_.cfun != 1 || state_.sim != Sim::VirtualTestSIM ||
                           state_.operator_mode == 2)) return {Result::InvalidState};
        State next = state_;
        if (registered == next.registered) return {};
        next.registered = registered;
        if (!registered && !invalidateData(next)) return {Result::SessionExhausted};
        return commitTransition(next);
    }
    Status setVirtualSim(Sim sim) {
        if (!state_.enabled) return {Result::Disabled};
        if (sim != Sim::Absent && sim != Sim::VirtualTestSIM) return {Result::InvalidConfig};
        if (sim == state_.sim) return {};
        State next = state_;
        next.sim = sim;
        next.registered = false;
        if (!invalidateData(next)) return {Result::SessionExhausted};
        return commitTransition(next);
    }

    // Exactly one complete uppercase AT command per call. Optional final CR or CRLF;
    // no stream buffering, trimming, command chaining, embedded controls or NUL.
    // Rejected commands may enqueue ERROR, but never change modem state. QueueFull
    // means not consumed: retry only after draining, and never replay Accepted input.
    Status submitAT(std::string_view input) {
        if (!state_.enabled) return {Result::Disabled};
        if (input.ends_with("\r\n")) input.remove_suffix(2);
        else if (input.ends_with("\r")) input.remove_suffix(1);
        if (input.empty() || input.size() > kCommandLimit) return reject(Result::Malformed);
        for (unsigned char c : input)
            if (c < 0x20 || c > 0x7e) return reject(Result::Malformed);
        State next = state_;
        Output response;
        if (state_.echo) { append(response, input); append(response, "\r\n"); }
        Result result = dispatch(input, next, response);
        if (result != Result::Accepted) return reject(result);
        append(response, "OK\r\n");
        const size_t needed = 1 + registrationUrcCount(next);
        if (!outputs_.room(needed)) return {Result::QueueFull};
        const bool clear_packets = next.session != state_.session;
        const bool changed_registration = next.registered != state_.registered;
        state_ = next;
        response.meta.session = state_.session;
        outputs_.push(response);
        if (changed_registration) emitRegistrationUrcs();
        if (clear_packets) packets_.clear();
        return {};
    }
    bool pollOutput(Output& output) { return outputs_.pop(output); }

    // Functional local data path: an active CID accepts a validated echo request
    // to the configured TEST-NET peer and queues its synthetic reply. Nothing is
    // forwarded. A caller must pass the current session to reject stale I/O.
    Status submitIPv4(uint8_t cid, uint64_t session, std::span<const uint8_t> bytes) {
        if (!state_.enabled) return {Result::Disabled};
        if (session != state_.session) return {Result::StaleSession};
        if (cid == 0 || cid > kMaxContexts) return {Result::Malformed};
        if (!state_.registered || !state_.attached || !state_.contexts[cid - 1].active ||
            initial_.link != Link::IPv4IcmpEcho) return {Result::InvalidState};
        if (bytes.size() < 20 || bytes.size() > initial_.mtu || bytes[0] != 0x45 ||
            u16(bytes, 2) != bytes.size() || (u16(bytes, 6) & 0xbfff) != 0 ||
            bytes[8] == 0 || checksum(bytes.first(20)) != 0) return {Result::Malformed};
        const Address local = contextAddress(cid);
        if (!std::equal(local.begin(), local.end(), bytes.begin() + 12) ||
            !std::equal(initial_.peer.begin(), initial_.peer.end(), bytes.begin() + 16))
            return {Result::Malformed};
        if (bytes[9] != 1) return {Result::Unsupported};
        if (bytes.size() < 28 || bytes[20] != 8 || bytes[21] != 0 ||
            checksum(bytes.subspan(20)) != 0) return {Result::Malformed};
        if (!packets_.room(1)) return {Result::QueueFull};
        Packet reply;
        reply.meta.session = state_.session;
        reply.cid = cid;
        reply.size = bytes.size();
        std::copy(bytes.begin(), bytes.end(), reply.bytes.begin());
        std::copy(initial_.peer.begin(), initial_.peer.end(), reply.bytes.begin() + 12);
        std::copy(local.begin(), local.end(), reply.bytes.begin() + 16);
        reply.bytes[8] = 64;
        reply.bytes[20] = 0;
        put16(reply.bytes, 22, 0);
        put16(reply.bytes, 22, checksum(reply.view().subspan(20)));
        put16(reply.bytes, 10, 0);
        put16(reply.bytes, 10, checksum(reply.view().first(20)));
        packets_.push(reply);
        return {};
    }
    bool pollPacket(Packet& packet) { return packets_.pop(packet); }

    static uint16_t checksum(std::span<const uint8_t> bytes) {
        uint32_t sum = 0;
        size_t i = 0;
        for (; i + 1 < bytes.size(); i += 2)
            sum += (uint32_t{bytes[i]} << 8) | bytes[i + 1];
        if (i < bytes.size()) sum += uint32_t{bytes[i]} << 8;
        while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
        return static_cast<uint16_t>(~sum);
    }
    static bool testAddress(Address a) {
        const bool block = (a[0] == 192 && a[1] == 0 && a[2] == 2) ||
                           (a[0] == 198 && a[1] == 51 && a[2] == 100) ||
                           (a[0] == 203 && a[1] == 0 && a[2] == 113);
        return block && a[3] > 0 && a[3] < 255;
    }

private:
    struct State {
        uint64_t session = 0;
        bool enabled = false;
        uint8_t cfun = 0;
        Sim sim = Sim::Absent;
        bool registered = false;
        bool attached = false;
        bool echo = false;
        uint8_t cmee = 0;
        uint8_t operator_mode = 0;
        uint8_t operator_format = 0;
        std::array<uint8_t, 3> reporting{};
        std::array<Context, kMaxContexts> contexts{};
    };
    template<class T, size_t N> struct Queue {
        std::array<T, N> items{};
        size_t head = 0;
        size_t count = 0;
        bool room(size_t needed) const { return needed <= N - count; }
        void clear() { head = 0; count = 0; }
        void push(const T& item) { items[(head + count) % N] = item; ++count; }
        bool pop(T& item) {
            if (!count) return false;
            item = items[head]; head = (head + 1) % N; --count; return true;
        }
    };
    State state_{};
    Config initial_{};
    Queue<Output, kOutputCapacity> outputs_{};
    Queue<Packet, kPacketCapacity> packets_{};

    static bool validConfig(const Config& c) {
        if (c.sim != Sim::Absent && c.sim != Sim::VirtualTestSIM) return false;
        if (c.link == Link::None) return true;
        if (c.link != Link::IPv4IcmpEcho || c.mtu < 128 || c.mtu > kMaxMtu ||
            !testAddress(c.local) || !testAddress(c.peer) || c.local[3] > 253) return false;
        Address second = c.local; ++second[3];
        return c.local != c.peer && second != c.peer;
    }
    Address contextAddress(uint8_t cid) const {
        Address a = initial_.local; a[3] = static_cast<uint8_t>(a[3] + cid - 1); return a;
    }
    static bool invalidateData(State& state) {
        if (state.session == std::numeric_limits<uint64_t>::max()) return false;
        ++state.session;
        state.attached = false;
        state.contexts = {};
        return true;
    }
    size_t registrationUrcCount(const State& next) const {
        if (next.registered == state_.registered) return 0;
        size_t count = 0;
        for (uint8_t n : next.reporting) if (n) ++count;
        return count;
    }
    Status commitTransition(const State& next) {
        const size_t needed = registrationUrcCount(next);
        if (!outputs_.room(needed)) return {Result::QueueFull};
        const bool clear_packets = next.session != state_.session;
        const bool changed_registration = next.registered != state_.registered;
        state_ = next;
        if (changed_registration) emitRegistrationUrcs();
        if (clear_packets) packets_.clear();
        return {};
    }
    static constexpr std::array<std::string_view, 3> regNames{"+CREG: ", "+CGREG: ", "+CEREG: "};
    void emitRegistrationUrcs() {
        for (size_t i = 0; i < 3; ++i) if (state_.reporting[i]) {
            Output urc; urc.kind = OutputKind::Urc; urc.meta.session = state_.session;
            append(urc, regNames[i]); number(urc, state_.registered ? 1 : 0);
            append(urc, "\r\n"); outputs_.push(urc);
        }
    }
    Status reject(Result result) {
        if (!outputs_.room(1)) return {Result::QueueFull};
        Output out; out.meta.session = state_.session;
        if (!state_.cmee) append(out, "ERROR\r\n");
        else {
            append(out, "+CME ERROR: ");
            if (state_.cmee == 1) number(out, result == Result::InvalidState ?
                                       (state_.sim == Sim::Absent ? 10 : 3) :
                                       (result == Result::Unsupported ? 4 : 50));
            else append(out, result == Result::InvalidState ?
                        (state_.sim == Sim::Absent ? "SIM not inserted" : "operation not allowed") :
                        (result == Result::Unsupported ? "operation not supported" : "incorrect parameters"));
            append(out, "\r\n");
        }
        outputs_.push(out);
        return {result};
    }
    static void append(Output& out, std::string_view text) {
        // All call sites use bounded literals/input; maximum transaction < 512 bytes.
        const size_t n = std::min(text.size(), out.bytes.size() - out.size);
        std::copy_n(text.begin(), n, out.bytes.begin() + out.size); out.size += n;
    }
    static void number(Output& out, unsigned value) {
        std::array<char, 10> digits{}; size_t n = 0;
        do { digits[n++] = static_cast<char>('0' + value % 10); value /= 10; } while (value);
        while (n) append(out, {&digits[--n], 1});
    }
    static void address(Output& out, Address a) {
        for (size_t i = 0; i < a.size(); ++i) {
            if (i) append(out, ".");
            number(out, a[i]);
        }
    }
    static bool digit(std::string_view text, unsigned max, uint8_t& value) {
        if (text.size() != 1 || text[0] < '0' || text[0] > '9' ||
            static_cast<unsigned>(text[0] - '0') > max) return false;
        value = static_cast<uint8_t>(text[0] - '0'); return true;
    }
    static bool contextId(std::string_view text, uint8_t& cid) {
        return digit(text, kMaxContexts, cid) && cid != 0;
    }
    static uint16_t u16(std::span<const uint8_t> bytes, size_t pos) {
        return static_cast<uint16_t>((uint16_t{bytes[pos]} << 8) | bytes[pos + 1]);
    }
    static void put16(std::array<uint8_t, kMaxMtu>& bytes, size_t pos, uint16_t value) {
        bytes[pos] = static_cast<uint8_t>(value >> 8); bytes[pos + 1] = static_cast<uint8_t>(value);
    }
    Result dispatch(std::string_view command, State& next, Output& out) const {
        if (command == "AT") return Result::Accepted;
        if (command == "ATE0" || command == "ATE1") {
            next.echo = command.back() == '1'; return Result::Accepted;
        }
        if (command == "AT+CMEE?") {
            append(out, "+CMEE: "); number(out, next.cmee); append(out, "\r\n");
            return Result::Accepted;
        }
        if (command == "AT+CMEE=?") { append(out, "+CMEE: (0-2)\r\n"); return Result::Accepted; }
        if (command.starts_with("AT+CMEE="))
            return digit(command.substr(8), 2, next.cmee) ? Result::Accepted : Result::Malformed;
        if (command == "AT+CFUN?") {
            append(out, "+CFUN: "); number(out, next.cfun); append(out, "\r\n");
            return Result::Accepted;
        }
        if (command == "AT+CFUN=?") { append(out, "+CFUN: (0,1,4)\r\n"); return Result::Accepted; }
        if (command.starts_with("AT+CFUN=")) {
            uint8_t value = 0;
            if (!digit(command.substr(8), 4, value) || (value != 0 && value != 1 && value != 4))
                return Result::Malformed;
            if (value != next.cfun) {
                next.cfun = value;
                if (value != 1) {
                    next.registered = false;
                    if (!invalidateData(next)) return Result::SessionExhausted;
                }
            }
            return Result::Accepted;
        }
        if (command == "AT+CPIN?") {
            if (next.sim == Sim::Absent) return Result::InvalidState;
            append(out, "+CPIN: READY\r\n"); return Result::Accepted;
        }
        if (command == "AT+CSQ") {
            append(out, next.registered ? "+CSQ: 21,99\r\n" : "+CSQ: 99,99\r\n");
            return Result::Accepted;
        }
        if (command == "AT+CSQ=?") { append(out, "+CSQ: (0-31,99),(0-7,99)\r\n"); return Result::Accepted; }
        constexpr std::array<std::string_view, 3> prefixes{"AT+CREG", "AT+CGREG", "AT+CEREG"};
        for (size_t i = 0; i < prefixes.size(); ++i) if (command.starts_with(prefixes[i])) {
            const auto suffix = command.substr(prefixes[i].size());
            if (suffix == "?") {
                append(out, regNames[i]); number(out, next.reporting[i]); append(out, ",");
                number(out, next.registered ? 1 : 0); append(out, "\r\n");
                return Result::Accepted;
            }
            if (suffix == "=?") { append(out, regNames[i]); append(out, "(0-2)\r\n"); return Result::Accepted; }
            if (suffix.starts_with("=") && digit(suffix.substr(1), 2, next.reporting[i]))
                return Result::Accepted;
            return Result::Malformed;
        }
        if (command == "AT+COPS?") {
            append(out, "+COPS: "); number(out, next.operator_mode);
            if (next.registered) {
                append(out, ","); number(out, next.operator_format); append(out, ",\"");
                append(out, next.operator_format == 2 ? testOperator() : operatorName());
                append(out, "\",7");
            }
            append(out, "\r\n"); return Result::Accepted;
        }
        if (command == "AT+COPS=?") {
            append(out, "+COPS: (1,\"iDroidSIMULATED\",\"iDroidSIMULATED\",\"00101\",7),,(0-2),(0,2)\r\n");
            return Result::Accepted;
        }
        if (command == "AT+COPS=0" || command == "AT+COPS=2" ||
            command == "AT+COPS=1,2,\"00101\"") {
            next.operator_mode = command == "AT+COPS=0" ? 0 : (command == "AT+COPS=2" ? 2 : 1);
            next.operator_format = next.operator_mode == 1 ? 2 : 0;
            if (next.operator_mode == 2) {
                next.registered = false;
                if (!invalidateData(next)) return Result::SessionExhausted;
            }
            return Result::Accepted;
        }
        if (command.starts_with("AT+COPS=")) return Result::Malformed;
        if (command == "AT+CGATT?") {
            append(out, "+CGATT: "); number(out, next.attached ? 1 : 0); append(out, "\r\n");
            return Result::Accepted;
        }
        if (command == "AT+CGATT=?") { append(out, "+CGATT: (0,1)\r\n"); return Result::Accepted; }
        if (command == "AT+CGATT=0") {
            if (!invalidateData(next)) return Result::SessionExhausted;
            return Result::Accepted;
        }
        if (command == "AT+CGATT=1") {
            if (!next.registered || initial_.link != Link::IPv4IcmpEcho) return Result::InvalidState;
            next.attached = true; return Result::Accepted;
        }
        if (command.starts_with("AT+CGATT=")) return Result::Malformed;
        if (command == "AT+CGDCONT=?") {
            append(out, "+CGDCONT: (1-2),\"IP\",\"idroid.simulated\"\r\n"); return Result::Accepted;
        }
        if (command == "AT+CGDCONT?") {
            for (size_t i = 0; i < kMaxContexts; ++i) if (next.contexts[i].defined) {
                append(out, "+CGDCONT: "); number(out, static_cast<unsigned>(i + 1));
                append(out, ",\"IP\",\"idroid.simulated\",\"");
                address(out, initial_.link == Link::IPv4IcmpEcho ? contextAddress(static_cast<uint8_t>(i + 1)) : Address{});
                append(out, "\"\r\n");
            }
            return Result::Accepted;
        }
        if (command.starts_with("AT+CGDCONT=")) {
            const auto args = command.substr(11);
            const size_t comma = args.find(',');
            uint8_t cid = 0;
            if (comma == std::string_view::npos || !contextId(args.substr(0, comma), cid) ||
                args.substr(comma) != ",\"IP\",\"idroid.simulated\"") return Result::Malformed;
            if (next.contexts[cid - 1].active) return Result::InvalidState;
            next.contexts[cid - 1].defined = true; return Result::Accepted;
        }
        if (command == "AT+CGACT=?") { append(out, "+CGACT: (0,1)\r\n"); return Result::Accepted; }
        if (command == "AT+CGACT?") {
            for (size_t i = 0; i < kMaxContexts; ++i) if (next.contexts[i].defined) {
                append(out, "+CGACT: "); number(out, static_cast<unsigned>(i + 1)); append(out, ",");
                number(out, next.contexts[i].active ? 1 : 0); append(out, "\r\n");
            }
            return Result::Accepted;
        }
        if (command.starts_with("AT+CGACT=")) {
            const auto args = command.substr(9);
            uint8_t active = 0, cid = 0;
            if (args.size() != 3 || args[1] != ',' || !digit(args.substr(0, 1), 1, active) ||
                !contextId(args.substr(2), cid)) return Result::Malformed;
            if (!next.contexts[cid - 1].defined) return Result::InvalidState;
            if (active && (!next.registered || !next.attached || initial_.link != Link::IPv4IcmpEcho))
                return Result::InvalidState;
            if (!active && next.contexts[cid - 1].active) {
                // Global session barrier: outstanding traffic for any CID becomes stale.
                if (next.session == std::numeric_limits<uint64_t>::max()) return Result::SessionExhausted;
                ++next.session;
            }
            next.contexts[cid - 1].active = active != 0; return Result::Accepted;
        }
        if (command == "AT+CGPADDR=?") { append(out, "+CGPADDR: (1-2)\r\n"); return Result::Accepted; }
        if (command == "AT+CGPADDR" || command.starts_with("AT+CGPADDR=")) {
            uint8_t cid = 0;
            if (command != "AT+CGPADDR" && !contextId(command.substr(11), cid)) return Result::Malformed;
            if (cid && !next.contexts[cid - 1].defined) return Result::InvalidState;
            for (uint8_t i = 1; i <= kMaxContexts; ++i) if ((!cid || cid == i) && next.contexts[i - 1].defined) {
                append(out, "+CGPADDR: "); number(out, i); append(out, ",\"");
                address(out, next.contexts[i - 1].active ? contextAddress(i) : Address{});
                append(out, "\"\r\n");
            }
            return Result::Accepted;
        }
        return Result::Unsupported;
    }
};
static_assert(std::is_trivially_copyable_v<Modem>);
} // namespace idroid::virtual_baseband
