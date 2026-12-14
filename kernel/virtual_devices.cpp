// SPDX-License-Identifier: GPL-3.0-or-later
#include "virtual_devices.hpp"

#include <cstring>
#include <new>

#include "shm.h"
#include "virtual_bluetooth.hpp"
#include "../guest/location/virtual_gps.h"

namespace idroid::virtual_devices {
namespace {
constexpr int32_t bad_argument = static_cast<int32_t>(0xe00002c2);
constexpr int32_t unsupported = static_cast<int32_t>(0xe00002c7);
constexpr int32_t no_device = static_cast<int32_t>(0xe00002c0);
constexpr int32_t not_ready = static_cast<int32_t>(0xe00002d8);
constexpr int32_t no_resources = static_cast<int32_t>(0xe00002be);
constexpr int32_t busy = static_cast<int32_t>(0xe00002d5);
constexpr int32_t underrun = static_cast<int32_t>(0xe00002e7);
constexpr int32_t overrun = static_cast<int32_t>(0xe00002e8);

struct Shared {
    shm::Lock lock;  // process-shared, Android-compatible owner-death recovery
    virtual_bluetooth::Controller bluetooth;
    struct virtual_gps gps;
};
Shared* g_shared = nullptr;

template <typename T> bool decode(std::span<const uint8_t> input, T& value) {
    if (input.size() != sizeof(T)) return false;
    // Copy only our trivially scalar wire type, never a backend/native model object.
    memcpy(&value, input.data(), sizeof(T));
    return value.header.version == IDROID_VD_VERSION && value.header.size == sizeof(T);
}
bool header_only(std::span<const uint8_t> input) {
    idroid_vd_header h{};
    if (input.size() != sizeof h) return false;
    memcpy(&h, input.data(), sizeof h);
    return h.version == IDROID_VD_VERSION && h.size == sizeof h;
}
template <typename T> int32_t encode(T& value, std::span<uint8_t> output) {
    value.header = {IDROID_VD_VERSION, sizeof(T)};
    memcpy(output.data(), &value, sizeof(T));
    return 0;
}
bool zeros(const void* data, size_t size) {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) if (p[i]) return false;
    return true;
}
idroid_vd_info info(bool bluetooth) {
    idroid_vd_info out{};
    out.source = IDROID_VD_SOURCE_SIMULATED;
    out.kind = bluetooth ? 1 : 2;
    out.enabled = bluetooth ? g_shared->bluetooth.enabled() : g_shared->gps.state != VIRTUAL_GPS_STOPPED;
    out.max_payload = bluetooth ? IDROID_VD_MAX_H4 : IDROID_VD_MAX_POINTS;
    out.session = bluetooth ? 0 : virtual_gps_session(&g_shared->gps);
    memcpy(out.source_label, "SIMULATED", 10);
    return out;
}
idroid_vd_gps_status status() {
    idroid_vd_gps_status out{};
    out.source = IDROID_VD_SOURCE_SIMULATED;
    out.state = g_shared->gps.state;
    out.session = virtual_gps_session(&g_shared->gps);
    return out;
}
int32_t gps_error(int result) {
    switch (result) {
    case VIRTUAL_GPS_OK: return 0;
    case VIRTUAL_GPS_DISABLED: case VIRTUAL_GPS_BAD_STATE: return not_ready;
    case VIRTUAL_GPS_OVERFLOW: return overrun;
    default: return bad_argument;  // includes stale session, invalid/NaN coordinates
    }
}
struct virtual_gps_fix model_fix(const idroid_vd_fix& f) {
    return {f.latitude_deg, f.longitude_deg, f.altitude_msl_m, f.speed_mps, f.course_deg};
}
idroid_vd_fix wire_fix(const struct virtual_gps_fix& f) {
    return {f.latitude_deg, f.longitude_deg, f.altitude_msl_m, f.speed_mps, f.course_deg};
}

int32_t bt_method(uint32_t selector, std::span<const uint8_t> input, std::span<uint8_t> output) {
    auto& bt = g_shared->bluetooth;
    switch (selector) {
    case IDROID_VD_BT_INFO: case IDROID_VD_BT_DISABLE: {
        if (!header_only(input) || output.size() != sizeof(idroid_vd_info)) return bad_argument;
        if (selector == IDROID_VD_BT_DISABLE) bt.disable();
        auto out = info(true);
        return encode(out, output);
    }
    case IDROID_VD_BT_ENABLE: {
        idroid_vd_bt_enable in{};
        if (!decode(input, in) || in.reserved || in.profile > 1 || output.size() != sizeof(idroid_vd_info))
            return bad_argument;
        if (bt.enabled()) return busy;
        virtual_bluetooth::Config config{};
        if (in.profile == 1) {
            // Explicit deterministic synthetic peers. All arrays are owned by Config,
            // then copied into Controller; no temporary string_view survives this call.
            constexpr const char* names[] = {"ONE", "TWO", "THREE", "FOUR"};
            config.peripheral_count = 4;
            for (size_t i = 0; i < config.peripheral_count; ++i) {
                auto peer = virtual_bluetooth::Peripheral::named(
                    {static_cast<uint8_t>(i + 1), 0, 0, 0, 0, 0xc0}, names[i]);
                if (!peer) return bad_argument;
                auto& attr = peer->attributes[0];
                attr.handle = 1;
                attr.uuid = 0xfff1;
                attr.readable = attr.writable = true;
                attr.value[0] = static_cast<uint8_t>(i + 1);
                attr.size = 1;
                peer->attribute_count = 1;
                config.peripherals[i] = *peer;
            }
        }
        if (!bt.enableSimulation(config)) return bad_argument;
        auto out = info(true);
        return encode(out, output);
    }
    case IDROID_VD_BT_SUBMIT: {
        idroid_vd_h4 in{};
        if (!decode(input, in) || output.size() != sizeof(idroid_vd_header) ||
            in.source != IDROID_VD_SOURCE_SIMULATED || !in.length || in.length > IDROID_VD_MAX_H4 ||
            !zeros(in.bytes + in.length, sizeof in.bytes - in.length)) return bad_argument;
        using R = virtual_bluetooth::SubmitResult;
        switch (bt.submitH4({in.bytes, in.length})) {
        case R::Disabled: return not_ready;
        case R::Malformed: return bad_argument;
        case R::Unsupported: return unsupported;
        case R::QueueFull: return no_resources;
        case R::NoCredit: return busy;
        case R::Accepted: break;
        }
        idroid_vd_header h{IDROID_VD_VERSION, sizeof(idroid_vd_header)};
        memcpy(output.data(), &h, sizeof h);
        return 0;
    }
    case IDROID_VD_BT_POLL: {
        if (!header_only(input) || output.size() != sizeof(idroid_vd_h4)) return bad_argument;
        if (!bt.enabled()) return not_ready;
        virtual_bluetooth::Packet packet;
        if (!bt.pollH4(packet)) return underrun;
        idroid_vd_h4 out{};
        const auto bytes = packet.view();  // NEVER memcpy Packet's C++ layout to guest
        out.source = IDROID_VD_SOURCE_SIMULATED;
        out.length = static_cast<uint32_t>(bytes.size());
        memcpy(out.bytes, bytes.data(), bytes.size());
        return encode(out, output);
    }
    case IDROID_VD_BT_ADVANCE: {
        if (!header_only(input) || output.size() != sizeof(idroid_vd_bt_step)) return bad_argument;
        if (!bt.enabled()) return not_ready;
        if (bt.scanning() && bt.queued() == virtual_bluetooth::kQueueCapacity) return no_resources;
        idroid_vd_bt_step out{};
        out.source = IDROID_VD_SOURCE_SIMULATED;
        out.enabled = 1;
        out.emitted = static_cast<uint32_t>(bt.advance());
        out.queued = static_cast<uint32_t>(bt.queued());
        out.acl_credits = bt.aclCredits();
        return encode(out, output);
    }
    default: return unsupported;
    }
}

int32_t gps_method(uint32_t selector, std::span<const uint8_t> input, std::span<uint8_t> output) {
    auto* gps = &g_shared->gps;
    switch (selector) {
    case IDROID_VD_GPS_INFO: {
        if (!header_only(input) || output.size() != sizeof(idroid_vd_info)) return bad_argument;
        auto out = info(false);
        return encode(out, output);
    }
    case IDROID_VD_GPS_FIXED: {
        idroid_vd_gps_fixed in{};
        if (!decode(input, in) || in.user_enabled != 1 || in.reserved ||
            output.size() != sizeof(idroid_vd_gps_status)) return bad_argument;
        auto fix = model_fix(in.fix);
        if (auto r = gps_error(virtual_gps_start_fixed(gps, true, &fix, in.utc_ms, nullptr))) return r;
        auto out = status();
        return encode(out, output);
    }
    case IDROID_VD_GPS_TRAJECTORY: {
        idroid_vd_gps_trajectory in{};
        if (!decode(input, in) || in.user_enabled != 1 || !in.count || in.count > IDROID_VD_MAX_POINTS ||
            output.size() != sizeof(idroid_vd_gps_status) ||
            !zeros(in.points + in.count, (IDROID_VD_MAX_POINTS - in.count) * sizeof(in.points[0])))
            return bad_argument;
        struct virtual_gps_point points[IDROID_VD_MAX_POINTS]{};
        for (size_t i = 0; i < in.count; ++i) {
            points[i].offset_ms = in.points[i].offset_ms;
            points[i].fix = model_fix(in.points[i].fix);
        }
        if (auto r = gps_error(virtual_gps_start_trajectory(gps, true, points, in.count, in.utc_ms, nullptr)))
            return r;
        auto out = status();
        return encode(out, output);
    }
    case IDROID_VD_GPS_ADVANCE: {
        idroid_vd_gps_advance in{};
        if (!decode(input, in) || output.size() != sizeof(idroid_vd_gps_status)) return bad_argument;
        if (auto r = gps_error(virtual_gps_advance(gps, in.session, in.delta_ms))) return r;
        auto out = status();
        return encode(out, output);
    }
    case IDROID_VD_GPS_SAMPLE: case IDROID_VD_GPS_NMEA: {
        idroid_vd_session in{};
        const size_t expected = selector == IDROID_VD_GPS_SAMPLE ? sizeof(idroid_vd_gps_sample) :
                                                                  sizeof(idroid_vd_gps_nmea);
        if (!decode(input, in) || output.size() != expected) return bad_argument;
        if (selector == IDROID_VD_GPS_SAMPLE) {
            struct virtual_gps_sample sample{};
            if (auto r = gps_error(virtual_gps_read(gps, in.session, &sample))) return r;
            idroid_vd_gps_sample out{};
            out.source = IDROID_VD_SOURCE_SIMULATED;
            out.state = sample.state;
            out.has_utc = sample.has_utc;
            out.session = sample.session;
            out.utc_ms = sample.utc_ms;
            out.elapsed_ms = sample.elapsed_ms;
            out.fix = wire_fix(sample.fix);
            return encode(out, output);
        }
        struct virtual_gps_packet packet{};
        if (auto r = gps_error(virtual_gps_nmea(gps, in.session, &packet))) return r;
        idroid_vd_gps_nmea out{};
        out.source = IDROID_VD_SOURCE_SIMULATED;
        out.state = packet.state;
        out.session = packet.session;
        out.gga_length = static_cast<uint32_t>(packet.gga_length);
        out.rmc_length = static_cast<uint32_t>(packet.rmc_length);
        memcpy(out.gga, packet.gga, packet.gga_length);
        memcpy(out.rmc, packet.rmc, packet.rmc_length);
        return encode(out, output);
    }
    case IDROID_VD_GPS_STOP: case IDROID_VD_GPS_RESET: {
        if (output.size() != sizeof(idroid_vd_gps_status)) return bad_argument;
        int result;
        if (selector == IDROID_VD_GPS_RESET) {
            if (!header_only(input)) return bad_argument;
            result = virtual_gps_reset(gps);
        } else {
            idroid_vd_session in{};
            if (!decode(input, in)) return bad_argument;
            result = virtual_gps_stop(gps, in.session);
        }
        if (auto r = gps_error(result)) return r;
        auto out = status();
        return encode(out, output);
    }
    case IDROID_VD_GPS_AVAILABLE: {
        idroid_vd_gps_available in{};
        if (!decode(input, in) || in.reserved || in.available > 1 ||
            output.size() != sizeof(idroid_vd_gps_status)) return bad_argument;
        if (auto r = gps_error(virtual_gps_set_available(gps, in.session, in.available != 0))) return r;
        auto out = status();
        return encode(out, output);
    }
    default: return unsupported;
    }
}
}  // namespace

void init(bool explicitly_enabled) {
    if (!explicitly_enabled || g_shared) return;
    g_shared = new (shm::alloc(sizeof(Shared))) Shared{};
    virtual_gps_init(&g_shared->gps);
}
bool present() { return g_shared != nullptr; }
bool owns(std::string_view service) {
    return service == IDROID_VD_BLUETOOTH_SERVICE || service == IDROID_VD_GPS_SERVICE;
}
int32_t open(std::string_view service, uint32_t type) {
    if (!owns(service)) return unsupported;
    if (!present()) return no_device;
    return type == 0 ? 0 : unsupported;
}
int32_t method(std::string_view service, uint32_t selector,
               std::span<const uint8_t> input, std::span<uint8_t> output) {
    if (!owns(service)) return unsupported;
    if (!present()) return no_device;
    if (input.size() > kMaxInput || output.size() > kMaxOutput) return bad_argument;
    shm::Hold hold(g_shared->lock);
    return service == IDROID_VD_BLUETOOTH_SERVICE ? bt_method(selector, input, output) :
                                                  gps_method(selector, input, output);
}
}  // namespace idroid::virtual_devices
