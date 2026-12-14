/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../../guest/location/virtual_gps.h"

#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned assertions;
#define CHECK(condition) do { ++assertions; if (!(condition)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); exit(1); \
} } while (0)
#define CLOSE(a, b) CHECK(fabs((a) - (b)) < 1e-9)

/* All coordinates/times below are explicit, synthetic OFFLINE fixtures only. */
static const struct virtual_gps_fix fixture = {48.1173, 11.516666666666667, 545.4, 10.0, 84.4};
static const int64_t fixture_utc = INT64_C(1704198919123); /* 2024-01-02 12:35:19.123 UTC */

static bool zero_bytes(const void *memory, size_t length)
{
    const unsigned char *bytes = memory;
    for (size_t i = 0; i < length; ++i)
        if (bytes[i] != 0)
            return false;
    return true;
}

/* Independent consumer: validate actual framing, XOR, field count and blank fields. */
static size_t parse(const char *sentence, size_t length, char *copy, char **fields)
{
    CHECK(length == strlen(sentence));
    CHECK(length <= 82 && length >= 7);
    CHECK(sentence[0] == '$');
    CHECK(sentence[length - 2] == '\r' && sentence[length - 1] == '\n');
    CHECK(sentence[length - 5] == '*');
    unsigned checksum = 0;
    for (size_t i = 1; i < length - 5; ++i) {
        CHECK((unsigned char)sentence[i] >= 32 && (unsigned char)sentence[i] < 127);
        checksum ^= (unsigned char)sentence[i];
    }
    static const char hex[] = "0123456789ABCDEF";
    CHECK(sentence[length - 4] == hex[checksum >> 4]);
    CHECK(sentence[length - 3] == hex[checksum & 15]);
    memcpy(copy, sentence + 1, length - 6);
    copy[length - 6] = '\0';
    size_t count = 1;
    fields[0] = copy;
    for (char *p = copy; *p != '\0'; ++p) {
        if (*p == ',') {
            *p = '\0';
            CHECK(count < 20);
            fields[count++] = p + 1;
        }
    }
    return count;
}

static void check_packet(const struct virtual_gps_packet *packet)
{
    char body[83], *fields[20];
    CHECK(packet->source == VIRTUAL_GPS_SOURCE_SIMULATED);
    CHECK(parse(packet->gga, packet->gga_length, body, fields) == 15);
    CHECK(strcmp(fields[0], "GPGGA") == 0);
    CHECK(strcmp(fields[6], packet->state == VIRTUAL_GPS_VALID ? "8" : "0") == 0);
    CHECK(*fields[7] == '\0' && *fields[8] == '\0'); /* no fake satellites/HDOP */
    CHECK(strcmp(fields[10], "M") == 0 && strcmp(fields[12], "M") == 0);
    CHECK(*fields[11] == '\0' && *fields[13] == '\0' && *fields[14] == '\0');
    if (packet->state != VIRTUAL_GPS_VALID)
        CHECK(*fields[2] == '\0' && *fields[3] == '\0' && *fields[4] == '\0' &&
              *fields[5] == '\0' && *fields[9] == '\0');
    CHECK(parse(packet->rmc, packet->rmc_length, body, fields) == 13);
    CHECK(strcmp(fields[0], "GPRMC") == 0);
    CHECK(strcmp(fields[2], "V") == 0); /* warning V is required for simulator mode S */
    CHECK(strcmp(fields[12], packet->state == VIRTUAL_GPS_VALID ? "S" : "N") == 0);
    CHECK(*fields[10] == '\0' && *fields[11] == '\0');
    if (packet->state != VIRTUAL_GPS_VALID)
        for (unsigned i = 3; i <= 8; ++i)
            CHECK(*fields[i] == '\0');
}

