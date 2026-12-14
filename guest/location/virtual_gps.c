/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "virtual_gps.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static bool valid_fix(const struct virtual_gps_fix *fix)
{
    return isfinite(fix->latitude_deg) && fabs(fix->latitude_deg) <= 90.0 &&
           isfinite(fix->longitude_deg) && fabs(fix->longitude_deg) <= 180.0 &&
           isfinite(fix->altitude_msl_m) && fix->altitude_msl_m >= -10000.0 &&
           fix->altitude_msl_m <= 100000.0 && isfinite(fix->speed_mps) &&
           fix->speed_mps >= 0.0 && fix->speed_mps <= 1000.0 &&
           isfinite(fix->course_deg) && fix->course_deg >= 0.0 && fix->course_deg < 360.0;
}

void virtual_gps_init(struct virtual_gps *gps)
{
    if (gps != NULL) {
        memset(gps, 0, sizeof(*gps));
        gps->session = 1;
    }
}

uint64_t virtual_gps_session(const struct virtual_gps *gps)
{
    return gps != NULL ? gps->session : 0;
}

int virtual_gps_reset(struct virtual_gps *gps)
{
    if (gps == NULL || gps->session == 0)
        return VIRTUAL_GPS_INVALID;
    const uint64_t old_session = gps->session;
    memset(gps, 0, sizeof(*gps));
    gps->session = old_session == UINT64_MAX ? UINT64_MAX : old_session + 1;
    return old_session == UINT64_MAX ? VIRTUAL_GPS_OVERFLOW : VIRTUAL_GPS_OK;
}

static int check_session(const struct virtual_gps *gps, uint64_t session)
{
    if (gps == NULL || gps->session == 0)
        return VIRTUAL_GPS_INVALID;
    if (session == 0 || session != gps->session)
        return VIRTUAL_GPS_STALE;
    return VIRTUAL_GPS_OK;
}

int virtual_gps_start_trajectory(struct virtual_gps *gps, bool user_enabled,
                                 const struct virtual_gps_point *points, size_t count,
                                 int64_t utc_ms, uint64_t *session_out)
{
    if (session_out != NULL)
        *session_out = 0;
    if (gps == NULL || gps->session == 0)
        return VIRTUAL_GPS_INVALID;
    if (!user_enabled) {
        (void)virtual_gps_reset(gps);
        return VIRTUAL_GPS_DISABLED;
    }
    if (points == NULL || count == 0 || count > VIRTUAL_GPS_MAX_POINTS ||
        utc_ms < VIRTUAL_GPS_UTC_MIN_MS || utc_ms > VIRTUAL_GPS_UTC_MAX_MS)
        return VIRTUAL_GPS_INVALID;
    for (size_t i = 0; i < count; ++i) {
        if (!valid_fix(&points[i].fix) || (i == 0 && points[i].offset_ms != 0) ||
            (i > 0 && points[i].offset_ms <= points[i - 1].offset_ms) ||
            points[i].offset_ms > (uint64_t)(VIRTUAL_GPS_UTC_MAX_MS - utc_ms))
            return VIRTUAL_GPS_INVALID;
    }
    if (gps->session == UINT64_MAX) {
        (void)virtual_gps_reset(gps);
        return VIRTUAL_GPS_OVERFLOW;
    }
    /* Copy before clearing so even a caller-owned view into storage is harmless. */
    struct virtual_gps_point copy[VIRTUAL_GPS_MAX_POINTS];
    memcpy(copy, points, count * sizeof(*points));
    const uint64_t next_session = gps->session + 1;
    memset(gps, 0, sizeof(*gps));
    gps->session = next_session;
    gps->state = VIRTUAL_GPS_VALID;
    gps->has_utc = true;
    gps->utc_start_ms = utc_ms;
    gps->point_count = count;
    memcpy(gps->points, copy, count * sizeof(*points));
    if (session_out != NULL)
        *session_out = next_session;
    return VIRTUAL_GPS_OK;
}

int virtual_gps_start_fixed(struct virtual_gps *gps, bool user_enabled,
                            const struct virtual_gps_fix *fix, int64_t utc_ms,
                            uint64_t *session_out)
{
    struct virtual_gps_point point;
    memset(&point, 0, sizeof(point));
    if (fix != NULL)
        point.fix = *fix;
    return virtual_gps_start_trajectory(gps, user_enabled, fix != NULL ? &point : NULL,
                                       1, utc_ms, session_out);
}

int virtual_gps_advance(struct virtual_gps *gps, uint64_t session, uint64_t delta_ms)
{
    const int result = check_session(gps, session);
    if (result != VIRTUAL_GPS_OK)
        return result;
    if (gps->state == VIRTUAL_GPS_STOPPED || !gps->has_utc)
        return VIRTUAL_GPS_BAD_STATE;
    const uint64_t limit = (uint64_t)(VIRTUAL_GPS_UTC_MAX_MS - gps->utc_start_ms);
    if (delta_ms > limit - gps->elapsed_ms)
        return VIRTUAL_GPS_OVERFLOW;
    gps->elapsed_ms += delta_ms;
    return VIRTUAL_GPS_OK;
}

