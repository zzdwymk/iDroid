/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef IDROID_VIRTUAL_GPS_H
#define IDROID_VIRTUAL_GPS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* iDroid-owned API, not an Apple provider ABI. No radio or OS location calls. */
#define VIRTUAL_GPS_MAX_POINTS 64u
#define VIRTUAL_GPS_NMEA_CAPACITY 83u /* 82 bytes including CRLF, plus NUL. */
#define VIRTUAL_GPS_UTC_MIN_MS INT64_C(946684800000)   /* 2000-01-01 */
#define VIRTUAL_GPS_UTC_MAX_MS INT64_C(4102444799999)  /* 2099-12-31 */

enum virtual_gps_state {
    VIRTUAL_GPS_STOPPED = 0,
    VIRTUAL_GPS_VALID = 1,
    VIRTUAL_GPS_UNAVAILABLE = 2
};

enum virtual_gps_source { VIRTUAL_GPS_SOURCE_SIMULATED = 1 };

enum virtual_gps_result {
    VIRTUAL_GPS_OK = 0,
    VIRTUAL_GPS_INVALID = -1,
    VIRTUAL_GPS_DISABLED = -2,
    VIRTUAL_GPS_STALE = -3,
    VIRTUAL_GPS_OVERFLOW = -4,
    VIRTUAL_GPS_BAD_STATE = -5
};

struct virtual_gps_fix {
    double latitude_deg;       /* [-90, 90] */
    double longitude_deg;      /* [-180, 180] */
    double altitude_msl_m;     /* [-10000, 100000], user-specified mean sea level */
    double speed_mps;          /* [0, 1000], explicitly simulated, not derived */
    double course_deg;         /* [0, 360), clockwise from north */
};

struct virtual_gps_point {
    uint64_t offset_ms;        /* first = 0, subsequent offsets strictly increase */
    struct virtual_gps_fix fix;
};

struct virtual_gps_sample {
    uint64_t session;
    enum virtual_gps_source source;
    enum virtual_gps_state state;
    bool has_utc;
    int64_t utc_ms;
    uint64_t elapsed_ms;
    struct virtual_gps_fix fix; /* zeroed unless state == VALID; zero is not a fix */
};

struct virtual_gps_packet {
    enum virtual_gps_source source;
    enum virtual_gps_state state;
    uint64_t session;
    size_t gga_length;         /* excludes NUL, includes CRLF */
    size_t rmc_length;
    char gga[VIRTUAL_GPS_NMEA_CAPACITY];
    char rmc[VIRTUAL_GPS_NMEA_CAPACITY];
};

/* Stack-allocatable storage. Treat every field as private; do not copy live contexts.
 * Initialize ONCE before use. Use reset, not init, to reset an existing instance.
 * One serial owner; caller must synchronize access and reject queued old sessions. */
struct virtual_gps {
    uint64_t session;
    enum virtual_gps_state state;
    bool has_utc;
    int64_t utc_start_ms;
    uint64_t elapsed_ms;
    size_t point_count;
    struct virtual_gps_point points[VIRTUAL_GPS_MAX_POINTS];
};

void virtual_gps_init(struct virtual_gps *gps);
uint64_t virtual_gps_session(const struct virtual_gps *gps);

/* Opt-in is required on EVERY start. false stops/clears any old session and returns
 * DISABLED; no default coordinates or clock are selected. Other invalid input does
 * not mutate an existing session. Successful starts copy input and rotate session. */
int virtual_gps_start_fixed(struct virtual_gps *gps, bool user_enabled,
                            const struct virtual_gps_fix *fix, int64_t utc_ms,
                            uint64_t *session_out);
int virtual_gps_start_trajectory(struct virtual_gps *gps, bool user_enabled,
                                 const struct virtual_gps_point *points, size_t count,
                                 int64_t utc_ms, uint64_t *session_out);
int virtual_gps_advance(struct virtual_gps *gps, uint64_t session, uint64_t delta_ms);
int virtual_gps_set_available(struct virtual_gps *gps, uint64_t session, bool available);
/* stop/reset clear all coordinates and UTC and rotate session, including if stopped.
 * Exhausted UINT64_MAX never wraps: clears to STOPPED and returns OVERFLOW. */
int virtual_gps_stop(struct virtual_gps *gps, uint64_t session);
int virtual_gps_reset(struct virtual_gps *gps);
int virtual_gps_read(const struct virtual_gps *gps, uint64_t session,
                     struct virtual_gps_sample *sample);
/* Reads the current session, not an arbitrary cached sample. Simulation marker:
 * GGA quality 8, RMC mode S; invalid output quality 0 / status V / mode N.
 * No satellite, HDOP, geoid or magnetic variation measurements are invented. */
int virtual_gps_nmea(const struct virtual_gps *gps, uint64_t session,
                     struct virtual_gps_packet *packet);

#ifdef __cplusplus
}
#endif
#endif