static struct virtual_gps_packet packet_for(const struct virtual_gps *gps, uint64_t session)
{
    struct virtual_gps_packet packet;
    CHECK(virtual_gps_nmea(gps, session, &packet) == VIRTUAL_GPS_OK);
    CHECK(packet.session == session);
    check_packet(&packet);
    return packet;
}

static void test_fixed_and_lifecycle(void)
{
    struct virtual_gps gps;
    virtual_gps_init(&gps);
    uint64_t session = virtual_gps_session(&gps), output = UINT64_MAX;
    struct virtual_gps_sample sample;
    struct virtual_gps_packet packet = packet_for(&gps, session);
    CHECK(packet.state == VIRTUAL_GPS_STOPPED);
    CHECK(strcmp(packet.gga, "$GPGGA,,,,,,0,,,,M,,M,,*66\r\n") == 0);
    CHECK(strcmp(packet.rmc, "$GPRMC,,V,,,,,,,,,,N*53\r\n") == 0);
    CHECK(virtual_gps_advance(&gps, session, 1) == VIRTUAL_GPS_BAD_STATE);
    CHECK(virtual_gps_set_available(&gps, session, true) == VIRTUAL_GPS_BAD_STATE);
    CHECK(virtual_gps_start_fixed(&gps, false, NULL, 0, &output) == VIRTUAL_GPS_DISABLED);
    CHECK(output == 0 && gps.state == VIRTUAL_GPS_STOPPED && gps.point_count == 0);
    CHECK(virtual_gps_read(&gps, session, &sample) == VIRTUAL_GPS_STALE);
    CHECK(zero_bytes(&sample, sizeof(sample)));
    CHECK(virtual_gps_start_fixed(&gps, true, &fixture, fixture_utc, &session) == VIRTUAL_GPS_OK);
    packet = packet_for(&gps, session);
    CHECK(strcmp(packet.gga,
        "$GPGGA,123519.123,4807.0380,N,01131.0000,E,8,,,545.4,M,,M,,*6A\r\n") == 0);
    CHECK(strcmp(packet.rmc,
        "$GPRMC,123519.123,V,4807.0380,N,01131.0000,E,19.44,84.4,020124,,,S*51\r\n") == 0);
    CHECK(virtual_gps_read(&gps, session, &sample) == VIRTUAL_GPS_OK);
    CHECK(sample.state == VIRTUAL_GPS_VALID && sample.source == VIRTUAL_GPS_SOURCE_SIMULATED);
    CHECK(sample.has_utc && sample.utc_ms == fixture_utc && sample.elapsed_ms == 0);
    CLOSE(sample.fix.latitude_deg, fixture.latitude_deg);
    CLOSE(sample.fix.longitude_deg, fixture.longitude_deg);
    CHECK(virtual_gps_advance(&gps, session, 0) == VIRTUAL_GPS_OK);
    struct virtual_gps_packet unchanged = packet_for(&gps, session);
    CHECK(memcmp(&packet, &unchanged, sizeof(packet)) == 0);
    CHECK(virtual_gps_set_available(&gps, session, false) == VIRTUAL_GPS_OK);
    packet = packet_for(&gps, session);
    CHECK(packet.state == VIRTUAL_GPS_UNAVAILABLE);
    CHECK(strcmp(packet.gga, "$GPGGA,123519.123,,,,,0,,,,M,,M,,*75\r\n") == 0);
    CHECK(strcmp(packet.rmc, "$GPRMC,123519.123,V,,,,,,,020124,,,N*45\r\n") == 0);
    CHECK(virtual_gps_read(&gps, session, &sample) == VIRTUAL_GPS_OK);
    CHECK(zero_bytes(&sample.fix, sizeof(sample.fix)) && sample.has_utc);
    CHECK(virtual_gps_advance(&gps, session, 877) == VIRTUAL_GPS_OK);
    CHECK(virtual_gps_set_available(&gps, session, true) == VIRTUAL_GPS_OK);
    CHECK(virtual_gps_read(&gps, session, &sample) == VIRTUAL_GPS_OK);
    CHECK(sample.utc_ms == fixture_utc + 877 && sample.elapsed_ms == 877);
    CLOSE(sample.fix.latitude_deg, fixture.latitude_deg);
    packet = packet_for(&gps, session);
    CHECK(strstr(packet.gga, "123520.000") != NULL);
    CHECK(virtual_gps_stop(&gps, session) == VIRTUAL_GPS_OK);
    CHECK(gps.point_count == 0 && !gps.has_utc && zero_bytes(gps.points, sizeof(gps.points)));
    memset(&packet, 0xa5, sizeof(packet));
    CHECK(virtual_gps_nmea(&gps, session, &packet) == VIRTUAL_GPS_STALE);
    CHECK(zero_bytes(&packet, sizeof(packet)));
    CHECK(virtual_gps_advance(&gps, session, 1) == VIRTUAL_GPS_STALE);
    CHECK(virtual_gps_set_available(&gps, session, true) == VIRTUAL_GPS_STALE);
    CHECK(virtual_gps_stop(&gps, session) == VIRTUAL_GPS_STALE);
    packet = packet_for(&gps, virtual_gps_session(&gps));
    CHECK(packet.state == VIRTUAL_GPS_STOPPED);
    CHECK(virtual_gps_start_fixed(&gps, true, &fixture, fixture_utc, &session) == VIRTUAL_GPS_OK);
    CHECK(virtual_gps_start_fixed(&gps, false, &fixture, fixture_utc, NULL) == VIRTUAL_GPS_DISABLED);
    CHECK(virtual_gps_read(&gps, session, &sample) == VIRTUAL_GPS_STALE);
    CHECK(gps.state == VIRTUAL_GPS_STOPPED && gps.point_count == 0 && !gps.has_utc);
    session = virtual_gps_session(&gps);
    CHECK(virtual_gps_reset(&gps) == VIRTUAL_GPS_OK);
    CHECK(virtual_gps_read(&gps, session, &sample) == VIRTUAL_GPS_STALE);
}

