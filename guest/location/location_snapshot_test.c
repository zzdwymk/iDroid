// SPDX-License-Identifier: GPL-3.0-or-later
#define _POSIX_C_SOURCE 200809L
#include "location_snapshot.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Synthetic offline fixtures ONLY. Never linked into the production collector or a daemon. */
static const uint64_t now = UINT64_C(20) * UINT64_C(1000000000);
static const uint64_t sample = UINT64_C(19) * UINT64_C(1000000000);
static unsigned assertions;

static void put32(unsigned char *p, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (unsigned char)(value >> (8 * i));
}
static void put64(unsigned char *p, uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) p[i] = (unsigned char)(value >> (8 * i));
}
static void putdouble(unsigned char *p, double value) {
    uint64_t bits;
    memcpy(&bits, &value, 8);
    put64(p, bits);
}
static void fixture(unsigned char *p) {
    memset(p, 0, IDROID_LOCATION_SIZE);
    memcpy(p, "IDLC", 4); p[4] = 1; p[6] = IDROID_LOCATION_SIZE;
    put32(p + 8, IDROID_LOCATION_COARSE); put32(p + 12, IDROID_LOCATION_NETWORK);
    put64(p + 16, now); put64(p + 24, sample);
    put64(p + 32, UINT64_C(1700000000000));
    putdouble(p + 40, 12.5); putdouble(p + 48, -45.25); putdouble(p + 56, 1000);
    put64(p + 64, sample + IDROID_LOCATION_TTL_NS); put64(p + 72, 7);
}
static void check(int condition) { ++assertions; assert(condition); }
static void rejected(const unsigned char *p, size_t size, uint64_t t, int64_t boot, int error) {
    struct idroid_location_snapshot s;
    memset(&s, 0x55, sizeof(s));
    check(idroid_location_decode(p, size, t, boot, &s) == -1 && errno == error);
    struct idroid_location_snapshot zero = {0};
    check(memcmp(&s, &zero, sizeof(s)) == 0);
}
static void change64(unsigned offset, uint64_t value) {
    unsigned char p[IDROID_LOCATION_SIZE]; fixture(p); put64(p + offset, value);
    rejected(p, sizeof(p), now, 7, EINVAL);
}
static void change_double(unsigned offset, double value) {
    unsigned char p[IDROID_LOCATION_SIZE]; fixture(p); putdouble(p + offset, value);
    rejected(p, sizeof(p), now, 7, EINVAL);
}
static void save(const char *path, const unsigned char *bytes, size_t size) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    check(fd >= 0); check(write(fd, bytes, size) == (ssize_t)size); check(close(fd) == 0);
}
int main(int argc, char **argv) {
    unsigned char p[IDROID_LOCATION_SIZE], original[IDROID_LOCATION_SIZE]; fixture(p); fixture(original);
    struct idroid_location_snapshot s;
    check(idroid_location_decode(p, sizeof(p), now, 7, &s) == 0);
    check(s.flags == IDROID_LOCATION_COARSE && s.provider == IDROID_LOCATION_NETWORK);
    check(s.latitude == 12.5 && s.longitude == -45.25 && s.accuracy_meters == 1000);
    check(s.sample_elapsed_ns == sample && s.captured_elapsed_ns == now);
    check(s.unix_ms == UINT64_C(1700000000000) && s.boot_count == 7);
    check(idroid_location_decode(p, sizeof(p), sample + IDROID_LOCATION_TTL_NS - 1, 7, &s) == 0);
    rejected(p, sizeof(p), sample + IDROID_LOCATION_TTL_NS, 7, ESTALE);
    rejected(p, sizeof(p), now - 1, 7, ESTALE);
    rejected(p, sizeof(p), now, 8, ESTALE);
    rejected(p, sizeof(p), now, -1, ESTALE);
    rejected(NULL, sizeof(p), now, 7, EINVAL);
    rejected(p, sizeof(p) - 1, now, 7, EINVAL);
    rejected(p, sizeof(p) + 1, now, 7, EINVAL);
    check(idroid_location_decode(p, sizeof(p), now, 7, NULL) == -1 && errno == EINVAL);
    const unsigned headers[] = {0, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    for (unsigned i = 0; i < sizeof(headers) / sizeof(headers[0]); ++i) {
        fixture(p); p[headers[i]] ^= 0x80;
        rejected(p, sizeof(p), now, 7, EINVAL);
    }
    fixture(p); put32(p + 12, IDROID_LOCATION_GPS); rejected(p, sizeof(p), now, 7, EINVAL);
    change64(16, sample - 1); change64(16, UINT64_MAX);
    change64(24, 0); change64(24, INT64_MAX);
    change64(32, 0); change64(32, UINT64_MAX);
    change64(64, sample + IDROID_LOCATION_TTL_NS + 1); change64(72, UINT64_MAX);
    change_double(40, NAN); change_double(40, 90.001);
    change_double(48, INFINITY); change_double(48, -180.001);
    change_double(56, -1); change_double(56, INFINITY);
    fixture(p); put32(p + 8, 0); put32(p + 12, IDROID_LOCATION_GPS);
    putdouble(p + 40, -90); putdouble(p + 48, 180); putdouble(p + 56, 0);
    check(idroid_location_decode(p, sizeof(p), now, 7, &s) == 0);

    char directory[] = "/tmp/idroid-location-test-XXXXXX";
    check(mkdtemp(directory) != NULL);
    char path[256], linkpath[256], fifopath[256];
    snprintf(path, sizeof(path), "%s/fix", directory);
    snprintf(linkpath, sizeof(linkpath), "%s/link", directory);
    snprintf(fifopath, sizeof(fifopath), "%s/fifo", directory);
    check(idroid_location_read(path, now, 7, &s) == -1 && errno == ENOENT);
    save(path, original, sizeof(original));
    check(idroid_location_read(path, now, 7, &s) == 0 && s.latitude == 12.5);
    check(chmod(path, 0644) == 0);
    check(idroid_location_read(path, now, 7, &s) == -1 && errno == EACCES);
    check(chmod(path, 0600) == 0);
    check(symlink(path, linkpath) == 0);
    check(idroid_location_read(linkpath, now, 7, &s) == -1 && errno == ELOOP);
    check(unlink(linkpath) == 0);
    check(link(path, linkpath) == 0);
    check(idroid_location_read(path, now, 7, &s) == -1 && errno == EACCES);
    check(unlink(linkpath) == 0);
    check(mkfifo(fifopath, 0600) == 0);
    check(idroid_location_read(fifopath, now, 7, &s) == -1 && errno == EACCES);
    check(idroid_location_read(directory, now, 7, &s) == -1 && errno == EACCES);
    save(path, original, sizeof(original) - 1);
    check(idroid_location_read(path, now, 7, &s) == -1 && errno == EINVAL);
    unsigned char extra[IDROID_LOCATION_SIZE + 1]; memcpy(extra, original, sizeof(original)); extra[80] = 0;
    save(path, extra, sizeof(extra));
    check(idroid_location_read(path, now, 7, &s) == -1 && errno == EINVAL);
    check(unlink(path) == 0); check(unlink(fifopath) == 0); check(rmdir(directory) == 0);
    if (argc == 2) {
        // Java writes the identical fixture: validate both bytes and C interpretation.
        int fd = open(argv[1], O_RDONLY);
        check(fd >= 0); check(read(fd, p, sizeof(p)) == (ssize_t)sizeof(p)); check(close(fd) == 0);
        check(memcmp(p, original, sizeof(p)) == 0);
        check(idroid_location_decode(p, sizeof(p), now, 7, &s) == 0);
    }
    printf("location_snapshot_test: %u assertions passed%s\n", assertions, argc == 2 ? " (Java/C wire parity)" : "");
    return 0;
}
