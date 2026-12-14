<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Explicit simulated GPS backend

## Implemented boundary

`guest/location/virtual_gps.c` is a functional, clean-room, caller-driven **simulated**
GPS backend: fixed coordinates or a bounded trajectory, simulation-clock advancement,
state changes, inspectable samples and actual checksummed GPGGA/GPRMC packets. It
does not require a phone, a radio, Apple code, an SDK, an Android permission or a service.

It is **not connected to locationd, CoreLocation, or Maps**. There is no verified iOS
hardware-provider ABI in this change. It neither claims a Maps fix nor substitutes
simulation for the separate real-location collector/80-byte snapshot. No code calls
Android global mock-location APIs, changes Android's location settings, reads an actual
position, guesses private Mach/XPC messages, registers a fake daemon or alters TCC.
An explicit user-facing integration selecting this backend is still separate work.

The production backend contains **no preset coordinates, fixture loader, automatic
clock selection or automatic enablement**. Coordinates in the tests are offline,
synthetic fixtures only. A frontend must plainly label this mode “Simulated GPS”,
require the user's opt-in and chosen coordinates/trajectory, and stop it on disable.
Do not label simulated output as a real satellite or Android position.

## Native adapter API

Include `guest/location/virtual_gps.h`, compile/link the C source and `-lm`. The header
is C++ compatible. Native structs are an iDroid-owned in-process API, **not** a binary
wire layout, Apple ABI, persisted record, real-location snapshot or authorization token.

1. Allocate one context and call `virtual_gps_init` **once** on fresh storage. It starts
   `STOPPED`, with no coordinates or UTC. Do not reinitialize/copy a live context;
   use `virtual_gps_reset` to clear it without reusing its session generation.
2. Pass the user's explicit enablement to `virtual_gps_start_fixed` or
   `virtual_gps_start_trajectory`, with user-selected coordinates and UTC milliseconds.
   Successful start returns a new nonzero session (`session_out` may be NULL).
   Passing `false` immediately clears/stops the prior session, invalidates old tokens,
   returns `VIRTUAL_GPS_DISABLED`, and selects no replacement coordinates.
3. Advance only with `virtual_gps_advance(gps, session, delta_ms)`. There is no internal
   wall-clock read, timer thread or background callback. UTC = explicit start + elapsed.
   Zero steps are idempotent. Unsigned overflow or a date after 2099 is rejected without
   changing the current clock/sample. Consumers must not interpret stalled simulation
   time as a fresh real-world measurement or navigation clock.
4. `virtual_gps_read` gives `session`, `source=VIRTUAL_GPS_SOURCE_SIMULATED`, `state`,
   `has_utc`, `utc_ms`, `elapsed_ms` and simulated coordinate/altitude/speed/course.
   `virtual_gps_nmea` reads the **current** session and returns separate NUL-terminated
   GGA/RMC strings, exact lengths including CRLF, and source/state/session metadata.
   Do not serialize the structs themselves. Write each ASCII string using its length.
5. `virtual_gps_set_available(..., false)` models loss of the simulated fix: state becomes
   `UNAVAILABLE`, UTC continues to advance, but sample coordinates and all numeric fix
   fields are zeroed and NMEA fix fields are empty. Those zeros are **not a valid fix**.
   Availability `true` resumes at the current trajectory time, not a cached old sample.
6. `virtual_gps_stop(gps, session)` and `virtual_gps_reset(gps)` clear coordinates, UTC,
   trajectory and availability to `STOPPED`, and rotate the session. Reset works while
   stopped as well. Query `virtual_gps_session` to inspect the new stopped generation;
   it cannot be made valid without another explicit start.

All session-bound operations reject queued old tokens with `VIRTUAL_GPS_STALE`.
Read/NMEA failures clear the entire output. Session exhaustion never wraps or revives
old fixes: the context becomes stopped and cannot start again. Tokens are scoped to
one initialized instance, not identities/capabilities or cross-process authentication.
One serial owner is required; synchronize concurrent callers externally. A downstream
adapter must recheck its session immediately before delivery, clear queued packets on
stop/reset/start/disconnect and never deliver a previously cached packet after revocation.
The backend cannot recall a packet already copied into an external queue.