static void set_field(struct virtual_gps_fix *fix, unsigned field, double value)
{
    switch (field) {
    case 0: fix->latitude_deg = value; break;
    case 1: fix->longitude_deg = value; break;
    case 2: fix->altitude_msl_m = value; break;
    case 3: fix->speed_mps = value; break;
    default: fix->course_deg = value; break;
    }
}

static void test_rejection(void)
{
    struct virtual_gps gps;
    virtual_gps_init(&gps);
    uint64_t session;
    CHECK(virtual_gps_start_fixed(&gps, true, &fixture, fixture_utc, &session) == VIRTUAL_GPS_OK);
    const struct virtual_gps before = gps;
    const double invalid[][5] = {
        {NAN, INFINITY, -INFINITY, -90.00001, 90.00001},
        {NAN, INFINITY, -INFINITY, -180.00001, 180.00001},
        {NAN, INFINITY, -INFINITY, -10000.00001, 100000.00001},
        {NAN, INFINITY, -INFINITY, -0.00001, 1000.00001},
        {NAN, INFINITY, -INFINITY, -0.00001, 360.0}
    };
    for (unsigned field = 0; field < 5; ++field) {
        for (unsigned i = 0; i < 5; ++i) {
            struct virtual_gps_fix bad = fixture;
            uint64_t token = UINT64_MAX;
            set_field(&bad, field, invalid[field][i]);
            CHECK(virtual_gps_start_fixed(&gps, true, &bad, fixture_utc, &token) == VIRTUAL_GPS_INVALID);
            CHECK(token == 0);
            CHECK(memcmp(&gps, &before, sizeof(gps)) == 0);
        }
    }
    const int64_t bad_utc[] = {INT64_MIN, INT64_MAX, VIRTUAL_GPS_UTC_MIN_MS - 1, VIRTUAL_GPS_UTC_MAX_MS + 1};
    for (size_t i = 0; i < sizeof(bad_utc) / sizeof(bad_utc[0]); ++i) {
        CHECK(virtual_gps_start_fixed(&gps, true, &fixture, bad_utc[i], NULL) == VIRTUAL_GPS_INVALID);
        CHECK(memcmp(&gps, &before, sizeof(gps)) == 0);
    }
    struct virtual_gps_point points[] = {{0, fixture}, {1000, fixture}};
    CHECK(virtual_gps_start_trajectory(&gps, true, NULL, 2, fixture_utc, NULL) == VIRTUAL_GPS_INVALID);
    CHECK(virtual_gps_start_trajectory(&gps, true, points, 0, fixture_utc, NULL) == VIRTUAL_GPS_INVALID);
    CHECK(virtual_gps_start_trajectory(&gps, true, points, 65, fixture_utc, NULL) == VIRTUAL_GPS_INVALID);
    points[0].offset_ms = 1;
    CHECK(virtual_gps_start_trajectory(&gps, true, points, 2, fixture_utc, NULL) == VIRTUAL_GPS_INVALID);
    points[0].offset_ms = 0;
    points[1].offset_ms = 0;
    CHECK(virtual_gps_start_trajectory(&gps, true, points, 2, fixture_utc, NULL) == VIRTUAL_GPS_INVALID);
    points[1].offset_ms = UINT64_MAX;
    CHECK(virtual_gps_start_trajectory(&gps, true, points, 2, fixture_utc, NULL) == VIRTUAL_GPS_INVALID);
    points[1].offset_ms = 1000;
    points[1].fix.speed_mps = NAN;
    CHECK(virtual_gps_start_trajectory(&gps, true, points, 2, fixture_utc, NULL) == VIRTUAL_GPS_INVALID);
    CHECK(memcmp(&gps, &before, sizeof(gps)) == 0);
    CHECK(virtual_gps_advance(&gps, session, UINT64_MAX) == VIRTUAL_GPS_OVERFLOW);
    CHECK(memcmp(&gps, &before, sizeof(gps)) == 0);
    struct virtual_gps_sample sample;
    struct virtual_gps_packet packet;
    memset(&sample, 0xa5, sizeof(sample));
    CHECK(virtual_gps_read(&gps, 0, &sample) == VIRTUAL_GPS_STALE);
    CHECK(zero_bytes(&sample, sizeof(sample)));
    memset(&packet, 0xa5, sizeof(packet));
    CHECK(virtual_gps_nmea(NULL, session, &packet) == VIRTUAL_GPS_INVALID);
    CHECK(zero_bytes(&packet, sizeof(packet)));
    CHECK(virtual_gps_read(&gps, session, NULL) == VIRTUAL_GPS_INVALID);
    CHECK(virtual_gps_nmea(&gps, session, NULL) == VIRTUAL_GPS_INVALID);
    CHECK(virtual_gps_reset(NULL) == VIRTUAL_GPS_INVALID);
    CHECK(virtual_gps_session(NULL) == 0);
    CHECK(virtual_gps_start_fixed(NULL, true, &fixture, fixture_utc, NULL) == VIRTUAL_GPS_INVALID);
    struct virtual_gps uninitialized = {0};
    CHECK(virtual_gps_read(&uninitialized, 0, &sample) == VIRTUAL_GPS_INVALID);
    CHECK(virtual_gps_start_fixed(&uninitialized, true, &fixture, fixture_utc, NULL) == VIRTUAL_GPS_INVALID);
}

