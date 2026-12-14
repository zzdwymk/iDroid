// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// iDroid-owned public test wire ABI, NOT an Apple user-client/provider ABI.
// Little-endian arm64, IEEE-754 doubles, natural 8-byte alignment. No pointers,
// size_t, enums, bools or C++ model objects cross this interface. All reserved
// fields must be zero. Every input/output has exactly the declared size.
#include <stdint.h>

#define IDROID_VD_VERSION 1u
#define IDROID_VD_SOURCE_SIMULATED 1u
#define IDROID_VD_BLUETOOTH_SERVICE "iDroidVirtualBluetooth"
#define IDROID_VD_GPS_SERVICE "iDroidVirtualGPS"
#define IDROID_VD_MAX_H4 260u
#define IDROID_VD_MAX_POINTS 64u

enum idroid_vd_bluetooth_method {
    IDROID_VD_BT_INFO = 0,
    IDROID_VD_BT_ENABLE = 1,  // explicitly select profile 0 (empty) or 1 (four test peers)
    IDROID_VD_BT_DISABLE = 2,
    IDROID_VD_BT_SUBMIT = 3,
    IDROID_VD_BT_POLL = 4,
    IDROID_VD_BT_ADVANCE = 5
};
enum idroid_vd_gps_method {
    IDROID_VD_GPS_INFO = 0,
    IDROID_VD_GPS_FIXED = 1,
    IDROID_VD_GPS_TRAJECTORY = 2,
    IDROID_VD_GPS_ADVANCE = 3,
    IDROID_VD_GPS_SAMPLE = 4,
    IDROID_VD_GPS_NMEA = 5,
    IDROID_VD_GPS_STOP = 6,
    IDROID_VD_GPS_RESET = 7,
    IDROID_VD_GPS_AVAILABLE = 8
};

struct idroid_vd_header { uint32_t version, size; };
struct idroid_vd_info {
    struct idroid_vd_header header;
    uint32_t source, kind, enabled, max_payload;
    uint64_t session;  // GPS session; zero for Bluetooth
    char source_label[16];
};
struct idroid_vd_bt_enable {
    struct idroid_vd_header header;
    uint32_t profile, reserved;
};
struct idroid_vd_h4 {
    struct idroid_vd_header header;
    uint32_t length, source;  // source must be SIMULATED, including submit
    uint8_t bytes[IDROID_VD_MAX_H4];  // unused submit bytes must be zero
};
struct idroid_vd_bt_step {
    struct idroid_vd_header header;
    uint32_t source, enabled, queued, acl_credits, emitted, reserved;
};
struct idroid_vd_session {
    struct idroid_vd_header header;
    uint64_t session;
};
struct idroid_vd_fix {
    double latitude_deg, longitude_deg, altitude_msl_m, speed_mps, course_deg;
};
struct idroid_vd_gps_fixed {
    struct idroid_vd_header header;
    uint32_t user_enabled, reserved;  // must explicitly be 1
    int64_t utc_ms;
    struct idroid_vd_fix fix;
};
struct idroid_vd_point {
    uint64_t offset_ms;
    struct idroid_vd_fix fix;
};
struct idroid_vd_gps_trajectory {
    struct idroid_vd_header header;
    uint32_t user_enabled, count;
    int64_t utc_ms;
    struct idroid_vd_point points[IDROID_VD_MAX_POINTS];  // unused points zero
};
struct idroid_vd_gps_advance {
    struct idroid_vd_header header;
    uint64_t session, delta_ms;
};
struct idroid_vd_gps_available {
    struct idroid_vd_header header;
    uint64_t session;
    uint32_t available, reserved;
};
struct idroid_vd_gps_status {
    struct idroid_vd_header header;
    uint32_t source, state;  // STOPPED=0, VALID=1, UNAVAILABLE=2
    uint64_t session;
};
struct idroid_vd_gps_sample {
    struct idroid_vd_header header;
    uint32_t source, state, has_utc, reserved;
    uint64_t session;
    int64_t utc_ms;
    uint64_t elapsed_ms;
    struct idroid_vd_fix fix;  // zero unless VALID
};
struct idroid_vd_gps_nmea {
    struct idroid_vd_header header;
    uint32_t source, state;
    uint64_t session;
    uint32_t gga_length, rmc_length;
    char gga[84], rmc[84];  // lengths exclude NUL, include CRLF; trailing zeros
};

#ifdef __cplusplus
#include <cstddef>
#include <span>
#include <string_view>
namespace idroid::virtual_devices {
// Call exactly once after shm::init and before any fork. Default publishes nothing.
void init(bool explicitly_enabled);
bool present();
bool owns(std::string_view service);
int32_t open(std::string_view service, uint32_t type);
// Synchronous IOConnectCallStructMethod only; exact sizes, no scalar arguments.
int32_t method(std::string_view service, uint32_t selector,
               std::span<const uint8_t> input, std::span<uint8_t> output);
inline constexpr size_t kMaxInput = sizeof(idroid_vd_gps_trajectory);
inline constexpr size_t kMaxOutput = sizeof(idroid_vd_h4);
static_assert(sizeof(idroid_vd_header) == 8);
static_assert(sizeof(idroid_vd_info) == 48);
static_assert(sizeof(idroid_vd_h4) == 276);
static_assert(sizeof(idroid_vd_bt_step) == 32);
static_assert(sizeof(idroid_vd_gps_fixed) == 64);
static_assert(sizeof(idroid_vd_gps_trajectory) == 3096);
static_assert(sizeof(idroid_vd_gps_sample) == 88);
static_assert(sizeof(idroid_vd_gps_nmea) == 200);
}  // namespace idroid::virtual_devices
#endif
