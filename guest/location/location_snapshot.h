// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef IDROID_LOCATION_SNAPSHOT_H
#define IDROID_LOCATION_SNAPSHOT_H

#include <stddef.h>
#include <stdint.h>

/* iDroid's own transport contract; NOT an Apple ABI, CoreLocation shim or locationd plugin. */
#define IDROID_LOCATION_SIZE 80u
#define IDROID_LOCATION_TTL_NS (UINT64_C(15) * UINT64_C(1000000000))
#define IDROID_LOCATION_COARSE 1u
#define IDROID_LOCATION_GPS 1u
#define IDROID_LOCATION_NETWORK 2u

struct idroid_location_snapshot {
    uint32_t provider, flags;
    uint64_t captured_elapsed_ns, sample_elapsed_ns, unix_ms, expires_elapsed_ns;
    int64_t boot_count;
    double latitude, longitude, accuracy_meters;
};

/* Caller MUST supply independently verified Android/Linux CLOCK_BOOTTIME time and Android
 * BOOT_COUNT, not Darwin uptime/CFAbsoluteTime or values copied from the untrusted record.
 * There is currently no integrated guest adapter providing these or feeding locationd.
 * Returns 0, or -1 with errno EINVAL (malformed), ESTALE (expired/wrong boot). On error,
 * clears *out so a caller cannot accidentally use its previous successful location. */
int idroid_location_decode(const void *bytes, size_t size, uint64_t now_elapsed_ns,
        int64_t expected_boot_count, struct idroid_location_snapshot *out);

/* Reads only an exact-size, owner-only regular file owned by this process's UID. No symlink,
 * directory, device, FIFO or group/world-readable file is accepted. No path is exported or
 * automatically registered: a future verified guest bridge must provide its private path.
 * In addition to decode errors, returns -1 with filesystem errno (ENOENT = no current fix;
 * EACCES = not private). This is a transport reader, never a simulated GPS provider. */
int idroid_location_read(const char *private_path, uint64_t now_elapsed_ns,
        int64_t expected_boot_count, struct idroid_location_snapshot *out);

#endif