static void test_boundaries_and_rounding(void)
{
    struct virtual_gps gps;
    virtual_gps_init(&gps);
    uint64_t session;
    for (unsigned mask = 0; mask < 4; ++mask) {
        struct virtual_gps_fix edge = {mask & 1 ? -90.0 : 90.0, mask & 2 ? -180.0 : 180.0,
                                      mask & 1 ? -10000.0 : 100000.0, 1000.0, 359.99999};
        CHECK(virtual_gps_start_fixed(&gps, true, &edge, VIRTUAL_GPS_UTC_MAX_MS, &session) == VIRTUAL_GPS_OK);
        struct virtual_gps_packet packet = packet_for(&gps, session);
        CHECK(strstr(packet.gga, mask & 1 ? "9000.0000,S" : "9000.0000,N") != NULL);
        CHECK(strstr(packet.gga, mask & 2 ? "18000.0000,W" : "18000.0000,E") != NULL);
        CHECK(strstr(packet.gga, mask & 1 ? "-10000.0,M" : "100000.0,M") != NULL);
        CHECK(strstr(packet.rmc, ",1943.84,0.0,311299,,,S") != NULL);
        CHECK(virtual_gps_advance(&gps, session, 1) == VIRTUAL_GPS_OVERFLOW);
        struct virtual_gps_packet unchanged = packet_for(&gps, session);
        CHECK(memcmp(&packet, &unchanged, sizeof(packet)) == 0);
    }
    struct virtual_gps_fix carry = {12.999999999, -179.999999999, -0.00001, 0.0, 359.94};
    CHECK(virtual_gps_start_fixed(&gps, true, &carry, VIRTUAL_GPS_UTC_MIN_MS, &session) == VIRTUAL_GPS_OK);
    struct virtual_gps_packet packet = packet_for(&gps, session);
    CHECK(strstr(packet.gga, "1300.0000,N,18000.0000,W,8,,,0.0,M") != NULL);
    CHECK(strstr(packet.rmc, ",0.00,359.9,010100,,,S") != NULL);
    struct virtual_gps_fix zero = {-0.0, -0.000000001, -0.0, -0.0, -0.0};
    CHECK(virtual_gps_start_fixed(&gps, true, &zero, VIRTUAL_GPS_UTC_MIN_MS, &session) == VIRTUAL_GPS_OK);
    packet = packet_for(&gps, session);
    CHECK(strstr(packet.gga, "0000.0000,N,00000.0000,E,8,,,0.0,M") != NULL);
    CHECK(strstr(packet.rmc, ",0.00,0.0,") != NULL);
    CHECK(strstr(packet.gga, "-0") == NULL && strstr(packet.rmc, "-0") == NULL);
}

