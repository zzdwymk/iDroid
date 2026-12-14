// SPDX-License-Identifier: GPL-3.0-or-later
#include "../../kernel/virtual_baseband.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace idroid::virtual_baseband;
namespace {
unsigned checks = 0;
void check(bool condition) { ++checks; assert(condition); }
void result(Status status, Result expected) {
    check(status.source == Source::SIMULATED);
    check(status.result == expected);
}
bool same(const Snapshot& a, const Snapshot& b) {
    if (a.meta.source != b.meta.source || a.meta.session != b.meta.session ||
        a.enabled != b.enabled || a.cfun != b.cfun || a.sim != b.sim ||
        a.registered != b.registered || a.attached != b.attached ||
        a.echo != b.echo || a.cmee != b.cmee || a.operator_mode != b.operator_mode ||
        a.operator_format != b.operator_format || a.reporting != b.reporting) return false;
    for (size_t i = 0; i < kMaxContexts; ++i)
        if (a.contexts[i].defined != b.contexts[i].defined ||
            a.contexts[i].active != b.contexts[i].active) return false;
    return true;
}
void drain(Modem& modem) {
    Output out;
    while (modem.pollOutput(out)) {
        check(out.meta.source == Source::SIMULATED);
        check(out.size <= out.bytes.size());
    }
}
Output command(Modem& modem, std::string_view text, Result expected = Result::Accepted) {
    result(modem.submitAT(text), expected);
    Output out;
    check(modem.pollOutput(out));
    check(out.meta.source == Source::SIMULATED);
    check(out.kind == OutputKind::Response);
    return out;
}
void response(Modem& modem, std::string_view text, std::string_view expected,
              Result code = Result::Accepted) {
    const auto out = command(modem, text, code);
    if (out.view() != expected) {
        std::fprintf(stderr, "command %.*s: got [%.*s], wanted [%.*s]\n",
                     static_cast<int>(text.size()), text.data(), static_cast<int>(out.size),
                     out.bytes.data(), static_cast<int>(expected.size()), expected.data());
    }
    check(out.view() == expected);
}
Config config(Sim sim = Sim::VirtualTestSIM, Link link = Link::IPv4IcmpEcho) {
    Config c; c.sim = sim; c.link = link; return c;
}
void registered(Modem& modem) {
    response(modem, "AT+CFUN=1", "OK\r\n");
    result(modem.setVirtualRegistration(true), Result::Accepted);
    drain(modem);
}
void active(Modem& modem, uint8_t cid = 1) {
    response(modem, "AT+CGATT=1", "OK\r\n");
    if (cid == 1) {
        response(modem, "AT+CGDCONT=1,\"IP\",\"idroid.simulated\"", "OK\r\n");
        response(modem, "AT+CGACT=1,1", "OK\r\n");
    } else {
        response(modem, "AT+CGDCONT=2,\"IP\",\"idroid.simulated\"", "OK\r\n");
        response(modem, "AT+CGACT=1,2", "OK\r\n");
    }
}
void put16(Packet& p, size_t i, uint16_t n) {
    p.bytes[i] = static_cast<uint8_t>(n >> 8); p.bytes[i + 1] = static_cast<uint8_t>(n);
}
void repair(Packet& p) {
    put16(p, 10, 0); put16(p, 10, Modem::checksum(p.view().first(20)));
    put16(p, 22, 0); put16(p, 22, Modem::checksum(p.view().subspan(20)));
}
Packet request(size_t length = 33, uint8_t cid = 1) {
    Packet p; p.size = length; p.cid = cid;
    p.bytes[0] = 0x45; put16(p, 2, static_cast<uint16_t>(length));
    put16(p, 4, 123); put16(p, 6, 0x4000); p.bytes[8] = 32; p.bytes[9] = 1;
    p.bytes[12] = 192; p.bytes[14] = 2; p.bytes[15] = static_cast<uint8_t>(cid + 1);
    p.bytes[16] = 192; p.bytes[18] = 2; p.bytes[19] = 1;
    p.bytes[20] = 8; put16(p, 24, 567); put16(p, 26, 890);
    for (size_t i = 28; i < length; ++i) p.bytes[i] = static_cast<uint8_t>(i);
    repair(p); return p;
}
void defaultsAndSyntax() {
    Modem m;
    check(!m.snapshot().enabled);
    result(m.submitAT("AT"), Result::Disabled);
    result(m.setVirtualRegistration(true), Result::Disabled);
    result(m.reset(), Result::Disabled);
    result(m.enableSimulation({}), Result::Accepted);
    const auto first = m.snapshot();
    check(first.sim == Sim::Absent && !first.registered && !first.attached && first.cfun == 0);
    result(m.enableSimulation({}), Result::InvalidConfig);
    response(m, "AT\r\n", "OK\r\n");
    response(m, "AT+CREG?", "+CREG: 0,0\r\nOK\r\n");
    response(m, "AT+CGREG?", "+CGREG: 0,0\r\nOK\r\n");
    response(m, "AT+CEREG?", "+CEREG: 0,0\r\nOK\r\n");
    response(m, "AT+CGATT?", "+CGATT: 0\r\nOK\r\n");
    response(m, "AT+CSQ", "+CSQ: 99,99\r\nOK\r\n");
    response(m, "AT+COPS?", "+COPS: 0\r\nOK\r\n");
    response(m, "AT+CPIN?", "ERROR\r\n", Result::InvalidState);
    response(m, "AT+CMEE=1", "OK\r\n");
    response(m, "AT+CPIN?", "+CME ERROR: 10\r\n", Result::InvalidState);
    response(m, "AT+CMEE=2", "OK\r\n");
    response(m, "AT+CPIN?", "+CME ERROR: SIM not inserted\r\n", Result::InvalidState);
    response(m, "AT+CGSN", "+CME ERROR: operation not supported\r\n", Result::Unsupported);
    response(m, "AT+CIMI", "+CME ERROR: operation not supported\r\n", Result::Unsupported);
    response(m, "ATD123", "+CME ERROR: operation not supported\r\n", Result::Unsupported);
    response(m, "AT+CMGS=1", "+CME ERROR: operation not supported\r\n", Result::Unsupported);
    const auto before = m.snapshot();
    constexpr std::array<std::string_view, 16> invalid{
        "", "AT\n", "AT\r\r", "AT+CMEE=3", "AT+CFUN=2", "AT+CFUN=1,1",
        "AT+CREG=01", "AT+CGREG=3", "AT+CEREG=2,1", "AT+COPS=1,2,\"310260\"",
        "AT+CGATT=1,0", "AT+CGACT=1,0", "AT+CGACT=1,3", "AT+CGPADDR=0",
        "AT+CGDCONT=1,\"IP\",\"internet\"", "AT+CGDCONT=1,\"IPV6\",\"idroid.simulated\""};
    for (auto text : invalid) {
        command(m, text, Result::Malformed); check(same(before, m.snapshot()));
    }
    std::array<char, kCommandLimit + 3> long_command{}; long_command.fill('A');
    command(m, {long_command.data(), long_command.size()}, Result::Malformed);
    const std::array<char, 3> nul{'A', 'T', 0};
    command(m, {nul.data(), nul.size()}, Result::Malformed);
    check(same(before, m.snapshot()));
    response(m, "ATE1", "OK\r\n");
    response(m, "AT", "AT\r\nOK\r\n");
    response(m, "ATE0", "ATE0\r\nOK\r\n");
    response(m, "AT+CFUN=1", "OK\r\n");
    result(m.setVirtualRegistration(true), Result::InvalidState);
    response(m, "AT+CGATT=1", "+CME ERROR: SIM not inserted\r\n", Result::InvalidState);
    result(m.setVirtualSim(Sim::VirtualTestSIM), Result::Accepted);
    response(m, "AT+CPIN?", "+CPIN: READY\r\nOK\r\n");
    result(m.setVirtualRegistration(true), Result::Accepted);
    response(m, "AT+CGATT=1", "+CME ERROR: operation not allowed\r\n", Result::InvalidState);
    m.disable(); check(!m.snapshot().enabled && m.queuedOutputs() == 0 && m.queuedPackets() == 0);
    result(m.enableSimulation(config()), Result::Accepted);
    check(m.snapshot().meta.session > first.meta.session);
}
void registrationAndContexts() {
    Modem m; result(m.enableSimulation(config()), Result::Accepted);
    response(m, "AT+CFUN?", "+CFUN: 0\r\nOK\r\n");
    response(m, "AT+CMEE?", "+CMEE: 0\r\nOK\r\n");
    constexpr std::array<std::string_view, 12> tests{
        "AT+CMEE=?", "AT+CFUN=?", "AT+CSQ=?", "AT+CREG=?", "AT+CGREG=?",
        "AT+CEREG=?", "AT+COPS=?", "AT+CGATT=?", "AT+CGDCONT=?", "AT+CGACT=?",
        "AT+CGPADDR=?", "AT+CGDCONT?"};
    for (auto text : tests) check(command(m, text).view().ends_with("OK\r\n"));
    response(m, "AT+CREG=1", "OK\r\n"); response(m, "AT+CGREG=2", "OK\r\n");
    response(m, "AT+CEREG=1", "OK\r\n");
    response(m, "AT+CFUN=1", "OK\r\n"); check(!m.snapshot().registered);
    result(m.setVirtualRegistration(true), Result::Accepted);
    Output urc;
    for (auto text : {"+CREG: 1\r\n", "+CGREG: 1\r\n", "+CEREG: 1\r\n"}) {
        check(m.pollOutput(urc)); check(urc.kind == OutputKind::Urc);
        check(urc.meta.source == Source::SIMULATED && urc.view() == text);
    }
    response(m, "AT+CREG?", "+CREG: 1,1\r\nOK\r\n");
    response(m, "AT+CSQ", "+CSQ: 21,99\r\nOK\r\n");
    response(m, "AT+COPS?", "+COPS: 0,0,\"iDroidSIMULATED\",7\r\nOK\r\n");
    response(m, "AT+COPS=1,2,\"00101\"", "OK\r\n");
    response(m, "AT+COPS?", "+COPS: 1,2,\"00101\",7\r\nOK\r\n");
    response(m, "AT+CGACT=1,1", "ERROR\r\n", Result::InvalidState);
    active(m); active(m, 2);
    response(m, "AT+CGATT?", "+CGATT: 1\r\nOK\r\n");
    response(m, "AT+CGACT?", "+CGACT: 1,1\r\n+CGACT: 2,1\r\nOK\r\n");
    response(m, "AT+CGPADDR", "+CGPADDR: 1,\"192.0.2.2\"\r\n+CGPADDR: 2,\"192.0.2.3\"\r\nOK\r\n");
    response(m, "AT+CGPADDR=2", "+CGPADDR: 2,\"192.0.2.3\"\r\nOK\r\n");
    response(m, "AT+CGDCONT?", "+CGDCONT: 1,\"IP\",\"idroid.simulated\",\"192.0.2.2\"\r\n+CGDCONT: 2,\"IP\",\"idroid.simulated\",\"192.0.2.3\"\r\nOK\r\n");
    command(m, "AT+CGDCONT=1,\"IP\",\"idroid.simulated\"", Result::InvalidState);
    const auto old = m.snapshot().meta.session;
    response(m, "AT+CGACT=0,1", "OK\r\n");
    check(m.snapshot().meta.session > old && m.snapshot().contexts[1].active);
    response(m, "AT+CGPADDR=1", "+CGPADDR: 1,\"0.0.0.0\"\r\nOK\r\n");
    response(m, "AT+CFUN=4", "OK\r\n"); drain(m);
    check(!m.snapshot().registered && !m.snapshot().attached && !m.snapshot().contexts[1].defined);
    registered(m); active(m);
    response(m, "AT+COPS=2", "OK\r\n"); drain(m);
    check(!m.snapshot().registered && !m.snapshot().contexts[0].defined);
    result(m.setVirtualRegistration(true), Result::InvalidState);
    response(m, "AT+COPS=0", "OK\r\n"); check(!m.snapshot().registered);
    result(m.setVirtualRegistration(true), Result::Accepted); drain(m); active(m);
    result(m.setVirtualSim(Sim::Absent), Result::Accepted); drain(m);
    check(!m.snapshot().registered && !m.snapshot().attached && !m.snapshot().contexts[0].defined);
    result(m.reset(), Result::Accepted);
    check(m.snapshot().sim == Sim::VirtualTestSIM && m.snapshot().cfun == 0 &&
          m.snapshot().reporting == std::array<uint8_t, 3>{} && !m.snapshot().contexts[0].defined);
}
void saturation() {
    Modem m; result(m.enableSimulation(config()), Result::Accepted); registered(m); active(m);
    response(m, "AT+CREG=1", "OK\r\n"); response(m, "AT+CGREG=1", "OK\r\n");
    response(m, "AT+CEREG=2", "OK\r\n");
    for (size_t i = 0; i < kOutputCapacity; ++i) result(m.submitAT("AT"), Result::Accepted);
    const auto old = m.snapshot();
    result(m.submitAT("AT+CFUN=0"), Result::QueueFull);
    result(m.submitAT("garbage"), Result::QueueFull);
    result(m.setVirtualRegistration(false), Result::QueueFull);
    result(m.setVirtualSim(Sim::Absent), Result::QueueFull);
    check(same(old, m.snapshot()) && m.queuedOutputs() == kOutputCapacity);
    Output out;
    check(m.pollOutput(out)); check(m.pollOutput(out)); check(m.pollOutput(out));
    result(m.submitAT("AT+CFUN=0"), Result::QueueFull); // Needs response + 3 URCs.
    check(same(old, m.snapshot()));
    check(m.pollOutput(out)); result(m.submitAT("AT+CFUN=0"), Result::Accepted);
    check(m.queuedOutputs() == kOutputCapacity && !m.snapshot().registered);
    drain(m); registered(m); active(m);
    Packet p = request(); const uint64_t session = m.snapshot().meta.session;
    for (size_t i = 0; i < kPacketCapacity; ++i)
        result(m.submitIPv4(1, session, p.view()), Result::Accepted);
    const auto current = m.snapshot();
    result(m.submitIPv4(1, session, p.view()), Result::QueueFull);
    check(same(current, m.snapshot()) && m.queuedPackets() == kPacketCapacity);
    for (size_t i = 0; i < kOutputCapacity; ++i) result(m.submitAT("AT"), Result::Accepted);
    result(m.submitAT("AT+CGATT=0"), Result::QueueFull);
    check(m.queuedPackets() == kPacketCapacity && same(current, m.snapshot()));
    result(m.reset(), Result::Accepted); // Documented explicit lifecycle barrier.
    check(m.queuedPackets() == 0 && m.queuedOutputs() == 0 && m.snapshot().meta.session != session);
}
void packetsAndConfig() {
    Modem m;
    Config c = config(); c.local = {8, 8, 8, 8};
    result(m.enableSimulation(c), Result::InvalidConfig); check(!m.snapshot().enabled);
    c = config(); c.peer = c.local; result(m.enableSimulation(c), Result::InvalidConfig);
    c = config(); c.peer[3] = 3; result(m.enableSimulation(c), Result::InvalidConfig);
    c = config(); c.local[3] = 254; result(m.enableSimulation(c), Result::InvalidConfig);
    c = config(); c.mtu = 577; result(m.enableSimulation(c), Result::InvalidConfig);
    c = config(); c.mtu = 127; result(m.enableSimulation(c), Result::InvalidConfig);
    c = config(); c.sim = static_cast<Sim>(99); result(m.enableSimulation(c), Result::InvalidConfig);
    c = config(); c.link = static_cast<Link>(99); result(m.enableSimulation(c), Result::InvalidConfig);
    check(Modem::testAddress({198, 51, 100, 7}) && Modem::testAddress({203, 0, 113, 9}));
    check(!Modem::testAddress({192, 0, 2, 0}) && !Modem::testAddress({192, 0, 2, 255}));
    result(m.enableSimulation(config()), Result::Accepted); registered(m); active(m); active(m, 2);
    const uint64_t session = m.snapshot().meta.session;
    for (size_t length : {size_t{28}, size_t{33}, kMaxMtu}) {
        Packet p = request(length);
        result(m.submitIPv4(1, session, p.view()), Result::Accepted);
        Packet reply; check(m.pollPacket(reply));
        check(reply.meta.source == Source::SIMULATED && reply.meta.session == session && reply.cid == 1);
        check(reply.size == p.size && reply.bytes[20] == 0 && reply.bytes[8] == 64);
        check(reply.bytes[15] == 1 && reply.bytes[19] == 2);
        check(Modem::checksum(reply.view().first(20)) == 0 && Modem::checksum(reply.view().subspan(20)) == 0);
        check(std::equal(p.bytes.begin() + 24, p.bytes.begin() + p.size, reply.bytes.begin() + 24));
    }
    Packet p = request(33, 2), reply;
    result(m.submitIPv4(2, session, p.view()), Result::Accepted); check(m.pollPacket(reply));
    check(reply.cid == 2 && reply.bytes[19] == 3);
    result(m.submitIPv4(0, session, p.view()), Result::Malformed);
    result(m.submitIPv4(3, session, p.view()), Result::Malformed);
    result(m.submitIPv4(2, session + 1, p.view()), Result::StaleSession);
    result(m.submitIPv4(1, session, p.view()), Result::Malformed);
    result(m.submitIPv4(2, session, p.view().first(19)), Result::Malformed);
    for (size_t offset : {size_t{0}, size_t{2}, size_t{8}, size_t{10}, size_t{12}, size_t{16}, size_t{20}, size_t{21}, size_t{22}, size_t{32}}) {
        auto bad = p; bad.bytes[offset] ^= 1;
        result(m.submitIPv4(2, session, bad.view()), Result::Malformed);
    }
    for (uint16_t flags : {uint16_t{0x8000}, uint16_t{0x2000}, uint16_t{1}}) {
        auto bad = p; put16(bad, 6, flags); repair(bad);
        result(m.submitIPv4(2, session, bad.view()), Result::Malformed);
    }
    auto bad = p; bad.bytes[9] = 17; repair(bad);
    result(m.submitIPv4(2, session, bad.view()), Result::Unsupported);
    bad = p; bad.bytes[8] = 0; repair(bad);
    result(m.submitIPv4(2, session, bad.view()), Result::Malformed);
    bad = p; bad.bytes[12] = 8; repair(bad);
    result(m.submitIPv4(2, session, bad.view()), Result::Malformed);
    bad = p; bad.bytes[20] = 0; repair(bad);
    result(m.submitIPv4(2, session, bad.view()), Result::Malformed);
    check(m.queuedPackets() == 0);
    result(m.submitIPv4(2, session, p.view()), Result::Accepted);
    result(m.setVirtualRegistration(false), Result::Accepted);
    check(m.queuedPackets() == 0 && !m.snapshot().contexts[1].defined);
    result(m.submitIPv4(2, session, p.view()), Result::StaleSession);
    result(m.submitIPv4(2, m.snapshot().meta.session, p.view()), Result::InvalidState);
    result(m.reset(), Result::Accepted); registered(m); active(m);
    p = request(); result(m.submitIPv4(1, m.snapshot().meta.session, p.view()), Result::Accepted);
    response(m, "AT+CGATT=0", "OK\r\n");
    check(m.queuedPackets() == 0 && !m.snapshot().attached && !m.snapshot().contexts[0].defined);
    m.disable(); result(m.submitIPv4(1, session, p.view()), Result::Disabled);
    c = config(); c.mtu = 128; result(m.enableSimulation(c), Result::Accepted); registered(m); active(m);
    p = request(129); result(m.submitIPv4(1, m.snapshot().meta.session, p.view()), Result::Malformed);
}
uint32_t randomValue(uint32_t& x) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x; }
void fuzz() {
    Modem m; result(m.enableSimulation(config()), Result::Accepted); registered(m); active(m);
    uint32_t rng = 0x514d4331;
    std::array<char, kCommandLimit + 4> text{};
    std::array<uint8_t, kMaxMtu + 16> bytes{};
    constexpr std::array<std::string_view, 8> seeds{
        "AT+CFUN=0", "AT+CMEE=2", "AT+CREG=1", "AT+CGATT=0", "AT+CGACT=0,1",
        "AT+CGDCONT=1,\"IP\",\"idroid.simulated\"", "AT+COPS=2", "AT+CGPADDR=2"};
    for (unsigned i = 0; i < 50000; ++i) {
        size_t n = randomValue(rng) % text.size();
        for (size_t j = 0; j < n; ++j) text[j] = static_cast<char>(randomValue(rng));
        if (i % 2 == 0) {
            const auto seed = seeds[randomValue(rng) % seeds.size()]; n = seed.size();
            std::copy(seed.begin(), seed.end(), text.begin());
            text[randomValue(rng) % n] = static_cast<char>(randomValue(rng));
        }
        const auto old = m.snapshot(); const size_t pending = m.queuedPackets();
        const auto status = m.submitAT({text.data(), n});
        check(status.source == Source::SIMULATED);
        if (status.result != Result::Accepted) {
            check(same(old, m.snapshot())); check(m.queuedPackets() == pending);
        }
        drain(m);
        if (!m.snapshot().registered || !m.snapshot().contexts[0].active) {
            result(m.reset(), Result::Accepted); registered(m); active(m);
        }
        n = randomValue(rng) % bytes.size();
        for (size_t j = 0; j < n; ++j) bytes[j] = static_cast<uint8_t>(randomValue(rng));
        if (i % 2 == 0) {
            const auto seed = request(33); n = seed.size;
            std::copy_n(seed.bytes.begin(), n, bytes.begin());
            bytes[randomValue(rng) % n] ^= static_cast<uint8_t>(1 + randomValue(rng) % 255);
        }
        const auto before = m.snapshot(); const size_t count = m.queuedPackets();
        const auto packet_status = m.submitIPv4(1, before.meta.session, {bytes.data(), n});
        check(same(before, m.snapshot()));
        if (packet_status.result != Result::Accepted) check(count == m.queuedPackets());
        Packet packet;
        while (m.pollPacket(packet)) {
            check(packet.meta.source == Source::SIMULATED && packet.size <= kMaxMtu);
            check(Modem::checksum(packet.view().first(20)) == 0);
            check(Modem::checksum(packet.view().subspan(20)) == 0);
        }
    }
}
} // namespace
int main() {
    defaultsAndSyntax(); registrationAndContexts(); saturation(); packetsAndConfig(); fuzz();
    std::printf("virtual_baseband: PASS (%u checks; 50000 AT + 50000 packet fuzz cases)\n", checks);
}