int virtual_gps_set_available(struct virtual_gps *gps, uint64_t session, bool available)
{
    const int result = check_session(gps, session);
    if (result != VIRTUAL_GPS_OK)
        return result;
    if (gps->state == VIRTUAL_GPS_STOPPED)
        return VIRTUAL_GPS_BAD_STATE;
    gps->state = available ? VIRTUAL_GPS_VALID : VIRTUAL_GPS_UNAVAILABLE;
    return VIRTUAL_GPS_OK;
}

int virtual_gps_stop(struct virtual_gps *gps, uint64_t session)
{
    const int result = check_session(gps, session);
    return result == VIRTUAL_GPS_OK ? virtual_gps_reset(gps) : result;
}

static double lerp(double a, double b, double fraction)
{
    return a + (b - a) * fraction;
}

static double angular_lerp(double a, double b, double fraction, bool longitude)
{
    double delta = b - a;
    if (delta > 180.0)
        delta -= 360.0;
    else if (delta < -180.0)
        delta += 360.0;
    double value = a + delta * fraction;
    if (longitude) {
        if (value > 180.0)
            value -= 360.0;
        else if (value < -180.0)
            value += 360.0;
    } else {
        if (value >= 360.0)
            value -= 360.0;
        else if (value < 0.0)
            value += 360.0;
    }
    return value == 0.0 ? 0.0 : value; /* canonical positive zero */
}

int virtual_gps_read(const struct virtual_gps *gps, uint64_t session,
                     struct virtual_gps_sample *sample)
{
    if (sample == NULL)
        return VIRTUAL_GPS_INVALID;
    memset(sample, 0, sizeof(*sample));
    const int result = check_session(gps, session);
    if (result != VIRTUAL_GPS_OK)
        return result;
    sample->session = gps->session;
    sample->source = VIRTUAL_GPS_SOURCE_SIMULATED;
    sample->state = gps->state;
    sample->has_utc = gps->has_utc;
    sample->elapsed_ms = gps->elapsed_ms;
    if (gps->has_utc)
        sample->utc_ms = gps->utc_start_ms + (int64_t)gps->elapsed_ms;
    if (gps->state != VIRTUAL_GPS_VALID)
        return VIRTUAL_GPS_OK;
    size_t next = 1;
    while (next < gps->point_count && gps->elapsed_ms >= gps->points[next].offset_ms)
        ++next;
    if (next == gps->point_count) {
        sample->fix = gps->points[next - 1].fix;
        return VIRTUAL_GPS_OK;
    }
    const struct virtual_gps_point *a = &gps->points[next - 1];
    const struct virtual_gps_point *b = &gps->points[next];
    const double fraction = (double)(gps->elapsed_ms - a->offset_ms) /
                            (double)(b->offset_ms - a->offset_ms);
    sample->fix.latitude_deg = lerp(a->fix.latitude_deg, b->fix.latitude_deg, fraction);
    sample->fix.longitude_deg = angular_lerp(a->fix.longitude_deg, b->fix.longitude_deg,
                                             fraction, true);
    sample->fix.altitude_msl_m = lerp(a->fix.altitude_msl_m, b->fix.altitude_msl_m, fraction);
    sample->fix.speed_mps = lerp(a->fix.speed_mps, b->fix.speed_mps, fraction);
    sample->fix.course_deg = angular_lerp(a->fix.course_deg, b->fix.course_deg, fraction, false);
    return VIRTUAL_GPS_OK;
}