Result codes are explicit, not `errno`: `OK=0`, `INVALID=-1`, `DISABLED=-2`, `STALE=-3`,
`OVERFLOW=-4`, `BAD_STATE=-5`. Invalid enabled-start inputs leave the prior session
unchanged. `advance`/`set_available` while stopped return `BAD_STATE`. Null contexts,
null required inputs/outputs and zero-initialized-but-not-initialized storage are rejected.
The optional `session_out` is cleared on start failure. Never mutate private context fields.

## Coordinates, clock and trajectory semantics

- All five fields must be finite: latitude [-90,90], longitude [-180,180], user-defined
  mean-sea-level altitude [-10000,100000] meters, speed [0,1000] m/s, course [0,360)
  clockwise from north. NaN, infinity, out-of-range numbers and 360-degree course fail.
- UTC is Unix/POSIX milliseconds from 2000-01-01 through 2099-12-31T23:59:59.999Z.
  This deliberate range removes the two-digit NMEA year ambiguity. Leap days work;
  POSIX does not represent UTC leap seconds. No timezone conversion, GNSS week number,
  hardware UTC synchronization or Android BOOTTIME freshness is claimed.
- Fixed mode holds the supplied values until stop; it is a one-point trajectory.
- Trajectories copy 1–64 points. First offset must be zero; subsequent offsets strictly
  increase and fit within the supported UTC range. There is no caller-buffer lifetime
  dependency, loop or unbounded allocation.
- Latitude, altitude and the **explicitly supplied** speed interpolate linearly in time.
  Longitude and course interpolate the shortest angular arc, including dateline/north
  wrap. A 180-degree tie follows the sign of the supplied difference. Endpoints are exact;
  after the last point, all fields hold the last value while time continues advancing.
  This is not geodesic navigation or a kinematically consistent physical model; speed
  and course are not inferred from displacement and may intentionally be test values.

## NMEA output contract

