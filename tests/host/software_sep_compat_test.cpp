// SPDX-License-Identifier: GPL-3.0-or-later
// Production LE decoder + production core dispatcher/ISSP + real Go worker.
// Reuse only the portable shm/fileport host wrappers, not an iOS/MIG runtime.
#define IDROID_CORE_TEST_NO_MAIN
#include "virtual_core_devices_test.cpp"
#include "../../kernel/software_sep_test.hpp"
#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>

namespace compat_test {
using namespace idroid;
using software_sep_test::Decoded;
using software_sep_test::Result;
using core_test::check;
constexpr int32_t no_space = static_cast<int32_t>(0xe00002db);
constexpr int32_t unsupported = static_cast<int32_t>(0xe00002c7);
void put(std::vector<uint8_t>& b, size_t p, uint64_t v, size_t n) {
    assert(p + n <= b.size());
    for (size_t i = 0; i < n; ++i) b[p + i] = static_cast<uint8_t>(v >> (8 * i));
}
std::vector<uint8_t> frame(uint32_t selector, std::span<const uint8_t> input,
                           uint32_t output, uint32_t scalars, uint64_t domain = 7) {
    const size_t padded = (input.size() + 3) & ~size_t{3};
    std::vector<uint8_t> b(68 + padded);
    put(b, 0, selector, 4); put(b, 4, 2, 4); put(b, 16, domain, 8);
    put(b, 24, input.size(), 4);
    std::copy(input.begin(), input.end(), b.begin() + 28);
    put(b, 44 + padded, output, 4); put(b, 48 + padded, scalars, 4);
    return b;
}
Result decode(std::span<const uint8_t> b, Decoded& d, bool enabled = true, uint32_t id = 2865) {
    return software_sep_test::decode(enabled, id, b, d);
}
void parser() {
    Decoded d;
    const std::array<uint8_t, 32> plain{};
    const std::array<uint8_t, 40> wrapped{};
    const auto w = frame(10, plain, 128, 4), u = frame(11, wrapped, 64, 4);
    check(decode(w, d) == Result::Ready && !d.unwrap && d.domain == 7 &&
          d.input.size() == 32 && d.output_size == 40 && d.scalar_count == 1);
    check(decode(u, d) == Result::Ready && d.unwrap && d.input.size() == 40 &&
          d.output_size == 32 && d.scalar_count == 0);
    // Every prefix, including truncated selector/count/domain/length/tail fields.
    for (const auto* b : {&w, &u}) {
        for (size_t n = 0; n < b->size(); ++n) {
            check(decode({b->data(), n}, d) == Result::BadArgument);
            check(d.input.empty() && !d.output_size && !d.scalar_count);
            check(decode({b->data(), n}, d, false) == Result::NotHandled);
        }
    }
    for (uint32_t output : {0u, 4u, 31u, 32u, 39u, 40u, 64u, 128u, UINT32_MAX}) {
        for (uint32_t scalars : {0u, 1u, 4u, UINT32_MAX}) {
            auto b = frame(10, plain, output, scalars);
            check(decode(b, d) == (output >= 40 && scalars >= 1 ? Result::Ready : Result::NoSpace));
            if (output >= 40 && scalars >= 1) check(d.output_size == 40 && d.scalar_count == 1);
            b = frame(11, wrapped, output, scalars);
            check(decode(b, d) == (output >= 32 ? Result::Ready : Result::NoSpace));
            if (output >= 32) check(d.output_size == 32 && d.scalar_count == 0);
        }
    }
    for (uint32_t count : {0u, 1u, 3u, 4u, UINT32_MAX}) {
        auto b = w; put(b, 4, count, 4); check(decode(b, d) == Result::BadArgument);
    }
    for (uint64_t domain : {uint64_t{0}, uint64_t{1}, uint64_t{7}, uint64_t{UINT32_MAX}, uint64_t{UINT32_MAX} + 1}) {
        auto b = w; put(b, 16, domain, 8);
        check(decode(b, d) == (domain && domain <= UINT32_MAX ? Result::Ready : Result::BadArgument));
    }
    auto b = w; put(b, 8, UINT64_MAX, 8); // bag is not owner/authentication
    check(decode(b, d) == Result::Ready && d.domain == 7);
    for (size_t offset : {60u, 68u, 84u, 92u}) {
        b = w; put(b, offset, 1, 8); check(decode(b, d) == Result::BadArgument);
        put(b, offset, UINT64_MAX, 8); check(decode(b, d) == Result::BadArgument);
    }
    for (uint32_t length : {0u, 1u, 8u, 16u, 31u, 32u, 33u, 39u, 40u, 41u, 64u, 72u, 73u}) {
        std::vector<uint8_t> input(length);
        for (uint32_t selector : {10u, 11u}) {
            b = frame(selector, input, 128, 4);
            check(decode(b, d) == (length == (selector == 10 ? 32u : 40u) ? Result::Ready : Result::BadArgument));
        }
    }
    for (uint32_t length : {1u, 31u, 33u, 40u, 72u, 73u, UINT32_MAX}) {
        b = w; put(b, 24, length, 4); check(decode(b, d) == Result::BadArgument);
    }
    b = w; b.push_back(0); check(decode(b, d) == Result::BadArgument);
    b.insert(b.end(), 3, 0); check(decode(b, d) == Result::BadArgument);
    for (uint32_t selector : {0u, 7u, 12u, 17u, UINT32_MAX}) {
        b = w; put(b, 0, selector, 4); check(decode(b, d) == Result::NotHandled);
    }
    check(decode(w, d, false) == Result::NotHandled);
    check(decode(w, d, true, 2866) == Result::Unsupported);
    check(decode({}, d, true, 2866) == Result::Unsupported);
    b = w; put(b, 0, 17, 4); // no async selector/layout parsing, even unknown
    check(decode(b, d, true, 2866) == Result::Unsupported);
    check(decode(b, d, false, 2866) == Result::NotHandled);
    check(decode(w, d, true, 0) == Result::NotHandled);
    // Legacy IDKW is an explicit complete-envelope exception, not new wrap fallback.
    std::vector<uint8_t> legacy(40);
    put(legacy, 0, software_sep_test::kWrappedKeyMagic, 4); put(legacy, 4, 7, 4);
    b = frame(11, legacy, 64, 4); check(decode(b, d) == Result::NotHandled);
    for (size_t n = 0; n < b.size(); ++n) check(decode({b.data(), n}, d) == Result::BadArgument);
    auto wrong_class = b; put(wrong_class, 16, 6, 8);
    check(decode(wrong_class, d) == Result::Ready); // worker rejects; never legacy plaintext
    put(b, 60 + 8, 1, 8); check(decode(b, d) == Result::BadArgument); // OOL forbidden
    legacy.resize(72); b = frame(11, legacy, 128, 4);
    check(decode(b, d) == Result::NotHandled);
    legacy.resize(73); b = frame(11, legacy, 128, 4);
    check(decode(b, d) == Result::BadArgument);
    legacy.resize(32); b = frame(10, legacy, 128, 4);
    check(decode(b, d) == Result::Ready); // wrapping IDKW-looking *input* is still crypto
    // Deterministic malformed-wire coverage under ASan/UBSan, no RPC side effects.
    uint32_t rng = 0x5e9a1234;
    for (unsigned i = 0; i < 10000; ++i) {
        rng = rng * 1664525u + 1013904223u;
        b.assign(rng % 201, 0);
        for (auto& byte : b) { rng = rng * 1664525u + 1013904223u; byte = rng >> 24; }
        if (b.size() >= 4) put(b, 0, i % 2 ? 10 : 11, 4);
        check(decode(b, d) == Result::BadArgument);
    }
    printf("production LE decoder: %u checks PASS\n", core_test::checks);
}
struct Reply {
    std::array<uint8_t, 40> bytes{};
    uint32_t length = 0, scalar_count = 0;
};
int32_t call_frame(const std::vector<uint8_t>& b, Reply& reply) {
    reply = {};
    Decoded d;
    switch (decode(b, d)) {
    case Result::NotHandled: return unsupported; // no legacy Reader emulation here
    case Result::BadArgument: return core_test::bad;
    case Result::NoSpace: return no_space;
    case Result::Unsupported: return unsupported;
    case Result::Ready: break;
    }
    const int32_t e = virtual_core_devices::compatibility_wrap(d.unwrap, d.domain, d.input,
                                                             {reply.bytes.data(), d.output_size});
    if (!e) { reply.length = d.output_size; reply.scalar_count = d.scalar_count; }
    return e;
}
void real_worker(const char* worker) {
    check(virtual_core_devices::init(true, worker, true, false));
    std::array<uint8_t, 32> plain{};
    for (unsigned i = 0; i < plain.size(); ++i) plain[i] = static_cast<uint8_t>(i);
    Reply wrapped, unwrapped;
    // The very first call is standard wrap, with no iDroid-owned Boot beforehand.
    check(call_frame(frame(10, plain, 128, 4), wrapped) == 0);
    check(wrapped.length == 40 && wrapped.scalar_count == 1);
    check(memcmp(plain.data(), wrapped.bytes.data(), plain.size()) != 0);
    check(software_sep_test::little(wrapped.bytes, 0, 4) != software_sep_test::kWrappedKeyMagic);
    check(call_frame(frame(11, wrapped.bytes, 64, 4), unwrapped) == 0);
    check(unwrapped.length == 32 && unwrapped.scalar_count == 0 &&
          memcmp(unwrapped.bytes.data(), plain.data(), plain.size()) == 0);
    check(call_frame(frame(11, wrapped.bytes, 32, 0), unwrapped) == 0);
    check(core_test::control(IDROID_VC_SEP_INFO) == 0);
    check(core_test::info.powered && core_test::info.locked && !core_test::info.first_unlock &&
          !core_test::info.test_unlock_authorized && !core_test::info.hardware_protected &&
          !core_test::info.apple_credentials);
    check(call_frame(frame(10, plain, 39, 4), unwrapped) == no_space && !unwrapped.length);
    check(call_frame(frame(10, plain, 128, 0), unwrapped) == no_space && !unwrapped.length);
    check(call_frame(frame(11, wrapped.bytes, 31, 4), unwrapped) == no_space && !unwrapped.length);
    check(call_frame(frame(11, wrapped.bytes, 64, 0, 6), unwrapped) == core_test::bad);
    wrapped.bytes[4] ^= 1;
    check(call_frame(frame(11, wrapped.bytes, 64, 0), unwrapped) == core_test::bad);
    wrapped.bytes[4] ^= 1;
    check(core_test::control(IDROID_VC_SEP_TEST_UNLOCK) == core_test::privilege);
    check(core_test::control(IDROID_VC_SEP_OFF) == 0);
    check(call_frame(frame(10, plain, 128, 4), unwrapped) == core_test::not_ready);
    printf("first standard compat wrap real worker: %u checks PASS (no owned Boot)\n", core_test::checks);
}
void ordinary_core(const char* worker) {
    check(virtual_core_devices::init(true, worker, false, false));
    check(!virtual_core_devices::compatibility_enabled());
    check(core_test::control(IDROID_VC_SEP_INFO) == 0);
    check(!core_test::info.powered && core_test::info.locked && !core_test::info.first_unlock);
    uint8_t plain[32]{}, wrapped[40]{};
    check(virtual_core_devices::compatibility_wrap(false, 7, plain, wrapped) == unsupported);
    auto v = core_test::wrapped_request();
    check(core_test::call(IDROID_VC_SEP_SERVICE, IDROID_VC_SEP_WRAP, v, core_test::reply) == core_test::not_ready);
    printf("ordinary core remains OFF: %u checks PASS\n", core_test::checks);
}
// Test-only exec fixture. Records op numbers without data/keys, replies using the
// production ISSP wire, and deliberately violates bootstrap status/state/shape.
int fake_worker(const char* path) {
    using namespace sep_rpc;
    const std::string name = std::string(path).substr(std::string(path).find_last_of('/') + 1);
    const std::string trace_path = std::string(path) + ".trace";
    const int trace = open(trace_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (trace < 0) return 1;
    bool booted = false;
    for (;;) {
        std::array<uint8_t, kMaxFrame> b{};
        if (!transfer(0, {b.data(), kHeader}, false, milliseconds() + 3000)) break;
        const auto op = static_cast<Op>(get(b, 6, 2));
        const char event = op == Info ? 'I' : op == Boot ? 'B' : 'X';
        if (write(trace, &event, 1) != 1) return 2;
        if (get(b, 32, 2) || get(b, 34, 2)) return 3;
        size_t data_size = 0;
        if (op == Boot) {
            booted = true;
            if (name == "reject") sep_rpc::put(b, 36, Unsupported, 4);
            if (name == "payload") { data_size = 1; b[kHeader] = 0x7f; }
            if (name == "eof") break;
        } else if (op == Info) {
            data_size = 64;
            auto data = std::span<uint8_t>{b.data() + kHeader, data_size};
            memcpy(data.data(), "SOFTWARE_SIMULATED", 18);
            data[35] = booted && name != "off";
            data[36] = name != "unlocked" || !booted;
            data[37] = booted && name == "first-unlock";
            sep_rpc::put(data, 40, booted, 8); sep_rpc::put(data, 52, 64, 4);
            sep_rpc::put(data, 56, IDROID_VC_MAX_DATA, 4); sep_rpc::put(data, 60, 65536, 4);
            if ((name == "bad-initial" && !booted) || (name == "bad-post" && booted)) data[0] ^= 1;
        } else return 4;
        sep_rpc::put(b, 34, data_size, 2);
        if (!transfer(1, {b.data(), kHeader + data_size}, true, milliseconds() + 3000)) break;
    }
    close(trace); return 0;
}
void bootstrap_failures() {
    char scratch[] = "/tmp/idroid-aks-bootstrap-XXXXXX";
    check(mkdtemp(scratch) != nullptr);
    for (const char* scenario : {"reject", "payload", "off", "unlocked", "first-unlock", "bad-initial", "bad-post", "eof"}) {
        const std::string path = std::string(scratch) + "/" + scenario;
        check(symlink("/proc/self/exe", path.c_str()) == 0);
        pid_t child = fork(); check(child >= 0);
        if (!child) {
            check(!virtual_core_devices::init(true, path.c_str(), true, false));
            // Retain compatibility interception after failure: never plaintext fallback.
            check(virtual_core_devices::compatibility_enabled());
            uint8_t plain[32]{}, wrapped[40]{};
            check(virtual_core_devices::compatibility_wrap(false, 7, plain, wrapped) == core_test::io_error);
            check(core_test::control(IDROID_VC_SEP_BOOT) == core_test::io_error);
            check(!virtual_core_devices::init(true, path.c_str(), true, false));
            _exit(0);
        }
        int status; check(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
        const std::string trace_path = path + ".trace";
        int fd = open(trace_path.c_str(), O_RDONLY); check(fd >= 0);
        char trace[16]{}; const ssize_t n = read(fd, trace, sizeof trace); close(fd);
        const std::string expected = std::string(scenario) == "bad-initial" ? "I" :
            (std::string(scenario) == "reject" || std::string(scenario) == "payload" || std::string(scenario) == "eof") ? "IB" : "IBI";
        check(n == static_cast<ssize_t>(expected.size()) && std::string(trace, n) == expected);
        printf("bootstrap fail-closed %s trace=%s PASS (Boot never replayed)\n", scenario, expected.c_str());
        // These absolute paths are owned mkdtemp children, not a user/guest volume.
        check(unlink(trace_path.c_str()) == 0); check(unlink(path.c_str()) == 0);
    }
    check(rmdir(scratch) == 0);
}
} // namespace compat_test
int main(int argc, char** argv) {
    if (argc > 1 && strcmp(argv[1], "--private-worker") == 0) return compat_test::fake_worker(argv[0]);
    using namespace compat_test;
    assert(argc == 2 && argv[1][0] == '/');
    check(virtual_core_devices::init(false, nullptr));
    parser();
    fflush(stdout);
    for (bool compatibility : {false, true}) {
        pid_t child = fork(); check(child >= 0);
        if (!child) {
            if (compatibility) real_worker(argv[1]); else ordinary_core(argv[1]);
            fflush(stdout); _exit(0);
        }
        int status; check(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
    }
    bootstrap_failures();
    printf("compat parser/default/bootstrap: %u checks PASS\n", core_test::checks);
}