static void test_trajectory(void)
{
    struct virtual_gps gps;
    virtual_gps_init(&gps);
    struct virtual_gps_point points[] = {
        {0, {10, 179, 100, 0, 350}}, {1000, {20, -179, 200, 20, 10}},
        {2000, {30, -178, 300, 40, 20}}
    };
    uint64_t session;
    CHECK(virtual_gps_start_trajectory(&gps, true, points, 3, fixture_utc, &session) == VIRTUAL_GPS_OK);
    points[0].fix.latitude_deg = -89; /* copied input, never a dangling caller reference */
    CHECK(virtual_gps_advance(&gps, session, 500) == VIRTUAL_GPS_OK);
    struct virtual_gps_sample sample;
    CHECK(virtual_gps_read(&gps, session, &sample) == VIRTUAL_GPS_OK);
    CLOSE(sample.fix.latitude_deg, 15); CLOSE(sample.fix.longitude_deg, 180);
    CLOSE(sample.fix.altitude_msl_m, 150); CLOSE(sample.fix.speed_mps, 10);
    CLOSE(sample.fix.course_deg, 0);
    struct virtual_gps_packet packet = packet_for(&gps, session);
    CHECK(strstr(packet.gga, "1500.0000,N,18000.0000,E,8,,,150.0,M") != NULL);
    CHECK(strstr(packet.rmc, ",19.44,0.0,") != NULL);
    CHECK(virtual_gps_advance(&gps, session, 500) == VIRTUAL_GPS_OK);
    CHECK(virtual_gps_read(&gps, session, &sample) == VIRTUAL_GPS_OK);
    CLOSE(sample.fix.longitude_deg, -179); CLOSE(sample.fix.course_deg, 10);
    CHECK(virtual_gps_set_available(&gps, session, false) == VIRTUAL_GPS_OK);
    CHECK(virtual_gps_advance(&gps, session, 500) == VIRTUAL_GPS_OK);
    packet = packet_for(&gps, session);
    CHECK(packet.state == VIRTUAL_GPS_UNAVAILABLE);
    CHECK(virtual_gps_set_available(&gps, session, true) == VIRTUAL_GPS_OK);
    CHECK(virtual_gps_read(&gps, session, &sample) == VIRTUAL_GPS_OK);
    CLOSE(sample.fix.latitude_deg, 25); CLOSE(sample.fix.longitude_deg, -178.5);
    CLOSE(sample.fix.altitude_msl_m, 250); CLOSE(sample.fix.speed_mps, 30);
    CLOSE(sample.fix.course_deg, 15);
    CHECK(virtual_gps_advance(&gps, session, 5000000) == VIRTUAL_GPS_OK);
    CHECK(virtual_gps_read(&gps, session, &sample) == VIRTUAL_GPS_OK);
    CLOSE(sample.fix.latitude_deg, 30); CLOSE(sample.fix.longitude_deg, -178);
    CLOSE(sample.fix.course_deg, 20); CHECK(sample.utc_ms == fixture_utc + 5001500);
    struct virtual_gps_point reverse[] = {{0, {0, -179, 0, 0, 10}}, {1000, {0, 179, 0, 0, 350}}};
    CHECK(virtual_gps_start_trajectory(&gps, true, reverse, 2, fixture_utc, &session) == VIRTUAL_GPS_OK);
    CHECK(virtual_gps_advance(&gps, session, 500) == VIRTUAL_GPS_OK);
    CHECK(virtual_gps_read(&gps, session, &sample) == VIRTUAL_GPS_OK);
    CLOSE(sample.fix.longitude_deg, -180); CLOSE(sample.fix.course_deg, 0);
    packet = packet_for(&gps, session);
    CHECK(strstr(packet.gga, "18000.0000,W") != NULL);
    struct virtual_gps_point maximum[VIRTUAL_GPS_MAX_POINTS];
    for (unsigned i = 0; i < VIRTUAL_GPS_MAX_POINTS; ++i) {
        maximum[i].offset_ms = i * 1000u;
        maximum[i].fix = fixture;
        maximum[i].fix.latitude_deg = i;
    }
    CHECK(virtual_gps_start_trajectory(&gps, true, maximum, VIRTUAL_GPS_MAX_POINTS, fixture_utc, &session) == VIRTUAL_GPS_OK);
    for (unsigned i = 0; i < 256; ++i) {
        CHECK(virtual_gps_read(&gps, session, &sample) == VIRTUAL_GPS_OK);
        CLOSE(sample.fix.latitude_deg, i < 252 ? i * 0.25 : 63.0);
        CHECK(virtual_gps_advance(&gps, session, 250) == VIRTUAL_GPS_OK);
    }
}