Clean-room encoding follows public sentence descriptions in
[GPSD NMEA Revealed](https://gpsd.gitlab.io/gpsd/NMEA.html), not copied implementation.
The output is a bounded NMEA-0183-style GGA/RMC subset with the NMEA 2.3 mode field:

- ASCII `$body*HH\r\n`, uppercase two-digit XOR of every body byte including commas;
  maximum 82 bytes including `$` and CRLF, with a separate trailing NUL for C callers.
- Latitude `ddmm.mmmm`, longitude `dddmm.mmmm`, N/S/E/W hemisphere fields. Rounding
  the whole angle before splitting handles minute carry, poles and ±180. Rounded zero
  uses N/E; negative zero never produces `-0` or spurious S/W.
- UTC `hhmmss.sss`, date `ddmmyy`. Altitude has one decimal meter; RMC speed has two
  decimal knots (m/s × 3600/1852); course has one decimal degree with 360.0 rounded to 0.0.
  Decimal formatting is locale independent, including UTC and negative altitude.
- A valid **simulation** uses GGA quality **8** and RMC mode **S**. Per the mode-field
  convention, RMC warning status is **V**, not A: simulator mode is not an autonomous
  real-world navigation fix. The native `VALID` state means that a simulated sample is
  available; it does not override that NMEA warning or imply a real GPS fix.
- Unavailable/stopped output uses GGA quality 0, RMC V/mode N and **empty** coordinate,
  altitude, speed and course fields, never stale or zero “valid” coordinates. UTC/date
  remain present only when the simulation has a clock (`UNAVAILABLE`, not stopped/reset).
- Satellites, HDOP, geoid separation, differential correction and magnetic variation
  are empty, not invented measurements. No GSA/GSV, satellite RF, dilution-of-precision,
  accuracy estimate, NMEA input parser, serial device or physical PPS is implemented.

Example output from one **offline synthetic test fixture**, not a production preset:

```text
$GPGGA,123519.123,4807.0380,N,01131.0000,E,8,,,545.4,M,,M,,*6A\r\n
$GPRMC,123519.123,V,4807.0380,N,01131.0000,E,19.44,84.4,020124,,,S*51\r\n
```

## Consumer boundary / unsupported assumptions

A cooperating iDroid app or a verified NMEA consumer can use this API today. A consumer
must intentionally accept simulated quality/mode, retain the source metadata and preserve
its own normal authorization policy. A real-only consumer is expected to reject this stream;
do not “fix” that by changing quality to 1, mode to A, removing simulation metadata or lying
about origin. NMEA alone cannot carry the native lifecycle session; an adapter must carry
the metadata out-of-band if it queues/transports packets.

No locationd registration, XPC payload, IOKit selector, plug-in loading entry, entitlement
or signed arm64e guest linkage has been validated. A service named
`com.apple.locationd.simulation` is not evidence of its request schema or permitted callers.
Do not use an unknown private simulation SPI, bypass TCC/signature checks, turn a public
CoreLocation client callback into a fake provider, or infer Maps support from an NMEA test.
Android NDK object compilation below is portability evidence, not an iOS SDK/ABI test.

## Reproducible offline verification

Run in the **new v0.7.1 fix worktree**, without adb or hardware:

```sh
cd /home/wymk/idroid/fix-connectivity-v071
mkdir -p build/virtual-gps-tests
cc -std=c11 -O2 -Wall -Wextra -Werror -pedantic \
  guest/location/virtual_gps.c tests/host/virtual_gps_test.c -lm \
  -o build/virtual-gps-tests/virtual_gps_test
build/virtual-gps-tests/virtual_gps_test

cc -std=c11 -O1 -g -Wall -Wextra -Werror -pedantic \
  -fsanitize=address,undefined -fno-omit-frame-pointer \
  guest/location/virtual_gps.c tests/host/virtual_gps_test.c -lm \
  -o build/virtual-gps-tests/virtual_gps_sanitized
ASAN_OPTIONS=detect_leaks=1 build/virtual-gps-tests/virtual_gps_sanitized

# Android/API-29 portability build only, NOT an iOS SDK or device execution.
NDK=/home/wymk/.cache/idroid-offline-toolchains/android-ndk-r29
CLANG=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android29-clang
"$CLANG" -std=c11 -O2 -Wall -Wextra -Werror -pedantic \
  -c guest/location/virtual_gps.c -o build/virtual-gps-tests/virtual_gps_android.o
"$CLANG" -std=c11 -O2 -Wall -Wextra -Werror -pedantic \
  guest/location/virtual_gps.c tests/host/virtual_gps_test.c -lm \
  -o build/virtual-gps-tests/virtual_gps_test_android
file build/virtual-gps-tests/virtual_gps_android.o build/virtual-gps-tests/virtual_gps_test_android
```

Both host runs pass **9,375 assertions** including byte-for-byte golden GGA/RMC,
independent checksum/framing/field parsing, blank unavailable fields, poles/dateline,
minute/heading/negative-zero rounding, altitude/speed bounds, leap-day/year/date limits,
clock overflow, copied trajectory input, shortest-arc progression, endpoint hold,
64-point bounds, malformed/nonfinite input, opt-in revocation and 100 session lifecycles.
The C API header also compiles/links with C++20 against the C object. NDK r29 clang
compiles the backend to an ARM aarch64 ELF relocatable and links the tests as an ARM
aarch64 Android PIE (interpreter /system/bin/linker64); the Android executable has
NOT been run. A true iOS consumer may reject RMC V/mode S; accepting a simulated
sample requires an explicitly verified simulation-aware consumer. These results do
not prove Android hardware, an APK/UI integration, signed iOS loading, locationd
consumption or Maps behavior.
