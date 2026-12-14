// SPDX-License-Identifier: GPL-3.0-or-later
#define _POSIX_C_SOURCE 200809L
#include "location_snapshot.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

_Static_assert(sizeof(double) == 8, "The wire format needs binary64 doubles");

static uint32_t u32(const unsigned char *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t u64(const unsigned char *p) {
    return (uint64_t)u32(p) | (uint64_t)u32(p + 4) << 32;
}

static double f64(const unsigned char *p) {
    uint64_t bits = u64(p);
    double value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static int fail(int error) { errno = error; return -1; }

int idroid_location_decode(const void *bytes, size_t size, uint64_t now,
        int64_t boot_count, struct idroid_location_snapshot *out) {
    if (out == NULL) return fail(EINVAL);
    memset(out, 0, sizeof(*out));
    if (bytes == NULL || size != IDROID_LOCATION_SIZE) return fail(EINVAL);
    const unsigned char *p = bytes;
    if (memcmp(p, "IDLC", 4) != 0 || p[4] != 1 || p[5] != 0 || p[6] != 80 || p[7] != 0)
        return fail(EINVAL);
    struct idroid_location_snapshot s = {0};
    s.flags = u32(p + 8);
    s.provider = u32(p + 12);
    s.captured_elapsed_ns = u64(p + 16);
    s.sample_elapsed_ns = u64(p + 24);
    s.unix_ms = u64(p + 32);
    s.latitude = f64(p + 40);
    s.longitude = f64(p + 48);
    s.accuracy_meters = f64(p + 56);
    s.expires_elapsed_ns = u64(p + 64);
    uint64_t record_boot = u64(p + 72);
    if (record_boot > INT64_MAX) return fail(EINVAL);
    s.boot_count = (int64_t)record_boot;
    if ((s.flags & ~IDROID_LOCATION_COARSE) != 0
            || (s.provider != IDROID_LOCATION_GPS && s.provider != IDROID_LOCATION_NETWORK)
            || ((s.flags & IDROID_LOCATION_COARSE) && s.provider == IDROID_LOCATION_GPS)
            || s.sample_elapsed_ns == 0
            || s.sample_elapsed_ns > (uint64_t)INT64_MAX - IDROID_LOCATION_TTL_NS
            || s.captured_elapsed_ns < s.sample_elapsed_ns
            || s.expires_elapsed_ns != s.sample_elapsed_ns + IDROID_LOCATION_TTL_NS
            || s.captured_elapsed_ns >= s.expires_elapsed_ns
            || s.unix_ms == 0 || s.unix_ms > UINT64_C(253402300799999)
            || !isfinite(s.latitude) || s.latitude < -90 || s.latitude > 90
            || !isfinite(s.longitude) || s.longitude < -180 || s.longitude > 180
            || !isfinite(s.accuracy_meters) || s.accuracy_meters < 0)
        return fail(EINVAL);
    if (boot_count < 0 || s.boot_count != boot_count || now < s.captured_elapsed_ns
            || now >= s.expires_elapsed_ns) return fail(ESTALE);
    *out = s;
    return 0;
}

int idroid_location_read(const char *path, uint64_t now, int64_t boot_count,
        struct idroid_location_snapshot *out) {
    if (out == NULL) return fail(EINVAL);
    memset(out, 0, sizeof(*out));
    if (path == NULL) return fail(EINVAL);
    /* O_NONBLOCK makes even an unexpected FIFO fail without blocking the foreground app. */
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return -1;
    struct stat st;
    int error = 0;
    if (fstat(fd, &st) != 0) error = errno;
    else if (!S_ISREG(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 0077) != 0 || st.st_nlink != 1)
        error = EACCES;
    else if (st.st_size != IDROID_LOCATION_SIZE) error = EINVAL;
    unsigned char bytes[IDROID_LOCATION_SIZE];
    size_t offset = 0;
    while (!error && offset < sizeof(bytes)) {
        ssize_t n = read(fd, bytes + offset, sizeof(bytes) - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) error = errno;
        else if (n == 0) error = EINVAL;
        else offset += (size_t)n;
    }
    // Reject a record that grew after fstat, too. Atomic replacement does not mutate this fd.
    if (!error) {
        unsigned char extra;
        ssize_t n;
        do { n = read(fd, &extra, 1); } while (n < 0 && errno == EINTR);
        if (n < 0) error = errno;
        else if (n != 0) error = EINVAL;
    }
    if (close(fd) != 0 && !error) error = errno;
    if (error) return fail(error);
    return idroid_location_decode(bytes, sizeof(bytes), now, boot_count, out);
}
