// SPDX-License-Identifier: GPL-3.0-or-later
#include "virtual_core_devices.hpp"
#include "sep_rpc.hpp"
#include "fileport.h"
#include "shm.h"
#include "virtual_baseband.hpp"
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <new>
#include <signal.h>
#include <sys/resource.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cstdio>

namespace idroid::virtual_core_devices {
namespace {
constexpr int32_t bad = static_cast<int32_t>(0xe00002c2);
constexpr int32_t unsupported = static_cast<int32_t>(0xe00002c7);
constexpr int32_t no_device = static_cast<int32_t>(0xe00002c0);
constexpr int32_t not_ready = static_cast<int32_t>(0xe00002d8);
constexpr int32_t resources = static_cast<int32_t>(0xe00002be);
constexpr int32_t privilege = static_cast<int32_t>(0xe00002c1);
constexpr int32_t io_error = static_cast<int32_t>(0xe00002bc);
constexpr int32_t underrun = static_cast<int32_t>(0xe00002e7);
struct Shared {
    shm::Lock lock;
    virtual_baseband::Modem modem;
    pid_t creator = 0, worker = 0;
    uint64_t next = 0;
    bool dead = false, in_flight = false, compatibility = false;
};
Shared* shared = nullptr;
int endpoint = -1; // same native descriptor inherited by fork; never guest-owned
bool zeros(const void* p, size_t n) {
    const auto* b = static_cast<const uint8_t*>(p);
    for (size_t i = 0; i < n; ++i) if (b[i]) return false;
    return true;
}
bool hex(std::span<const uint8_t> h) {
    if (h.size() != 64) return false;
    for (uint8_t c : h) if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    return true;
}
template<class T> bool decode(std::span<const uint8_t> b, T& v) {
    if (b.size() != sizeof(T)) return false;
    memcpy(&v, b.data(), sizeof(T));
    return v.header.version == IDROID_VC_VERSION && v.header.size == sizeof(T);
}
bool header(std::span<const uint8_t> b) {
    idroid_vc_header h{};
    if (b.size() != sizeof h) return false;
    memcpy(&h, b.data(), sizeof h);
    return h.version == IDROID_VC_VERSION && h.size == sizeof h;
}
template<class T> int32_t encode(T& v, std::span<uint8_t> b) {
    v.header = {IDROID_VC_VERSION, sizeof(T)};
    memcpy(b.data(), &v, sizeof(T));
    return 0;
}
int32_t ack(std::span<uint8_t> b) {
    idroid_vc_header h{IDROID_VC_VERSION, sizeof h};
    memcpy(b.data(), &h, sizeof h); return 0;
}
int32_t fail_channel() {
    shared->dead = true;
    // Do not close/recycle the exact protected descriptor in one child. Shutdown
    // poisons the shared stream, and lets the worker exit without leaked secrets.
    if (endpoint >= 0) shutdown(endpoint, SHUT_RDWR);
    if (getpid() == shared->creator && shared->worker > 0)
        waitpid(shared->worker, nullptr, WNOHANG);
    return io_error;
}
int32_t error(sep_rpc::Status s) {
    switch (s) {
    case sep_rpc::OK: return 0;
    case sep_rpc::Unsupported: case sep_rpc::KeyType: return unsupported;
    case sep_rpc::PoweredOff: case sep_rpc::Locked: return not_ready;
    case sep_rpc::WrongOwner: case sep_rpc::TestUnlockDisabled: return privilege;
    case sep_rpc::Capacity: return resources;
    case sep_rpc::Entropy: case sep_rpc::Internal: return io_error;
    case sep_rpc::BadFrame: return fail_channel();
    default: return bad; // malformed, invalid/stale handle, class, tampered envelope
    }
}
int32_t rpc(sep_rpc::Op op, uint32_t cls, uint32_t domain,
            std::span<const uint8_t> h, std::span<const uint8_t> d, sep_rpc::Reply& out) {
    if (shared->dead) return io_error;
    // shm::Lock recovers a dead owner. A death mid-frame cannot be recovered by
    // guessing stream boundaries: permanently fail this ephemeral profile.
    if (shared->in_flight || shared->next >= 65536) return fail_channel();
    shared->in_flight = true;
    if (!sep_rpc::exchange(endpoint, op, ++shared->next, static_cast<uint64_t>(getpid()),
                           cls, domain, h, d, out)) return fail_channel();
    shared->in_flight = false;
    return error(out.status);
}
int32_t sep_info(std::span<uint8_t> output) {
    sep_rpc::Reply r;
    if (int32_t e = rpc(sep_rpc::Info, 0, 0, {}, {}, r)) return e;
    if (r.handle_length || r.data_length != 64 ||
        memcmp(r.data.data(), "SOFTWARE_SIMULATED", 18) ||
        !zeros(r.data.data() + 18, 14) || r.data[32] || r.data[33] || r.data[34] ||
        r.data[35] > 1 || r.data[36] > 1 || r.data[37] > 1 || r.data[38] > 1 || r.data[39] ||
        sep_rpc::get(r.data, 56, 4) != IDROID_VC_MAX_DATA) return fail_channel();
    idroid_vc_sep_info v{};
    v.source = IDROID_VC_SOURCE_SIMULATED;
    v.powered = r.data[35]; v.locked = r.data[36]; v.first_unlock = r.data[37];
    v.test_unlock_authorized = r.data[38]; v.max_data = IDROID_VC_MAX_DATA;
    v.generation = sep_rpc::get(r.data, 40, 8);
    v.key_count = static_cast<uint32_t>(sep_rpc::get(r.data, 48, 4));
    v.max_keys = static_cast<uint32_t>(sep_rpc::get(r.data, 52, 4));
    if (v.max_keys != 64 || v.key_count > v.max_keys || sep_rpc::get(r.data, 60, 4) != 65536)
        return fail_channel();
    memcpy(v.source_label, "SOFTWARE_SIMULATED", 18);
    return encode(v, output);
}
int32_t sep_method(uint32_t selector, std::span<const uint8_t> input, std::span<uint8_t> output) {
    if (selector <= IDROID_VC_SEP_RESET) {
        if (!header(input) || output.size() != sizeof(idroid_vc_sep_info)) return bad;
        if (selector != IDROID_VC_SEP_INFO && getpid() != shared->creator) return privilege;
        if (selector) {
            sep_rpc::Reply r;
            if (int32_t e = rpc(static_cast<sep_rpc::Op>(selector + 1), 0, 0, {}, {}, r)) return e;
            if (r.handle_length || r.data_length) return fail_channel();
        }
        return sep_info(output);
    }
    sep_rpc::Op op;
    switch (selector) {
    case IDROID_VC_SEP_WRAP: op = sep_rpc::Wrap; break;
    case IDROID_VC_SEP_UNWRAP: op = sep_rpc::Unwrap; break;
    case IDROID_VC_SEP_P256_GENERATE: op = sep_rpc::GenerateP256; break;
    case IDROID_VC_SEP_P256_PUBLIC: op = sep_rpc::PublicP256; break;
    case IDROID_VC_SEP_P256_SIGN: op = sep_rpc::SignP256; break;
    case IDROID_VC_SEP_P256_VERIFY: op = sep_rpc::VerifyP256; break;
    case IDROID_VC_SEP_DESTROY: op = sep_rpc::Delete; break;
    default: return unsupported;
    }
    idroid_vc_sep_request v{};
    if (!decode(input, v) || output.size() != sizeof(idroid_vc_sep_reply) ||
        v.access_class < 1 || v.access_class > 3 || v.data_length > sizeof v.data ||
        v.signature_length > sizeof v.signature ||
        !zeros(v.data + v.data_length, sizeof v.data - v.data_length) ||
        !zeros(v.signature + v.signature_length, sizeof v.signature - v.signature_length)) return bad;
    const bool wrap = op == sep_rpc::Wrap || op == sep_rpc::Unwrap;
    const bool generate = op == sep_rpc::GenerateP256;
    if (wrap) {
        const uint32_t min = op == sep_rpc::Wrap ? 16 : 24;
        const uint32_t max = op == sep_rpc::Wrap ? IDROID_VC_MAX_DATA : IDROID_VC_MAX_WRAPPED;
        if (!v.domain || v.data_length < min || v.data_length > max || v.data_length % 8 ||
            v.signature_length || !zeros(v.handle, sizeof v.handle)) return bad;
    } else {
        if (v.domain || (generate ? !zeros(v.handle, sizeof v.handle) : !hex(v.handle))) return bad;
        if (op == sep_rpc::SignP256) {
            if (v.data_length > IDROID_VC_MAX_DATA || v.signature_length) return bad;
        } else if (op == sep_rpc::VerifyP256) {
            if (v.data_length > 180 || !v.signature_length || v.signature_length > 72) return bad;
        } else if (v.data_length || v.signature_length) return bad;
    }
    std::array<uint8_t, 256> verify{};
    std::span<const uint8_t> data(v.data, v.data_length);
    if (op == sep_rpc::VerifyP256) {
        sep_rpc::put(verify, 0, v.data_length, 2); sep_rpc::put(verify, 2, v.signature_length, 2);
        memcpy(verify.data() + 4, v.data, v.data_length);
        memcpy(verify.data() + 4 + v.data_length, v.signature, v.signature_length);
        data = {verify.data(), 4 + v.data_length + v.signature_length};
    }
    sep_rpc::Reply r;
    const std::span<const uint8_t> h = wrap || generate ? std::span<const uint8_t>{} : v.handle;
    if (int32_t e = rpc(op, v.access_class, v.domain, h, data, r)) return e;
    idroid_vc_sep_reply out{}; out.source = IDROID_VC_SOURCE_SIMULATED;
    if (generate) {
        if (!hex({r.handle.data(), r.handle_length}) || r.data_length) return fail_channel();
        memcpy(out.handle, r.handle.data(), r.handle_length);
        if (int32_t e = rpc(sep_rpc::PublicP256, v.access_class, 0, r.handle, {}, r)) return e;
    }
    if (r.handle_length) return fail_channel();
    const size_t expected = op == sep_rpc::Wrap ? v.data_length + 8 :
                            op == sep_rpc::Unwrap ? v.data_length - 8 :
                            op == sep_rpc::GenerateP256 || op == sep_rpc::PublicP256 ? 65 :
                            op == sep_rpc::VerifyP256 ? 1 : 0;
    if (op == sep_rpc::SignP256 ? (r.data_length < 8 || r.data_length > 72) :
                                (r.data_length != expected)) return fail_channel();
    if ((op == sep_rpc::VerifyP256 && r.data[0] > 1) ||
        ((generate || op == sep_rpc::PublicP256) && r.data[0] != 4)) return fail_channel();
    out.length = r.data_length;
    memcpy(out.data, r.data.data(), out.length);
    return encode(out, output);
}
int32_t bb_error(virtual_baseband::Status s) {
    using R = virtual_baseband::Result;
    switch (s.result) {
    case R::Accepted: return 0;
    case R::Disabled: case R::InvalidState: return not_ready;
    case R::Unsupported: return unsupported;
    case R::QueueFull: case R::SessionExhausted: return resources;
    default: return bad;
    }
}
int32_t bb_info(std::span<uint8_t> output) {
    auto s = shared->modem.snapshot();
    idroid_vc_bb_info v{}; v.source = IDROID_VC_SOURCE_SIMULATED;
    v.enabled = s.enabled; v.cfun = s.cfun; v.test_sim = s.sim == virtual_baseband::Sim::VirtualTestSIM;
    v.registered = s.registered; v.attached = s.attached; v.session = s.meta.session;
    v.output_queued = static_cast<uint32_t>(shared->modem.queuedOutputs());
    v.packet_queued = static_cast<uint32_t>(shared->modem.queuedPackets());
    v.context1_active = s.contexts[0].active; v.context2_active = s.contexts[1].active;
    memcpy(v.source_label, "SIMULATED", 10); return encode(v, output);
}
int32_t bb_method(uint32_t selector, std::span<const uint8_t> input, std::span<uint8_t> output) {
    auto& modem = shared->modem;
    switch (selector) {
    case IDROID_VC_BB_INFO: case IDROID_VC_BB_STOP: case IDROID_VC_BB_RESET:
        if (!header(input) || output.size() != sizeof(idroid_vc_bb_info)) return bad;
        if (selector != IDROID_VC_BB_INFO && getpid() != shared->creator) return privilege;
        if (selector == IDROID_VC_BB_STOP) modem.disable();
        if (selector == IDROID_VC_BB_RESET) if (int32_t e = bb_error(modem.reset())) return e;
        return bb_info(output);
    case IDROID_VC_BB_ENABLE: {
        idroid_vc_bb_enable v{};
        if (!decode(input, v) || output.size() != sizeof(idroid_vc_bb_info) ||
            v.source != IDROID_VC_SOURCE_SIMULATED || v.test_sim > 1 || v.icmp_echo > 1 ||
            v.mtu < 128 || v.mtu > IDROID_VC_MAX_PACKET) return bad;
        if (getpid() != shared->creator) return privilege;
        virtual_baseband::Config c{};
        c.sim = v.test_sim ? virtual_baseband::Sim::VirtualTestSIM : virtual_baseband::Sim::Absent;
        c.link = v.icmp_echo ? virtual_baseband::Link::IPv4IcmpEcho : virtual_baseband::Link::None;
        c.mtu = static_cast<uint16_t>(v.mtu);
        memcpy(c.local.data(), v.local, 4); memcpy(c.peer.data(), v.peer, 4);
        if (!virtual_baseband::Modem::testAddress(c.local) || !virtual_baseband::Modem::testAddress(c.peer)) return bad;
        if (int32_t e = bb_error(modem.enableSimulation(c))) return e;
        return bb_info(output);
    }
    case IDROID_VC_BB_TEST_SIM: case IDROID_VC_BB_TEST_REGISTRATION: {
        idroid_vc_bb_test v{};
        if (!decode(input, v) || v.source != IDROID_VC_SOURCE_SIMULATED || v.value > 1 ||
            output.size() != sizeof(idroid_vc_bb_info)) return bad;
        if (getpid() != shared->creator) return privilege;
        auto r = selector == IDROID_VC_BB_TEST_SIM ? modem.setVirtualSim(v.value ?
            virtual_baseband::Sim::VirtualTestSIM : virtual_baseband::Sim::Absent) : modem.setVirtualRegistration(v.value);
        if (int32_t e = bb_error(r)) return e;
        return bb_info(output);
    }
    case IDROID_VC_BB_AT_SUBMIT: {
        idroid_vc_bb_at v{};
        if (!decode(input, v) || v.source != IDROID_VC_SOURCE_SIMULATED || !v.length ||
            v.length > sizeof v.bytes || !zeros(v.bytes + v.length, sizeof v.bytes - v.length) ||
            output.size() != sizeof(idroid_vc_header)) return bad;
        if (int32_t e = bb_error(modem.submitAT({v.bytes, v.length}))) return e;
        return ack(output);
    }
    case IDROID_VC_BB_OUTPUT_POLL: {
        if (!header(input) || output.size() != sizeof(idroid_vc_bb_output)) return bad;
        if (!modem.snapshot().enabled) return not_ready;
        virtual_baseband::Output r;
        if (!modem.pollOutput(r)) return underrun;
        idroid_vc_bb_output v{}; v.source = IDROID_VC_SOURCE_SIMULATED;
        v.kind = r.kind == virtual_baseband::OutputKind::Urc;
        v.session = r.meta.session; v.length = static_cast<uint32_t>(r.view().size());
        memcpy(v.bytes, r.view().data(), v.length); return encode(v, output);
    }
    case IDROID_VC_BB_PACKET_SUBMIT: {
        idroid_vc_bb_packet v{};
        if (!decode(input, v) || v.source != IDROID_VC_SOURCE_SIMULATED || v.cid < 1 || v.cid > 2 ||
            v.reserved || !v.length || v.length > sizeof v.bytes ||
            !zeros(v.bytes + v.length, sizeof v.bytes - v.length) || output.size() != sizeof(idroid_vc_header)) return bad;
        if (int32_t e = bb_error(modem.submitIPv4(static_cast<uint8_t>(v.cid), v.session,
                                                {v.bytes, v.length}))) return e;
        return ack(output);
    }
    case IDROID_VC_BB_PACKET_POLL: {
        if (!header(input) || output.size() != sizeof(idroid_vc_bb_packet)) return bad;
        if (!modem.snapshot().enabled) return not_ready;
        virtual_baseband::Packet r;
        if (!modem.pollPacket(r)) return underrun;
        idroid_vc_bb_packet v{}; v.source = IDROID_VC_SOURCE_SIMULATED;
        v.cid = r.cid; v.session = r.meta.session; v.length = static_cast<uint32_t>(r.view().size());
        memcpy(v.bytes, r.view().data(), v.length); return encode(v, output);
    }
    default: return unsupported;
    }
}
} // namespace
bool init(bool enabled, const char* worker_path, bool software_sep_test, bool allow_test_unlock) {
    if (!enabled) return !software_sep_test && !worker_path && !allow_test_unlock;
    if (shared || !worker_path || worker_path[0] != '/') return false;
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair)) return false;
    endpoint = fcntl(pair[0], F_DUPFD_CLOEXEC, fileport::kPrivate);
    if (endpoint < 0) { close(pair[0]); close(pair[1]); return false; }
    if (!fileport::register_native_endpoint(endpoint)) {
        close(endpoint); endpoint = -1; close(pair[0]); close(pair[1]); return false;
    }
    shared = new (shm::alloc(sizeof(Shared))) Shared{};
    shared->creator = getpid(); shared->compatibility = software_sep_test;
    char owner[32]; snprintf(owner, sizeof owner, "%u", static_cast<unsigned>(shared->creator));
    rlimit limit{};
    if (getrlimit(RLIMIT_NOFILE, &limit)) limit.rlim_cur = fileport::kOpenFiles;
    const pid_t creator = shared->creator;
    pid_t child = fork();
    if (child == 0) {
        // No named socket, environment-based owner or guest fd handoff. This child
        // has not entered guest mode. It retains only stdio, not the kernel arena fd.
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (getppid() != creator) _exit(126);
        int fd = fcntl(pair[1], F_DUPFD_CLOEXEC, 3);
        if (fd < 0 || dup2(fd, STDIN_FILENO) < 0 || dup2(fd, STDOUT_FILENO) < 0) _exit(126);
        for (rlim_t i = 3; i < limit.rlim_cur; ++i) close(static_cast<int>(i));
        if (allow_test_unlock)
            execl(worker_path, worker_path, "--private-worker", "--broker-owner", owner,
                  "--allow-test-unlock", static_cast<char*>(nullptr));
        else
            execl(worker_path, worker_path, "--private-worker", "--broker-owner", owner,
                  static_cast<char*>(nullptr));
        _exit(127);
    }
    close(pair[0]); close(pair[1]);
    if (child < 0) { shared->dead = true; return false; }
    shared->worker = child;
    idroid_vc_sep_info info{};
    shm::Hold hold(shared->lock);
    bool valid = sep_info({reinterpret_cast<uint8_t*>(&info), sizeof info}) == 0;
    if (valid && software_sep_test) {
        // An ordinary AKS client knows no iDroid-owned Boot selector. Only this
        // explicitly opted-in stateless profile bootstraps once; ordinary core
        // mode stays OFF. Boot does not authorize or perform a test unlock.
        sep_rpc::Reply r;
        valid = rpc(sep_rpc::Boot, 0, 0, {}, {}, r) == 0 &&
                !r.handle_length && !r.data_length &&
                sep_info({reinterpret_cast<uint8_t*>(&info), sizeof info}) == 0 &&
                info.powered == 1 && info.locked == 1 && !info.first_unlock;
    }
    if (!valid) {
        // Never replay an accepted Boot or recover an ambiguous worker stream.
        fail_channel();
        kill(child, SIGTERM); waitpid(child, nullptr, 0); return false;
    }
    return true;
}
bool present() { return shared != nullptr; }
bool owns(std::string_view s) { return s == IDROID_VC_SEP_SERVICE || s == IDROID_VC_BASEBAND_SERVICE; }
int32_t open(std::string_view s, uint32_t type) {
    if (!owns(s)) return unsupported;
    if (!present()) return no_device;
    return type == 0 ? 0 : unsupported;
}
int32_t method(std::string_view s, uint32_t selector, std::span<const uint8_t> input, std::span<uint8_t> output) {
    if (!owns(s)) return unsupported;
    if (!present()) return no_device;
    if (input.size() > kMaxInput || output.size() > kMaxOutput) return bad;
    shm::Hold hold(shared->lock);
    return s == IDROID_VC_SEP_SERVICE ? sep_method(selector, input, output) : bb_method(selector, input, output);
}
bool compatibility_enabled() { return shared && shared->compatibility; }
int32_t compatibility_wrap(bool unwrap, uint32_t domain, std::span<const uint8_t> input, std::span<uint8_t> output) {
    if (!compatibility_enabled()) return unsupported;
    if (!domain || input.size() != (unwrap ? 40u : 32u) || output.size() != (unwrap ? 32u : 40u)) return bad;
    shm::Hold hold(shared->lock);
    sep_rpc::Reply r;
    if (int32_t e = rpc(unwrap ? sep_rpc::Unwrap : sep_rpc::Wrap, 3, domain, {}, input, r)) return e;
    if (r.handle_length || r.data_length != output.size()) return fail_channel();
    memcpy(output.data(), r.data.data(), output.size()); return 0;
}
} // namespace idroid::virtual_core_devices
