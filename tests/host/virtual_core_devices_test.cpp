// SPDX-License-Identifier: GPL-3.0-or-later
// Host harness uses the production core dispatcher/ISSP/fileport registry and
// real Go worker. Shared-arena allocation/lock use portable x86 host wrappers;
// the arm64 implementation is compiled by the complete NDK kernel build.
#include "../../kernel/virtual_core_devices.hpp"
#include "../../kernel/virtual_baseband.hpp"
#include "../../kernel/sep_rpc.hpp"
#include "../../kernel/fileport.h"
#include "../../kernel/shm.h"
#include <cassert>
#include <source_location>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <linux/futex.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

namespace idroid::shm {
void init() {}
void* alloc(size_t n) {
    void* p = mmap(nullptr, (n + 4095) & ~size_t{4095}, PROT_READ | PROT_WRITE,
                   MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    assert(p != MAP_FAILED); return p;
}
void Lock::lock() {
    uint32_t zero = 0;
    while (!s_.compare_exchange_weak(zero, 1, std::memory_order_acquire)) {
        zero = 0; syscall(SYS_futex, &s_, FUTEX_WAIT, 1, nullptr, nullptr, 0);
    }
}
void Lock::unlock() { s_.store(0, std::memory_order_release); syscall(SYS_futex, &s_, FUTEX_WAKE, 1, nullptr, nullptr, 0); }
} // namespace idroid::shm

namespace idroid::fileport {
namespace { detail::NativeEndpoints native; }
bool register_native_endpoint(int fd) { return native.add(fd); }
bool is_native_endpoint(int fd) { return native.contains(fd); }
bool is_endpoint(int fd) { return native.contains(fd); }
} // portable wrappers; production fileport.cpp also uses detail::NativeEndpoints

namespace core_test {
using namespace idroid;
constexpr int32_t bad = static_cast<int32_t>(0xe00002c2), not_ready = static_cast<int32_t>(0xe00002d8);
constexpr int32_t privilege = static_cast<int32_t>(0xe00002c1), io_error = static_cast<int32_t>(0xe00002bc);
unsigned checks = 0;
void check(bool b, std::source_location loc = std::source_location::current()) { ++checks; if (!b) std::fprintf(stderr, "failed check %u at line %u%c", checks, loc.line(), 10); assert(b); }
template<class T> T request() { T v{}; v.header = {1, sizeof(T)}; return v; }
template<class I, class O> int32_t call(const char* service, uint32_t op, const I& in, O& out) {
    return virtual_core_devices::method(service, op,
        {reinterpret_cast<const uint8_t*>(&in), sizeof in},
        {reinterpret_cast<uint8_t*>(&out), sizeof out});
}
idroid_vc_header head{1, 8};
idroid_vc_sep_info info{};
idroid_vc_sep_reply reply{};
idroid_vc_bb_info bb{};
idroid_vc_bb_output text{};
int control(uint32_t op) { return call(IDROID_VC_SEP_SERVICE, op, head, info); }
idroid_vc_sep_request wrapped_request() {
    auto v = request<idroid_vc_sep_request>(); v.access_class = 3; v.domain = 7; v.data_length = 32;
    for (unsigned i = 0; i < v.data_length; ++i) v.data[i] = static_cast<uint8_t>(i);
    return v;
}
void at(const char* command, int32_t expected = 0) {
    auto v = request<idroid_vc_bb_at>(); v.source = 1; v.length = static_cast<uint32_t>(strlen(command));
    memcpy(v.bytes, command, v.length); idroid_vc_header out{};
    check(call(IDROID_VC_BASEBAND_SERVICE, IDROID_VC_BB_AT_SUBMIT, v, out) == expected);
    check(call(IDROID_VC_BASEBAND_SERVICE, IDROID_VC_BB_OUTPUT_POLL, head, text) == 0);
    check(text.source == 1 && text.length > 0 && !text.reserved);
}
void transport() {
    using namespace sep_rpc;
    for (int scenario = 0; scenario < 4; ++scenario) {
        int fds[2]; check(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0);
        pid_t child = fork(); check(child >= 0);
        if (!child) {
            close(fds[0]); std::array<uint8_t, 48> h{};
            if (!transfer(fds[1], h, false, milliseconds() + 1000)) _exit(1);
            if (scenario == 0) {
                for (unsigned i = 0; i < 48; i += 3)
                    if (send(fds[1], h.data() + i, 3, MSG_NOSIGNAL) != 3) _exit(1);
            } else if (scenario == 1) {
                h[8] ^= 1; send(fds[1], h.data(), h.size(), MSG_NOSIGNAL);
            } else if (scenario == 2) {
                put(h, 34, 1000, 2); send(fds[1], h.data(), h.size(), MSG_NOSIGNAL);
            } else {
                pollfd p{fds[1], POLLIN, 0}; poll(&p, 1, 200);
            }
            close(fds[1]); _exit(0);
        }
        close(fds[1]); Reply r;
        const int64_t start = milliseconds();
        bool ok = exchange(fds[0], Info, 123, 42, 0, 0, {}, {}, r, 50);
        check(ok == (scenario == 0));
        if (scenario == 0) check(r.status == OK && !r.handle_length && !r.data_length);
        if (scenario == 1 || scenario == 2) check(errno == EPROTO);
        if (scenario == 3) check(errno == ETIMEDOUT && milliseconds() - start < 500);
        close(fds[0]); int status; check(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
    }
}
void profile(const char* worker, bool allow, bool compatibility) {
    check(virtual_core_devices::init(true, worker, compatibility, allow));
    check(virtual_core_devices::present());
    check(virtual_core_devices::compatibility_enabled() == compatibility);
    if (compatibility) {
        // First compatibility operation, before any owned Boot/control call.
        uint8_t first[32]{}, wrapped[40]{}, plain[32]{};
        for (unsigned i = 0; i < sizeof first; ++i) first[i] = static_cast<uint8_t>(i);
        check(virtual_core_devices::compatibility_wrap(false, 7, first, wrapped) == 0);
        check(memcmp(first, wrapped, sizeof first) != 0);
        check(virtual_core_devices::compatibility_wrap(true, 7, wrapped, plain) == 0);
        check(memcmp(first, plain, sizeof first) == 0);
        check(virtual_core_devices::compatibility_wrap(true, 6, wrapped, plain) == bad);
        wrapped[4] ^= 1;
        check(virtual_core_devices::compatibility_wrap(true, 7, wrapped, plain) == bad);
    }
    check(virtual_core_devices::open(IDROID_VC_SEP_SERVICE, 0) == 0);
    check(virtual_core_devices::open(IDROID_VC_BASEBAND_SERVICE, 1) != 0);
    int endpoint = -1, count = 0;
    for (int i = 2000; i < 2100; ++i) if (fileport::is_native_endpoint(i)) { endpoint = i; ++count; }
    check(count == 1 && endpoint >= 2000 && fileport::is_endpoint(endpoint));
    check(fcntl(endpoint, F_GETFD) & FD_CLOEXEC);
    int low = open("/dev/null", O_RDONLY); check(low >= 0);
    int high = fcntl(low, F_DUPFD_CLOEXEC, 2000); close(low);
    check(high >= 2000 && high != endpoint && !fileport::is_endpoint(high));
    uint8_t byte; check(read(high, &byte, 1) == 0); close(high);
    check(control(IDROID_VC_SEP_INFO) == 0);
    check(info.powered == compatibility && info.locked && !info.first_unlock &&
          info.test_unlock_authorized == allow);
    check(!info.hardware_protected && !info.apple_credentials && info.source == 1);
    check(strcmp(info.source_label, "SOFTWARE_SIMULATED") == 0);
    check(control(IDROID_VC_SEP_BOOT) == 0 && info.powered && info.locked);
    check(control(IDROID_VC_SEP_TEST_UNLOCK) == (allow ? 0 : privilege));
    if (allow) check(info.first_unlock && !info.locked);
    check(control(IDROID_VC_SEP_LOCK) == 0);
    auto v = wrapped_request(); v.access_class = 1;
    check(call(IDROID_VC_SEP_SERVICE, IDROID_VC_SEP_WRAP, v, reply) == not_ready);
    v.access_class = 3;
    check(call(IDROID_VC_SEP_SERVICE, IDROID_VC_SEP_WRAP, v, reply) == 0 && reply.length == 40);
    auto un = v; un.data_length = reply.length; memcpy(un.data, reply.data, reply.length);
    check(call(IDROID_VC_SEP_SERVICE, IDROID_VC_SEP_UNWRAP, un, reply) == 0 && reply.length == 32);
    check(memcmp(reply.data, v.data, 32) == 0);
    un.domain = 6; check(call(IDROID_VC_SEP_SERVICE, IDROID_VC_SEP_UNWRAP, un, reply) == bad); un.domain = 7;
    un.data[4] ^= 1; check(call(IDROID_VC_SEP_SERVICE, IDROID_VC_SEP_UNWRAP, un, reply) == bad); un.data[4] ^= 1;
    uint8_t kw[40]{}, plain[32]{};
    if (compatibility) {
        check(virtual_core_devices::compatibility_wrap(false, 7, {v.data, 32}, kw) == 0);
        check(virtual_core_devices::compatibility_wrap(true, 7, kw, plain) == 0 && memcmp(v.data, plain, 32) == 0);
    } else {
        check(virtual_core_devices::compatibility_wrap(false, 7, {v.data, 32}, kw) ==
              static_cast<int32_t>(0xe00002c7));
    }
    auto invalid = v; invalid.data[256] = 1;
    check(call(IDROID_VC_SEP_SERVICE, IDROID_VC_SEP_WRAP, invalid, reply) == bad);
    invalid = v; invalid.header.version = 2;
    check(call(IDROID_VC_SEP_SERVICE, IDROID_VC_SEP_WRAP, invalid, reply) == bad);
    invalid = v; invalid.signature_length = 1;
    check(call(IDROID_VC_SEP_SERVICE, IDROID_VC_SEP_WRAP, invalid, reply) == bad);
    auto key = request<idroid_vc_sep_request>(); key.access_class = 3;
    check(call(IDROID_VC_SEP_SERVICE, IDROID_VC_SEP_P256_GENERATE, key, reply) == 0 && reply.length == 65);
    memcpy(key.handle, reply.handle, 64);
    check(call(IDROID_VC_SEP_SERVICE, IDROID_VC_SEP_P256_PUBLIC, key, reply) == 0 && reply.length == 65);
    key.data_length = 5; memcpy(key.data, "hello", 5);
    check(call(IDROID_VC_SEP_SERVICE, IDROID_VC_SEP_P256_SIGN, key, reply) == 0 && reply.length >= 8 && reply.length <= 72);
    key.signature_length = reply.length; memcpy(key.signature, reply.data, reply.length);
    check(call(IDROID_VC_SEP_SERVICE, IDROID_VC_SEP_P256_VERIFY, key, reply) == 0 && reply.length == 1 && reply.data[0] == 1);
    key.data[0] ^= 1;
    check(call(IDROID_VC_SEP_SERVICE, IDROID_VC_SEP_P256_VERIFY, key, reply) == 0 && reply.data[0] == 0);
    key.data[0] ^= 1;
    pid_t child = fork(); check(child >= 0);
    if (!child) {
        check(fileport::is_endpoint(endpoint));
        check(control(IDROID_VC_SEP_RESET) == privilege);
        check(control(IDROID_VC_SEP_BOOT) == privilege);
        auto signing = key; signing.signature_length = 0; memset(signing.signature, 0, sizeof signing.signature);
        check(call(IDROID_VC_SEP_SERVICE, IDROID_VC_SEP_P256_SIGN, signing, reply) == privilege);
        for (int i = 0; i < 20; ++i) check(control(IDROID_VC_SEP_INFO) == 0);
        _exit(0);
    }
    for (int i = 0; i < 20; ++i) check(control(IDROID_VC_SEP_INFO) == 0);
    int status; check(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
    key.data_length = key.signature_length = 0; memset(key.data, 0, sizeof key.data); memset(key.signature, 0, sizeof key.signature);
    check(call(IDROID_VC_SEP_SERVICE, IDROID_VC_SEP_DESTROY, key, reply) == 0 && !reply.length);
    check(call(IDROID_VC_SEP_SERVICE, IDROID_VC_SEP_P256_PUBLIC, key, reply) == bad);
    check(control(IDROID_VC_SEP_RESET) == 0 && info.locked);
    check(call(IDROID_VC_SEP_SERVICE, IDROID_VC_SEP_UNWRAP, un, reply) == bad);
    check(call(IDROID_VC_BASEBAND_SERVICE, IDROID_VC_BB_INFO, head, bb) == 0 && !bb.enabled && bb.source == 1);
    auto enable = request<idroid_vc_bb_enable>(); enable.source = 1; enable.icmp_echo = 1; enable.mtu = 576;
    const uint8_t local[]{192,0,2,2}, peer[]{192,0,2,1};
    memcpy(enable.local, local, 4); memcpy(enable.peer, peer, 4);
    check(call(IDROID_VC_BASEBAND_SERVICE, IDROID_VC_BB_ENABLE, enable, bb) == 0 && bb.enabled && !bb.registered);
    at("AT+CFUN=1"); at("AT+CGATT=1", not_ready);
    auto test = request<idroid_vc_bb_test>(); test.source = 1; test.value = 1;
    check(call(IDROID_VC_BASEBAND_SERVICE, IDROID_VC_BB_TEST_SIM, test, bb) == 0);
    check(call(IDROID_VC_BASEBAND_SERVICE, IDROID_VC_BB_TEST_REGISTRATION, test, bb) == 0 && bb.registered);
    at("AT+CGATT=1"); at("AT+CGDCONT=1,\"IP\",\"idroid.simulated\""); at("AT+CGACT=1,1");
    check(call(IDROID_VC_BASEBAND_SERVICE, IDROID_VC_BB_INFO, head, bb) == 0 && bb.context1_active);
    auto packet = request<idroid_vc_bb_packet>(); packet.source = 1; packet.cid = 1; packet.session = bb.session; packet.length = 32;
    packet.bytes[0] = 0x45; packet.bytes[3] = 32; packet.bytes[6] = 0x40; packet.bytes[8] = 32; packet.bytes[9] = 1;
    memcpy(packet.bytes + 12, local, 4); memcpy(packet.bytes + 16, peer, 4); packet.bytes[20] = 8;
    auto sum = virtual_baseband::Modem::checksum({packet.bytes + 20, 12}); packet.bytes[22] = sum >> 8; packet.bytes[23] = sum;
    sum = virtual_baseband::Modem::checksum({packet.bytes, 20}); packet.bytes[10] = sum >> 8; packet.bytes[11] = sum;
    idroid_vc_header ack{}; check(call(IDROID_VC_BASEBAND_SERVICE, IDROID_VC_BB_PACKET_SUBMIT, packet, ack) == 0);
    idroid_vc_bb_packet received{}; check(call(IDROID_VC_BASEBAND_SERVICE, IDROID_VC_BB_PACKET_POLL, head, received) == 0);
    check(received.source == 1 && received.length == 32 && received.bytes[20] == 0 && received.session == packet.session);
    check(virtual_baseband::Modem::checksum({received.bytes, 20}) == 0);
    check(call(IDROID_VC_BASEBAND_SERVICE, IDROID_VC_BB_RESET, head, bb) == 0 && !bb.test_sim && bb.session > packet.session);
    check(call(IDROID_VC_BASEBAND_SERVICE, IDROID_VC_BB_PACKET_SUBMIT, packet, ack) == bad);
    check(call(IDROID_VC_BASEBAND_SERVICE, IDROID_VC_BB_STOP, head, bb) == 0 && !bb.enabled);
    check(control(IDROID_VC_SEP_OFF) == 0 && !info.powered);
    shutdown(endpoint, SHUT_RDWR);
    check(control(IDROID_VC_SEP_INFO) == io_error);
    check(control(IDROID_VC_SEP_BOOT) == io_error); // dead channel never restarts/fakes success
}
} // namespace core_test
#ifndef IDROID_CORE_TEST_NO_MAIN
int main(int argc, char** argv) {
    using namespace core_test;
    assert(argc == 2);
    check(idroid::virtual_core_devices::init(false, nullptr));
    check(!idroid::virtual_core_devices::present());
    check(idroid::virtual_core_devices::open(IDROID_VC_SEP_SERVICE, 0) != 0);
    transport();
    for (bool compatibility : {false, true}) {
        for (bool allow : {false, true}) {
            pid_t child = fork(); check(child >= 0);
            if (!child) {
                profile(argv[1], allow, compatibility);
                std::printf("core profile compatibility=%u allow=%u: %u checks PASS\n", compatibility, allow, checks);
                fflush(stdout); _exit(0);
            }
            int status; check(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
        }
    }
    std::printf("core transport/default: %u checks PASS\n", checks);
}
#endif
