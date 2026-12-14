/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Clean-room public IOKit smoke. Only iDroid-owned selectors, synthetic data.
 * No Data-volume writes, Android radio/location calls, Apple private SPI or
 * claim that bluetoothd/CoreLocation/Maps consume these test services. */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../../kernel/virtual_devices.hpp"

_Static_assert(sizeof(struct idroid_vd_info) == 48, "wire info");
_Static_assert(sizeof(struct idroid_vd_h4) == 276, "wire H4");
_Static_assert(sizeof(struct idroid_vd_gps_trajectory) == 3096, "wire trajectory");
_Static_assert(sizeof(struct idroid_vd_gps_sample) == 88, "wire sample");
_Static_assert(sizeof(struct idroid_vd_gps_nmea) == 200, "wire NMEA");

#ifndef IDROID_VD_IOKIT_PATH
#define IDROID_VD_IOKIT_PATH "/System/Library/Frameworks/IOKit.framework/IOKit"
#endif

/* Public API declarations written from IOKitLib's documented function shapes.
 * CF dictionaries are opaque here and ownership is consumed by matching. */
static void *(*service_matching)(const char *);
static uint32_t (*get_matching_service)(uint32_t, void *);
static int32_t (*service_open)(uint32_t, uint32_t, uint32_t, uint32_t *);
static int32_t (*service_close)(uint32_t);
static int32_t (*object_release)(uint32_t);
static int32_t (*call_struct)(uint32_t, uint32_t, const void *, size_t, void *, size_t *);

static unsigned checks;
#define CHECK(condition, text) do { \
    ++checks; \
    if (!(condition)) { fprintf(stderr, "FAIL virtual_devices: %s (check %u)\n", text, checks); return 1; } \
} while (0)
#define HEADER(value) do { (value).header.version = IDROID_VD_VERSION; \
    (value).header.size = (uint32_t)sizeof(value); } while (0)
#define LOAD(function, name) do { void *symbol = dlsym(library, name); \
    CHECK(symbol != NULL, name); memcpy(&(function), &symbol, sizeof(symbol)); } while (0)

static int32_t invoke(uint32_t connect, uint32_t method, const void *in, size_t in_size,
                      void *out, size_t out_size)
{
    size_t actual = out_size;
    int32_t result = call_struct(connect, method, in, in_size, out, &actual);
    if (!result && actual != out_size) return (int32_t)0xe00002c2;
    if (!result) {
        struct idroid_vd_header h;
        if (actual < sizeof h) return (int32_t)0xe00002c2;
        memcpy(&h, out, sizeof h);
        if (h.version != IDROID_VD_VERSION || h.size != actual) return (int32_t)0xe00002c2;
    }
    return result;
}

static int32_t submit(uint32_t connect, const uint8_t *bytes, size_t length)
{
    struct idroid_vd_h4 in = {0};
    struct idroid_vd_header out = {0};
    HEADER(in);
    in.source = IDROID_VD_SOURCE_SIMULATED;
    in.length = (uint32_t)length;
    memcpy(in.bytes, bytes, length);
    return invoke(connect, IDROID_VD_BT_SUBMIT, &in, sizeof in, &out, sizeof out);
}

