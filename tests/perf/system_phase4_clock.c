// SPDX-License-Identifier: GPL-3.0-or-later
/* Clock-domain boundary for Android SurfaceFlinger actual-present timestamps.
 * Build with the Android NDK and run as adb shell; no privileges or mutations.
 */
#include <stdio.h>
#include <time.h>

int main(void) {
    struct timespec stamp;
    if (clock_gettime(CLOCK_MONOTONIC, &stamp) != 0) {
        perror("clock_gettime(CLOCK_MONOTONIC)");
        return 1;
    }
    printf("%lld\n", (long long)stamp.tv_sec * 1000000000LL + stamp.tv_nsec);
    return 0;
}