static bool leap_year(unsigned year)
{
    return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

static void decimal_digits(char *out, unsigned value, size_t width)
{
    while (width != 0) {
        out[--width] = (char)('0' + value % 10);
        value /= 10;
    }
}

static void utc_fields(int64_t utc_ms, char time[11], char date[7])
{
    uint64_t days = (uint64_t)((utc_ms - VIRTUAL_GPS_UTC_MIN_MS) / INT64_C(86400000));
    unsigned year = 2000;
    while (days >= (uint64_t)(leap_year(year) ? 366 : 365)) {
        days -= leap_year(year) ? 366u : 365u;
        ++year;
    }
    static const unsigned month_days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    unsigned month = 0;
    for (;;) {
        const unsigned length = month_days[month] + (month == 1 && leap_year(year) ? 1u : 0u);
        if (days < length)
            break;
        days -= length;
        ++month;
    }
    const unsigned daytime = (unsigned)(utc_ms % INT64_C(86400000));
    decimal_digits(time, daytime / 3600000, 2);
    decimal_digits(time + 2, daytime / 60000 % 60, 2);
    decimal_digits(time + 4, daytime / 1000 % 60, 2);
    time[6] = '.';
    decimal_digits(time + 7, daytime % 1000, 3);
    time[10] = '\0';
    decimal_digits(date, (unsigned)days + 1, 2);
    decimal_digits(date + 2, month + 1, 2);
    decimal_digits(date + 4, year % 100, 2);
    date[6] = '\0';
}

static void coordinate(double value, bool longitude, char text[12], char *hemisphere)
{
    /* Round the WHOLE angle before splitting, so 59.99995 minutes carries correctly. */
    const uint32_t scaled = (uint32_t)floor(fabs(value) * 600000.0 + 0.5);
    const unsigned degrees = scaled / 600000;
    const unsigned minutes = scaled / 10000 % 60;
    const unsigned fraction = scaled % 10000;
    (void)snprintf(text, 12, longitude ? "%03u%02u.%04u" : "%02u%02u.%04u",
                   degrees, minutes, fraction);
    *hemisphere = longitude ? (value < 0.0 && scaled != 0 ? 'W' : 'E') :
                              (value < 0.0 && scaled != 0 ? 'S' : 'N');
}

static int finish_sentence(const char *body, char output[VIRTUAL_GPS_NMEA_CAPACITY],
                            size_t *length)
{
    const size_t body_length = strlen(body);
    if (body_length + 6 >= VIRTUAL_GPS_NMEA_CAPACITY)
        return VIRTUAL_GPS_OVERFLOW;
    unsigned checksum = 0;
    for (size_t i = 0; i < body_length; ++i)
        checksum ^= (unsigned char)body[i];
    const int count = snprintf(output, VIRTUAL_GPS_NMEA_CAPACITY, "$%s*%02X\r\n", body, checksum);
    if (count < 0 || (size_t)count >= VIRTUAL_GPS_NMEA_CAPACITY)
        return VIRTUAL_GPS_OVERFLOW;
    *length = (size_t)count;
    return VIRTUAL_GPS_OK;
}

int virtual_gps_nmea(const struct virtual_gps *gps, uint64_t session,
                     struct virtual_gps_packet *packet)
{
    if (packet == NULL)
        return VIRTUAL_GPS_INVALID;
    memset(packet, 0, sizeof(*packet));
    struct virtual_gps_sample sample;
    const int result = virtual_gps_read(gps, session, &sample);
    if (result != VIRTUAL_GPS_OK)
        return result;
    char time[11] = "", date[7] = "";
    if (sample.has_utc)
        utc_fields(sample.utc_ms, time, date);
    char gga[128], rmc[128];
    int gga_size, rmc_size;
    if (sample.state == VIRTUAL_GPS_VALID) {
        char lat[12], lon[12], ns, ew;
        coordinate(sample.fix.latitude_deg, false, lat, &ns);
        coordinate(sample.fix.longitude_deg, true, lon, &ew);
        const uint64_t altitude = (uint64_t)floor(fabs(sample.fix.altitude_msl_m) * 10.0 + 0.5);
        const char *sign = sample.fix.altitude_msl_m < 0.0 && altitude != 0 ? "-" : "";
        const uint64_t speed = (uint64_t)floor(sample.fix.speed_mps * (3600.0 / 1852.0) * 100.0 + 0.5);
        const unsigned course = (unsigned)floor(sample.fix.course_deg * 10.0 + 0.5) % 3600;
        gga_size = snprintf(gga, sizeof(gga), "GPGGA,%s,%s,%c,%s,%c,8,,,%s%" PRIu64 ".%u,M,,M,,",
                            time, lat, ns, lon, ew, sign, altitude / 10, (unsigned)(altitude % 10));
        /* Mode S must carry warning V, not a real autonomous navigation fix. */
        rmc_size = snprintf(rmc, sizeof(rmc), "GPRMC,%s,V,%s,%c,%s,%c,%" PRIu64 ".%02u,%u.%u,%s,,,S",
                            time, lat, ns, lon, ew, speed / 100, (unsigned)(speed % 100),
                            course / 10, course % 10, date);
    } else {
        gga_size = snprintf(gga, sizeof(gga), "GPGGA,%s,,,,,0,,,,M,,M,,", time);
        rmc_size = snprintf(rmc, sizeof(rmc), "GPRMC,%s,V,,,,,,,%s,,,N", time, date);
    }
    if (gga_size < 0 || rmc_size < 0 || (size_t)gga_size >= sizeof(gga) ||
        (size_t)rmc_size >= sizeof(rmc) ||
        finish_sentence(gga, packet->gga, &packet->gga_length) != VIRTUAL_GPS_OK ||
        finish_sentence(rmc, packet->rmc, &packet->rmc_length) != VIRTUAL_GPS_OK) {
        memset(packet, 0, sizeof(*packet));
        return VIRTUAL_GPS_OVERFLOW;
    }
    packet->source = sample.source;
    packet->state = sample.state;
    packet->session = sample.session;
    return VIRTUAL_GPS_OK;
}