static void test_utc(void)
{
    const struct { int64_t utc; const char *time; const char *date; } dates[] = {
        {VIRTUAL_GPS_UTC_MIN_MS, "000000.000", "010100"},
        {INT64_C(951782399999), "235959.999", "280200"},
        {INT64_C(951782400000), "000000.000", "290200"},
        {INT64_C(1704067199999), "235959.999", "311223"},
        {INT64_C(1704067200000), "000000.000", "010124"},
        {INT64_C(1709164799999), "235959.999", "280224"},
        {INT64_C(1709164800000), "000000.000", "290224"},
        {INT64_C(1709251200000), "000000.000", "010324"},
        {INT64_C(1677628800000), "000000.000", "010323"},
        {VIRTUAL_GPS_UTC_MAX_MS, "235959.999", "311299"}
    };
    struct virtual_gps gps;
    virtual_gps_init(&gps);
    for (size_t i = 0; i < sizeof(dates) / sizeof(dates[0]); ++i) {
        uint64_t session;
        CHECK(virtual_gps_start_fixed(&gps, true, &fixture, dates[i].utc, &session) == VIRTUAL_GPS_OK);
        struct virtual_gps_packet packet = packet_for(&gps, session);
        char body[83], *fields[20];
        CHECK(parse(packet.gga, packet.gga_length, body, fields) == 15);
        CHECK(strcmp(fields[1], dates[i].time) == 0);
        CHECK(parse(packet.rmc, packet.rmc_length, body, fields) == 13);
        CHECK(strcmp(fields[1], dates[i].time) == 0 && strcmp(fields[9], dates[i].date) == 0);
        if (strcmp(dates[i].time, "235959.999") == 0 && dates[i].utc != VIRTUAL_GPS_UTC_MAX_MS) {
            CHECK(virtual_gps_advance(&gps, session, 1) == VIRTUAL_GPS_OK);
            packet = packet_for(&gps, session);
            CHECK(strstr(packet.rmc, "000000.000") != NULL);
        }
    }
    /* The backend never consults the current timezone or emits locale decimal commas. */
    uint64_t session;
    CHECK(virtual_gps_start_fixed(&gps, true, &fixture, fixture_utc, &session) == VIRTUAL_GPS_OK);
    struct virtual_gps_packet before = packet_for(&gps, session);
    (void)setlocale(LC_NUMERIC, "");
    struct virtual_gps_packet after = packet_for(&gps, session);
    CHECK(memcmp(&before, &after, sizeof(before)) == 0);
    (void)setlocale(LC_NUMERIC, "C");
}