int main(int argc, char **argv)
{
    const int enabled = argc == 2 && !strcmp(argv[1], "--expect-enabled");
    CHECK(argc == 1 || (argc == 2 && (enabled || !strcmp(argv[1], "--expect-disabled"))),
          "usage: virtual_devices [--expect-disabled|--expect-enabled]");
    void *library = dlopen(IDROID_VD_IOKIT_PATH, RTLD_NOW | RTLD_LOCAL);
    CHECK(library != NULL, "load public IOKit framework");
    LOAD(service_matching, "IOServiceMatching");
    LOAD(get_matching_service, "IOServiceGetMatchingService");
    LOAD(service_open, "IOServiceOpen");
    LOAD(service_close, "IOServiceClose");
    LOAD(object_release, "IOObjectRelease");
    LOAD(call_struct, "IOConnectCallStructMethod");
    void *bt_match = service_matching(IDROID_VD_BLUETOOTH_SERVICE);
    void *gps_match = service_matching(IDROID_VD_GPS_SERVICE);
    CHECK(bt_match && gps_match, "create matching dictionaries");
    uint32_t bt_service = get_matching_service(0, bt_match);
    uint32_t gps_service = get_matching_service(0, gps_match);
    if (!enabled) {
        CHECK(bt_service == 0 && gps_service == 0, "default mode publishes no test services");
        dlclose(library);
        printf("PASS virtual_devices DEFAULT: %u checks, services absent\n", checks);
        return 0;
    }
    CHECK(bt_service != 0 && gps_service != 0, "explicit CLI publishes both owned services");
    const uint32_t *task_self = (const uint32_t *)dlsym(RTLD_DEFAULT, "mach_task_self_");
    CHECK(task_self && *task_self, "public Mach task self port");
    uint32_t bt = 0, gps = 0, rejected = 0;
    CHECK(service_open(bt_service, *task_self, 1, &rejected) == (int32_t)0xe00002c7,
          "unsupported client type");
    CHECK(service_open(bt_service, *task_self, 0, &bt) == 0 && bt, "open Bluetooth test client");
    CHECK(service_open(gps_service, *task_self, 0, &gps) == 0 && gps, "open GPS test client");
    CHECK(object_release(bt_service) == 0 && object_release(gps_service) == 0, "release services");
    struct idroid_vd_header h = {IDROID_VD_VERSION, sizeof h};
    struct idroid_vd_info info = {0};
    CHECK(invoke(bt, IDROID_VD_BT_INFO, &h, sizeof h, &info, sizeof info) == 0 &&
          info.source == 1 && info.kind == 1 && !info.enabled &&
          !strcmp(info.source_label, "SIMULATED"), "Bluetooth initially disabled and marked simulated");
    CHECK(invoke(bt, 999, &h, sizeof h, &info, sizeof info) == (int32_t)0xe00002c7,
          "unknown selector unsupported");
    h.version = 2;
    CHECK(invoke(bt, IDROID_VD_BT_INFO, &h, sizeof h, &info, sizeof info) == (int32_t)0xe00002c2,
          "reject wire version mismatch");
    h.version = IDROID_VD_VERSION;
    CHECK(invoke(bt, IDROID_VD_BT_INFO, &h, sizeof h, &info, sizeof info - 1) == (int32_t)0xe00002c2,
          "reject short output without mutation");
    struct idroid_vd_h4 packet = {0};
    CHECK(invoke(bt, IDROID_VD_BT_POLL, &h, sizeof h, &packet, sizeof packet) == (int32_t)0xe00002d8,
          "disabled HCI read is not ready");
    struct idroid_vd_bt_enable profile = {0};
    HEADER(profile);
    profile.profile = 1; /* Explicit four SIMULATED peers, never real RF discovery. */
    CHECK(invoke(bt, IDROID_VD_BT_ENABLE, &profile, sizeof profile, &info, sizeof info) == 0 &&
          info.enabled, "enable explicit simulated profile");
    CHECK(invoke(bt, IDROID_VD_BT_ENABLE, &profile, sizeof profile, &info, sizeof info) ==
          (int32_t)0xe00002d5, "repeat enable is busy");
    const uint8_t reset[] = {1, 3, 12, 0};
    const uint8_t reset_event[] = {4, 14, 4, 1, 3, 12, 0};
    CHECK(submit(bt, reset, sizeof reset) == 0, "submit H4 HCI Reset");
    CHECK(invoke(bt, IDROID_VD_BT_POLL, &h, sizeof h, &packet, sizeof packet) == 0 &&
          packet.source == 1 && packet.length == sizeof reset_event &&
          !memcmp(packet.bytes, reset_event, sizeof reset_event), "read actual HCI Command Complete bytes");
    CHECK(invoke(bt, IDROID_VD_BT_POLL, &h, sizeof h, &packet, sizeof packet) == (int32_t)0xe00002e7,
          "empty HCI queue is underrun");
    const uint8_t mask[] = {1, 1, 12, 8, 255, 255, 255, 255, 255, 255, 255, 255};
    CHECK(submit(bt, mask, sizeof mask) == 0, "explicitly enable LE Meta event mask");
    CHECK(invoke(bt, IDROID_VD_BT_POLL, &h, sizeof h, &packet, sizeof packet) == 0 &&
          packet.bytes[6] == 0, "mask command completion");
    const uint8_t scan[] = {1, 12, 32, 2, 1, 0};
    CHECK(submit(bt, scan, sizeof scan) == 0, "enable virtual LE scan");
    CHECK(invoke(bt, IDROID_VD_BT_POLL, &h, sizeof h, &packet, sizeof packet) == 0 &&
          packet.bytes[1] == 14 && packet.bytes[6] == 0, "scan command completion");
    struct idroid_vd_bt_step step = {0};
    CHECK(invoke(bt, IDROID_VD_BT_ADVANCE, &h, sizeof h, &step, sizeof step) == 0 &&
          step.emitted == 4 && step.queued == 4, "logical step queues four simulated advertisements");
    for (unsigned i = 0; i < 4; ++i) {
        CHECK(invoke(bt, IDROID_VD_BT_POLL, &h, sizeof h, &packet, sizeof packet) == 0 &&
              packet.source == 1 && packet.bytes[1] == 0x3e && packet.bytes[3] == 2,
              "read bounded LE advertising event");
        int marked = 0;
        for (size_t n = 0; n + 9 <= packet.length; ++n)
            if (!memcmp(packet.bytes + n, "SIMULATED", 9)) marked = 1;
        CHECK(marked, "advertisement explicitly names SIMULATED peer");
    }
    /* Queue pressure: read must not silently fabricate/overwrite an event. */
    const uint8_t version[] = {1, 1, 16, 0};
    for (unsigned i = 0; i < 32; ++i) CHECK(submit(bt, version, sizeof version) == 0, "fill HCI queue");
    CHECK(submit(bt, version, sizeof version) == (int32_t)0xe00002be, "full HCI queue backpressure");
    CHECK(submit(bt, reset, sizeof reset) == 0, "HCI Reset barrier clears old queue");
    CHECK(invoke(bt, IDROID_VD_BT_POLL, &h, sizeof h, &packet, sizeof packet) == 0 &&
          packet.length == 7 && !memcmp(packet.bytes, reset_event, 7), "reset event after queue saturation");

    CHECK(submit(bt, mask, sizeof mask) == 0, "restore explicit LE Meta mask after Reset");
    CHECK(invoke(bt, IDROID_VD_BT_POLL, &h, sizeof h, &packet, sizeof packet) == 0,
          "mask completion before virtual connection");
    const uint8_t connect[] = {1, 13, 32, 25,
        16, 0, 16, 0, 0, 1, 1, 0, 0, 0, 0, 192, 0,
        24, 0, 24, 0, 0, 0, 200, 0, 0, 0, 0, 0};
    CHECK(submit(bt, connect, sizeof connect) == 0, "connect explicit virtual peer ONE");
    CHECK(invoke(bt, IDROID_VD_BT_POLL, &h, sizeof h, &packet, sizeof packet) == 0 &&
          packet.bytes[1] == 15 && packet.bytes[3] == 0, "LE connection command status");
    CHECK(invoke(bt, IDROID_VD_BT_POLL, &h, sizeof h, &packet, sizeof packet) == 0 &&
          packet.bytes[1] == 0x3e && packet.bytes[3] == 1 && packet.bytes[4] == 0,
          "actual virtual LE connection-complete event");
    const uint8_t read_att[] = {2, 1, 0, 7, 0, 3, 0, 4, 0, 10, 1, 0};
    CHECK(submit(bt, read_att, sizeof read_att) == 0, "submit H4 ACL ATT read handle 1");
    CHECK(submit(bt, read_att, sizeof read_att) == (int32_t)0xe00002d5, "ACL no-credit backpressure");
    CHECK(invoke(bt, IDROID_VD_BT_POLL, &h, sizeof h, &packet, sizeof packet) == 0 &&
          packet.bytes[0] == 2 && packet.length == 11 && packet.bytes[9] == 11 && packet.bytes[10] == 1,
          "ACL contains ATT read response and actual virtual attribute value");
    CHECK(invoke(bt, IDROID_VD_BT_POLL, &h, sizeof h, &packet, sizeof packet) == 0 &&
          packet.bytes[1] == 19, "deliver Number Of Completed Packets to return credit");
    const uint8_t write_att[] = {2, 1, 0, 8, 0, 4, 0, 4, 0, 18, 1, 0, 90};
    CHECK(submit(bt, write_att, sizeof write_att) == 0, "submit ATT write synthetic attribute");
    CHECK(invoke(bt, IDROID_VD_BT_POLL, &h, sizeof h, &packet, sizeof packet) == 0 &&
          packet.bytes[0] == 2 && packet.bytes[9] == 19, "ATT write response");
    CHECK(invoke(bt, IDROID_VD_BT_POLL, &h, sizeof h, &packet, sizeof packet) == 0 &&
          packet.bytes[1] == 19, "write completion returns ACL credit");
    CHECK(submit(bt, read_att, sizeof read_att) == 0, "read modified virtual attribute");
    CHECK(invoke(bt, IDROID_VD_BT_POLL, &h, sizeof h, &packet, sizeof packet) == 0 &&
          packet.bytes[9] == 11 && packet.bytes[10] == 90, "ATT write persists in owned model");
    CHECK(invoke(bt, IDROID_VD_BT_POLL, &h, sizeof h, &packet, sizeof packet) == 0,
          "drain final ACL credit");

    CHECK(invoke(gps, IDROID_VD_GPS_INFO, &h, sizeof h, &info, sizeof info) == 0 &&
          info.kind == 2 && info.source == 1 && !info.enabled && info.session != 0,
          "GPS initially stopped with no default coordinates");
    struct idroid_vd_gps_fixed fixed = {0};
    HEADER(fixed);
    fixed.user_enabled = 1;
    fixed.utc_ms = INT64_C(1735689600000); /* user-selected synthetic UTC, 2025-01-01 */
    fixed.fix.latitude_deg = 12.5;
    fixed.fix.longitude_deg = -45.25;
    fixed.fix.altitude_msl_m = 50;
    fixed.fix.course_deg = 90;
    struct idroid_vd_gps_status status = {0};
    CHECK(invoke(gps, IDROID_VD_GPS_FIXED, &fixed, sizeof fixed, &status, sizeof status) == 0 &&
          status.source == 1 && status.state == 1, "configure explicit synthetic GPS fix");
    struct idroid_vd_gps_advance advance = {0};
    HEADER(advance);
    advance.session = status.session;
    advance.delta_ms = 1000;
    CHECK(invoke(gps, IDROID_VD_GPS_ADVANCE, &advance, sizeof advance, &status, sizeof status) == 0,
          "step virtual GPS clock");
    struct idroid_vd_session session = {0};
    HEADER(session);
    session.session = status.session;
    struct idroid_vd_gps_sample sample = {0};
    CHECK(invoke(gps, IDROID_VD_GPS_SAMPLE, &session, sizeof session, &sample, sizeof sample) == 0 &&
          sample.source == 1 && sample.state == 1 && sample.has_utc && sample.elapsed_ms == 1000 &&
          sample.utc_ms == fixed.utc_ms + 1000 && sample.fix.latitude_deg == 12.5 &&
          sample.fix.longitude_deg == -45.25, "read simulated sample and advanced UTC");
    struct idroid_vd_gps_nmea nmea = {0};
    CHECK(invoke(gps, IDROID_VD_GPS_NMEA, &session, sizeof session, &nmea, sizeof nmea) == 0 &&
          nmea.source == 1 && nmea.gga_length > 0 && nmea.gga_length <= 82 &&
          nmea.rmc_length > 0 && nmea.rmc_length <= 82 && strstr(nmea.gga, ",8,") &&
          strstr(nmea.rmc, ",V,") && strstr(nmea.rmc, ",S*"), "NMEA explicitly marks simulation, not a real fix");
    struct idroid_vd_gps_available available = {0};
    HEADER(available);
    available.session = session.session;
    CHECK(invoke(gps, IDROID_VD_GPS_AVAILABLE, &available, sizeof available, &status, sizeof status) == 0 &&
          status.state == 2, "simulate GPS unavailable");
    CHECK(invoke(gps, IDROID_VD_GPS_SAMPLE, &session, sizeof session, &sample, sizeof sample) == 0 &&
          sample.state == 2 && sample.fix.latitude_deg == 0 && sample.fix.longitude_deg == 0,
          "unavailable sample has no invented coordinates");
    CHECK(invoke(gps, IDROID_VD_GPS_STOP, &session, sizeof session, &status, sizeof status) == 0 &&
          status.state == 0 && status.session != session.session, "stop clears fix and rotates session");
    CHECK(invoke(gps, IDROID_VD_GPS_SAMPLE, &session, sizeof session, &sample, sizeof sample) ==
          (int32_t)0xe00002c2, "stale session cannot read old coordinates");
    session.session = status.session;
    CHECK(invoke(gps, IDROID_VD_GPS_SAMPLE, &session, sizeof session, &sample, sizeof sample) == 0 &&
          sample.state == 0 && !sample.has_utc && !sample.fix.latitude_deg && !sample.fix.longitude_deg,
          "stopped GPS sample clears UTC and coordinates");
    struct idroid_vd_gps_trajectory trajectory = {0};
    HEADER(trajectory);
    trajectory.user_enabled = 1;
    trajectory.count = 2;
    trajectory.utc_ms = fixed.utc_ms;
    trajectory.points[0].fix = fixed.fix;
    trajectory.points[1].offset_ms = 2000;
    trajectory.points[1].fix = fixed.fix;
    trajectory.points[1].fix.latitude_deg = 14.5;
    CHECK(invoke(gps, IDROID_VD_GPS_TRAJECTORY, &trajectory, sizeof trajectory, &status, sizeof status) == 0,
          "configure owned two-point trajectory");
    advance.session = status.session;
    CHECK(invoke(gps, IDROID_VD_GPS_ADVANCE, &advance, sizeof advance, &status, sizeof status) == 0,
          "step trajectory midpoint");
    session.session = status.session;
    CHECK(invoke(gps, IDROID_VD_GPS_SAMPLE, &session, sizeof session, &sample, sizeof sample) == 0 &&
          sample.fix.latitude_deg == 13.5, "trajectory interpolation is functional");
    CHECK(invoke(gps, IDROID_VD_GPS_RESET, &h, sizeof h, &status, sizeof status) == 0 &&
          status.state == 0, "reset test GPS");
    CHECK(invoke(bt, IDROID_VD_BT_DISABLE, &h, sizeof h, &info, sizeof info) == 0 && !info.enabled,
          "disable and clear virtual Bluetooth");
    CHECK(service_close(bt) == 0 && service_close(gps) == 0, "close both test clients");
    dlclose(library);
    printf("PASS virtual_devices SIMULATED: %u checks; public IOKit-owned transport, not daemon integration\n", checks);
    return 0;
}
