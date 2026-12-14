// SPDX-License-Identifier: GPL-3.0-or-later
#include "../../kernel/virtual_bluetooth.hpp"
#include <cstdlib>
#include <initializer_list>
#include <iostream>
#include <vector>

namespace vb = idroid::virtual_bluetooth;
static size_t checks = 0;
#define CHECK(expr) do { ++checks; if (!(expr)) { std::cerr << __LINE__ << ": " #expr "\n"; std::abort(); } } while (false)
using Bytes = std::vector<uint8_t>;
static Bytes cmd(uint16_t opcode, Bytes parameters = {}) {
    Bytes out{1, static_cast<uint8_t>(opcode), static_cast<uint8_t>(opcode >> 8),
              static_cast<uint8_t>(parameters.size())};
    out.insert(out.end(), parameters.begin(), parameters.end());
    return out;
}
static vb::Packet take(vb::Controller& c) {
    vb::Packet p;
    CHECK(c.pollH4(p));
    CHECK(p.source == vb::Source::Simulated);
    CHECK(p.size <= p.bytes.size());
    if (p.bytes[0] == 4) CHECK(p.size == size_t{3} + p.bytes[2]);
    else CHECK(p.size == size_t{5} + p.bytes[3] + (size_t{p.bytes[4]} << 8));
    return p;
}
static void equal(const vb::Packet& p, Bytes expected) {
    CHECK(p.size == expected.size());
    CHECK(std::equal(p.view().begin(), p.view().end(), expected.begin()));
}
static void complete(vb::Controller& c, uint16_t op, Bytes params = {}, uint8_t status = 0) {
    CHECK(c.submitH4(cmd(op, params)) == vb::SubmitResult::Accepted);
    equal(take(c), {4, 0x0e, 4, 1, static_cast<uint8_t>(op), static_cast<uint8_t>(op >> 8), status});
}
static void masks(vb::Controller& c) {
    complete(c, 0x0c01, {0x10, 0, 0, 0, 0, 0, 0, 0x20}); // Disconnect + LE Meta.
    complete(c, 0x2001, {3, 0, 0, 0, 0, 0, 0, 0});
}
static vb::Config fixture() {
    vb::Config config;
    config.peripheral_count = 1;
    auto p = vb::Peripheral::named({1, 2, 3, 4, 5, 0xc0}, "fixture");
    CHECK(p.has_value());
    p->attribute_count = 3;
    p->attributes[0] = {1, 0xff01, true, true, {}, 3};
    p->attributes[0].value[0] = 'o'; p->attributes[0].value[1] = 'n'; p->attributes[0].value[2] = 'e';
    p->attributes[1] = {2, 0xff02, true, false, {}, 64};
    for (size_t i = 0; i < 64; ++i) p->attributes[1].value[i] = static_cast<uint8_t>(i);
    p->attributes[2] = {3, 0xff03, false, true, {}, 0};
    config.peripherals[0] = *p;
    return config;
}
static Bytes connection(const vb::Address& address = {1, 2, 3, 4, 5, 0xc0}) {
    Bytes p{0x10, 0, 0x10, 0, 0, 1};
    p.insert(p.end(), address.begin(), address.end());
    const Bytes rest{0, 0x18, 0, 0x28, 0, 0, 0, 0xc8, 0, 0, 0, 0, 0};
    p.insert(p.end(), rest.begin(), rest.end());
    return cmd(0x200d, p);
}
static void connect(vb::Controller& c) {
    CHECK(c.submitH4(connection()) == vb::SubmitResult::Accepted);
    equal(take(c), {4, 0x0f, 4, 0, 1, 0x0d, 0x20});
    equal(take(c), {4, 0x3e, 19, 1, 0, 1, 0, 0, 1, 1, 2, 3, 4, 5, 0xc0,
                    0x18, 0, 0, 0, 0xc8, 0, 0});
    CHECK(c.connected());
}
static Bytes acl(Bytes att, uint16_t handle = 1, uint16_t cid = 4) {
    Bytes f{2, static_cast<uint8_t>(handle), static_cast<uint8_t>(handle >> 8),
            static_cast<uint8_t>(att.size() + 4), 0, static_cast<uint8_t>(att.size()), 0,
            static_cast<uint8_t>(cid), static_cast<uint8_t>(cid >> 8)};
    f.insert(f.end(), att.begin(), att.end());
    return f;
}
static void attReply(vb::Controller& c, Bytes request, Bytes response) {
    CHECK(c.aclCredits() == 1);
    CHECK(c.submitH4(acl(request)) == vb::SubmitResult::Accepted);
    CHECK(c.aclCredits() == 0);
    CHECK(c.submitH4(acl(request)) == vb::SubmitResult::NoCredit);
    auto expected = acl(response, 0x2001);
    equal(take(c), expected);
    CHECK(c.aclCredits() == 0);
    equal(take(c), {4, 0x13, 5, 1, 1, 0, 1, 0});
    CHECK(c.aclCredits() == 1);
}
static void identityAndValidation() {
    vb::Controller c;
    CHECK(!c.enabled()); CHECK(c.aclCredits() == 0);
    CHECK(c.submitH4(cmd(0x0c03)) == vb::SubmitResult::Disabled);
    CHECK(c.advance() == 0);
    vb::Packet none; CHECK(!c.pollH4(none));
    CHECK(vb::Controller::source() == "SIMULATED");
    CHECK(vb::Controller::deviceName().find("SIMULATED") != std::string_view::npos);
    CHECK(!vb::Peripheral::named({1, 0, 0, 0, 0, 0xc0}, "abcdefghijklmnopq"));
    CHECK(!vb::Peripheral::named({1, 0, 0, 0, 0, 0xc0}, "bad\n"));
    auto config = fixture();
    auto bad = config; bad.peripheral_count = vb::kMaxPeripherals + 1;
    CHECK(!c.enableSimulation(bad)); CHECK(!c.enabled());
    bad = config; bad.peripherals[0].address[5] = 0;
    CHECK(!c.enableSimulation(bad));
    bad = config; bad.peripherals[0].address = {0, 0, 0, 0, 0, 0xc0};
    CHECK(!c.enableSimulation(bad));
    bad = config; bad.peripherals[0].address.fill(0xff);
    CHECK(!c.enableSimulation(bad));
    bad = config; bad.peripherals[0].advertising[5] = 'X';
    CHECK(!c.enableSimulation(bad));
    bad = config; bad.peripherals[0].attribute_count = vb::kMaxAttributes + 1;
    CHECK(!c.enableSimulation(bad));
    bad = config; bad.peripherals[0].attributes[1].handle = 1;
    CHECK(!c.enableSimulation(bad));
    bad = config; bad.peripherals[0].attributes[1].size = 65;
    CHECK(!c.enableSimulation(bad));
    bad = config; bad.peripheral_count = 2; bad.peripherals[1] = bad.peripherals[0];
    CHECK(!c.enableSimulation(bad));
    CHECK(c.enableSimulation(config)); CHECK(c.enabled());
    CHECK(!c.enableSimulation(config)); CHECK(c.queued() == 0);
    CHECK(c.submitH4(cmd(0x1001)) == vb::SubmitResult::Accepted);
    equal(take(c), {4, 0x0e, 12, 1, 1, 0x10, 0, 6, 1, 0, 6, 0xff, 0xff, 1, 0});
    CHECK(c.submitH4(cmd(0x1009)) == vb::SubmitResult::Accepted);
    equal(take(c), {4, 0x0e, 10, 1, 9, 0x10, 0, 1, 0, 0, 0, 0, 2});
    CHECK(c.submitH4(cmd(0x1003)) == vb::SubmitResult::Accepted);
    equal(take(c), {4, 0x0e, 12, 1, 3, 0x10, 0, 0, 0, 0, 0, 0x60, 0, 0, 0});
    CHECK(c.submitH4(cmd(0x2003)) == vb::SubmitResult::Accepted);
    equal(take(c), {4, 0x0e, 12, 1, 3, 0x20, 0, 0, 0, 0, 0, 0, 0, 0, 0});
    CHECK(c.submitH4(cmd(0x2002)) == vb::SubmitResult::Accepted);
    equal(take(c), {4, 0x0e, 7, 1, 2, 0x20, 0, 27, 0, 1});
    CHECK(c.submitH4(cmd(0x1005)) == vb::SubmitResult::Accepted);
    equal(take(c), {4, 0x0e, 11, 1, 5, 0x10, 0, 0, 0, 0, 0, 0, 0, 0});
    CHECK(c.submitH4(cmd(0x201c)) == vb::SubmitResult::Accepted);
    equal(take(c), {4, 0x0e, 12, 1, 0x1c, 0x20, 0, 0x50, 0, 0, 0, 0, 0, 0, 0});
    CHECK(c.submitH4(cmd(0x1002)) == vb::SubmitResult::Accepted);
    auto bits = take(c);
    CHECK(bits.size == 71);
    std::array<uint8_t, 64> expected{}; // Independent public table 6.27 oracle.
    expected[0] = 0x20; expected[5] = 0xc0; expected[14] = 0xa8; expected[15] = 2;
    expected[25] = 7; expected[26] = 0x1c; expected[28] = 8;
    for (size_t i = 0; i < 64; ++i) {
        CHECK(bits.bytes[i + 7] == expected[i]);
        CHECK(vb::Controller::supportedCommands()[i] == expected[i]);
    }
    CHECK(expected[14] == 0xa8); // Self-query bit14:4 is reserved in the public table.
    CHECK(expected[26] == 0x1c); // No cancel/filter-list/encryption claim.
    complete(c, 0xfc01, {}, 1); // Unknown vendor command.
    complete(c, 0x200e, {}, 1); // Unsupported create-cancel.
    CHECK(c.submitH4({}) == vb::SubmitResult::Malformed);
    CHECK(c.submitH4(Bytes{1}) == vb::SubmitResult::Malformed);
    CHECK(c.submitH4(Bytes{4, 0}) == vb::SubmitResult::Unsupported);
    CHECK(c.submitH4(Bytes{1, 3, 0x0c}) == vb::SubmitResult::Malformed);
    equal(take(c), {4, 0x0e, 4, 1, 3, 0x0c, 0x12});
    CHECK(c.submitH4(Bytes{1, 3, 0x0c, 1}) == vb::SubmitResult::Malformed);
    equal(take(c), {4, 0x0e, 4, 1, 3, 0x0c, 0x12});
    CHECK(c.submitH4(cmd(0x0c03, {0})) == vb::SubmitResult::Malformed);
    equal(take(c), {4, 0x0e, 4, 1, 3, 0x0c, 0x12});
    CHECK(c.submitH4(cmd(0x200d)) == vb::SubmitResult::Malformed);
    equal(take(c), {4, 0x0f, 4, 0x12, 1, 0x0d, 0x20});
    c.disable(); CHECK(!c.enabled()); CHECK(c.queued() == 0);
    CHECK(c.submitH4(cmd(0x1001)) == vb::SubmitResult::Disabled);
    CHECK(c.enableSimulation({}));
    masks(c); complete(c, 0x200c, {1, 0}); CHECK(c.advance() == 0); // No implicit peripheral.
}
static void scanAndBackpressure() {
    vb::Controller c; CHECK(c.enableSimulation(fixture()));
    complete(c, 0x200b, {0, 0x10, 0, 0x10, 0, 0, 0});
    complete(c, 0x200b, {1, 0x10, 0, 0x10, 0, 0, 0}, 0x11);
    complete(c, 0x200b, {0, 3, 0, 0x10, 0, 0, 0}, 0x12);
    complete(c, 0x200b, {0, 0x10, 0, 0x11, 0, 0, 0}, 0x12);
    complete(c, 0x200b, {0, 0x10, 0, 0x10, 0, 1, 0}, 0x11);
    complete(c, 0x200c, {2, 0}, 0x12); CHECK(!c.scanning());
    complete(c, 0x200c, {1, 1});
    CHECK(c.advance() == 0); // LE Meta disabled by standard Reset defaults.
    masks(c); CHECK(c.advance() == 1);
    auto adv = take(c); const auto config = fixture(); const auto& p = config.peripherals[0];
    Bytes expected{4, 0x3e, static_cast<uint8_t>(12 + p.advertising_size), 2, 1, 0, 1, 1, 2, 3, 4, 5, 0xc0,
                   static_cast<uint8_t>(p.advertising_size)};
    expected.insert(expected.end(), p.advertising.begin(), p.advertising.begin() + p.advertising_size);
    expected.push_back(static_cast<uint8_t>(-40)); equal(adv, expected);
    CHECK(c.advance() == 0);
    complete(c, 0x200c, {1, 1}); CHECK(c.advance() == 0); // Repeat does not bypass duplicate filter.
    complete(c, 0x200b, {0, 0x10, 0, 0x10, 0, 0, 0}, 0x0c);
    complete(c, 0x200c, {0, 0}); CHECK(c.advance() == 0);
    complete(c, 0x200c, {1, 0}); CHECK(c.advance() == 1); take(c);
    CHECK(c.advance() == 1); take(c);
    complete(c, 0x2001, {0, 0, 0, 0, 0, 0, 0, 0}); CHECK(c.advance() == 0);
    complete(c, 0x2001, {3, 0, 0, 0, 0, 0, 0, 0});
    for (size_t i = 0; i < vb::kQueueCapacity; ++i) CHECK(c.advance() == 1);
    CHECK(c.queued() == vb::kQueueCapacity); CHECK(c.advance() == 0);
    CHECK(c.submitH4(cmd(0x200c, {0, 0})) == vb::SubmitResult::QueueFull);
    CHECK(c.scanning()); CHECK(c.queued() == vb::kQueueCapacity);
    take(c); CHECK(c.submitH4(cmd(0x200c, {0, 0})) == vb::SubmitResult::Accepted);
    CHECK(!c.scanning());
    // Reset can recover saturation and discard every stale advertisement/completion.
    CHECK(c.submitH4(cmd(0x0c03)) == vb::SubmitResult::Accepted);
    CHECK(c.queued() == 1); CHECK(!c.scanning()); CHECK(!c.connected());
    equal(take(c), {4, 0x0e, 4, 1, 3, 0x0c, 0});
    complete(c, 0x0c03); complete(c, 0x200c, {1, 1}); CHECK(c.advance() == 0);
    masks(c); CHECK(c.advance() == 1); take(c);
    complete(c, 0x200c, {0, 0});
    auto many = fixture(); many.peripheral_count = 4;
    for (size_t i = 1; i < 4; ++i) {
        many.peripherals[i] = many.peripherals[0]; many.peripherals[i].address[0] = static_cast<uint8_t>(i + 1);
    }
    c.disable(); CHECK(c.enableSimulation(many)); masks(c); complete(c, 0x200c, {1, 1});
    for (size_t i = 0; i < 31; ++i) CHECK(c.submitH4(cmd(0x1009)) == vb::SubmitResult::Accepted);
    CHECK(c.advance() == 1); CHECK(c.queued() == 32);
    while (c.queued()) take(c);
    CHECK(c.advance() == 3); while (c.queued()) take(c);
    CHECK(c.advance() == 0); // Queue-full peripherals were not falsely marked seen.
}
static void connectionAndAtt() {
    vb::Controller c; CHECK(c.enableSimulation(fixture())); masks(c);
    auto invalid = connection(); invalid[4 + 13] = 5;
    CHECK(c.submitH4(invalid) == vb::SubmitResult::Accepted);
    equal(take(c), {4, 0x0f, 4, 0x12, 1, 0x0d, 0x20}); CHECK(!c.connected());
    CHECK(c.submitH4(connection({2, 2, 3, 4, 5, 0xc0})) == vb::SubmitResult::Accepted);
    equal(take(c), {4, 0x0f, 4, 0, 1, 0x0d, 0x20});
    auto failed = take(c); CHECK(failed.bytes[4] == 0x3e); CHECK(!c.connected());
    connect(c);
    CHECK(c.submitH4(connection()) == vb::SubmitResult::Accepted);
    equal(take(c), {4, 0x0f, 4, 0x0c, 1, 0x0d, 0x20});
    complete(c, 0x200c, {1, 0}, 0x0c); CHECK(!c.scanning());
    attReply(c, {2, 0x40, 0}, {3, 23, 0});
    attReply(c, {2, 22, 0}, {1, 2, 0, 0, 4});
    attReply(c, {0x0a, 1, 0}, {0x0b, 'o', 'n', 'e'});
    attReply(c, {0x12, 1, 0, 't', 'w', 'o'}, {0x13});
    attReply(c, {0x0a, 1, 0}, {0x0b, 't', 'w', 'o'});
    attReply(c, {0x0c, 1, 0, 0, 0}, {1, 0x0c, 1, 0, 0x0b}); // Not a long attribute.
    attReply(c, {0x12, 2, 0, 1}, {1, 0x12, 2, 0, 3});
    attReply(c, {0x0a, 3, 0}, {1, 0x0a, 3, 0, 2});
    attReply(c, {0x0a, 9, 0}, {1, 0x0a, 9, 0, 1});
    attReply(c, {0x0a, 1}, {1, 0x0a, 0, 0, 4});
    attReply(c, {0x04, 1, 0, 0xff, 0xff}, {1, 4, 0, 0, 6}); // Discovery not implemented.
    Bytes slice{0x0d}; for (uint8_t i = 22; i < 44; ++i) slice.push_back(i);
    attReply(c, {0x0c, 2, 0, 22, 0}, slice);
    attReply(c, {0x0c, 2, 0, 64, 0}, {0x0d}); // Exact-end offset is valid.
    attReply(c, {0x0c, 2, 0, 65, 0}, {1, 0x0c, 2, 0, 7});
    Bytes max_write{0x12, 1, 0}; max_write.insert(max_write.end(), 20, 0x7f);
    attReply(c, max_write, {0x13});
    Bytes max_read{0x0b}; max_read.insert(max_read.end(), 20, 0x7f);
    attReply(c, {0x0a, 1, 0}, max_read);
    attReply(c, {0x12, 1, 0}, {0x13}); // Empty writable value is not malformed.
    attReply(c, {0x0a, 1, 0}, {0x0b});
    CHECK(c.submitH4(acl({0x52, 1, 0, 'x'})) == vb::SubmitResult::Accepted);
    equal(take(c), {4, 0x13, 5, 1, 1, 0, 1, 0}); // Write Command has no ATT reply.
    attReply(c, {0x0a, 1, 0}, {0x0b, 'x'});
    CHECK(c.submitH4(acl({0x44})) == vb::SubmitResult::Accepted);
    equal(take(c), {4, 0x13, 5, 1, 1, 0, 1, 0}); // Unsupported command also has no reply.
    CHECK(c.submitH4(acl({0x0a, 1, 0}, 0x1001)) == vb::SubmitResult::Unsupported);
    CHECK(c.submitH4(acl({0x0a, 1, 0}, 2)) == vb::SubmitResult::Unsupported);
    CHECK(c.submitH4(acl({0x0a, 1, 0}, 1, 5)) == vb::SubmitResult::Unsupported);
    auto malformed = acl({0x0a, 1, 0}); malformed[5] = 4;
    CHECK(c.submitH4(malformed) == vb::SubmitResult::Malformed);
    CHECK(c.submitH4(acl(Bytes(24, 0))) == vb::SubmitResult::Malformed);
    CHECK(c.aclCredits() == 1); CHECK(c.queued() == 0);
    for (size_t i = 0; i < 31; ++i) CHECK(c.submitH4(cmd(0x1001)) == vb::SubmitResult::Accepted);
    CHECK(c.submitH4(acl({0x12, 1, 0, 'b'})) == vb::SubmitResult::QueueFull);
    while (c.queued()) take(c);
    attReply(c, {0x0a, 1, 0}, {0x0b, 'x'}); // Failed enqueue did not write the attribute.
    complete(c, 0x0c01, Bytes(8, 0));
    attReply(c, {0x0a, 1, 0}, {0x0b, 'x'}); // Credits cannot be disabled by event mask.
    CHECK(c.submitH4(cmd(0x0406, {1, 0, 0x13})) == vb::SubmitResult::Accepted);
    equal(take(c), {4, 0x0f, 4, 0, 1, 6, 4}); CHECK(!c.connected()); CHECK(c.queued() == 0);
    CHECK(c.submitH4(cmd(0x0406, {1, 0, 0x13})) == vb::SubmitResult::Accepted);
    equal(take(c), {4, 0x0f, 4, 2, 1, 6, 4});
    masks(c); connect(c);
    CHECK(c.submitH4(cmd(0x0406, {1, 0, 0x13})) == vb::SubmitResult::Accepted);
    equal(take(c), {4, 0x0f, 4, 0, 1, 6, 4});
    equal(take(c), {4, 5, 4, 0, 1, 0, 0x16});
    connect(c);
    CHECK(c.submitH4(acl({0x12, 1, 0, 'z'})) == vb::SubmitResult::Accepted);
    CHECK(c.aclCredits() == 0);
    complete(c, 0x0c03); // Drops queued ACL reply/credit and restores initial attributes.
    CHECK(c.aclCredits() == 1); CHECK(!c.connected());
    masks(c); connect(c); attReply(c, {0x0a, 1, 0}, {0x0b, 'o', 'n', 'e'});
}
static void boundedFuzz() {
    vb::Controller c; CHECK(c.enableSimulation(fixture()));
    uint32_t seed = 0x12345678;
    auto random = [&]() { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; };
    for (size_t i = 0; i < 100000; ++i) {
        Bytes f(random() % 300);
        for (auto& b : f) b = static_cast<uint8_t>(random());
        if (i % 3 == 0 && f.size() >= 4) { f[0] = 1; f[3] = static_cast<uint8_t>(f.size() - 4); }
        if (i % 3 == 1 && f.size() >= 5) { f[0] = 2; f[3] = static_cast<uint8_t>(f.size() - 5); f[4] = 0; }
        const auto before = c.queued(); const auto result = c.submitH4(f);
        CHECK(c.queued() <= vb::kQueueCapacity);
        if (result == vb::SubmitResult::QueueFull || result == vb::SubmitResult::NoCredit)
            CHECK(c.queued() == before);
        if (i % 17 == 0) {
            CHECK(c.submitH4(cmd(0x0c03)) == vb::SubmitResult::Accepted);
            CHECK(c.queued() == 1); take(c); CHECK(!c.connected()); CHECK(!c.scanning());
        } else if (i % 5 == 0) {
            while (c.queued()) take(c);
        }
    }
}
static void connectedAttFuzz() {
    vb::Controller c; CHECK(c.enableSimulation(fixture())); masks(c); connect(c);
    uint32_t seed = 0x87654321;
    auto random = [&]() { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; };
    for (size_t i = 0; i < 10000; ++i) {
        Bytes request(random() % 30);
        for (auto& b : request) b = static_cast<uint8_t>(random());
        if (request.size() >= 3 && i % 2 == 0) {
            constexpr std::array<uint8_t, 4> ops{0x0a, 0x0c, 0x12, 0x52};
            request[0] = ops[random() % ops.size()];
            request[1] = static_cast<uint8_t>(1 + random() % 3); request[2] = 0;
        }
        const auto before = c.queued(); const auto result = c.submitH4(acl(request));
        CHECK(c.connected()); CHECK(c.queued() <= vb::kQueueCapacity);
        if (result == vb::SubmitResult::NoCredit || result == vb::SubmitResult::QueueFull)
            CHECK(c.queued() == before);
        if (i % 7 == 0) {
            while (c.queued()) {
                const auto p = take(c);
                if (p.bytes[0] == 2) CHECK(p.bytes[5] <= vb::kAttMtu);
            }
            CHECK(c.aclCredits() == 1);
        }
    }
    while (c.queued()) take(c);
    CHECK(c.aclCredits() == 1);
}
int main() {
    identityAndValidation(); scanAndBackpressure(); connectionAndAtt(); boundedFuzz(); connectedAttFuzz();
    std::cout << "virtual_bluetooth_test: " << checks << " checks passed; 100000 bounded H4 + 10000 connected ATT fuzz frames; SIMULATED only\n";
}