static void test_session_isolation(void)
{
    struct virtual_gps gps;
    virtual_gps_init(&gps);
    uint64_t previous = virtual_gps_session(&gps);
    struct virtual_gps_sample sample;
    for (unsigned i = 0; i < 100; ++i) {
        uint64_t current;
        CHECK(virtual_gps_start_fixed(&gps, true, &fixture, fixture_utc, &current) == VIRTUAL_GPS_OK);
        CHECK(current > previous);
        CHECK(virtual_gps_read(&gps, previous, &sample) == VIRTUAL_GPS_STALE);
        CHECK(virtual_gps_advance(&gps, previous, 1000) == VIRTUAL_GPS_STALE);
        CHECK(virtual_gps_stop(&gps, previous) == VIRTUAL_GPS_STALE);
        CHECK(virtual_gps_reset(&gps) == VIRTUAL_GPS_OK);
        CHECK(virtual_gps_read(&gps, current, &sample) == VIRTUAL_GPS_STALE);
        CHECK(zero_bytes(&sample, sizeof(sample)));
        previous = virtual_gps_session(&gps);
    }
    /* Deliberate private-state fault injection only, to test no uint64 wrap/revival. */
    gps.session = UINT64_MAX;
    CHECK(virtual_gps_start_fixed(&gps, true, &fixture, fixture_utc, NULL) == VIRTUAL_GPS_OVERFLOW);
    CHECK(gps.session == UINT64_MAX && gps.state == VIRTUAL_GPS_STOPPED);
    CHECK(virtual_gps_reset(&gps) == VIRTUAL_GPS_OVERFLOW);
    struct virtual_gps_packet packet = packet_for(&gps, UINT64_MAX);
    CHECK(packet.state == VIRTUAL_GPS_STOPPED && gps.point_count == 0);
}

int main(void)
{
    test_fixed_and_lifecycle();
    test_rejection();
    test_boundaries_and_rounding();
    test_trajectory();
    test_utc();
    test_session_isolation();
    printf("virtual_gps_test: %u assertions passed; golden NMEA, trajectory, UTC, stale-session checks\n", assertions);
    return 0;
}
