<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Experimental foreground location snapshot

## Current main: two independent transports

The official `LocationLink.java` from main `8122616` is retained unchanged. It asks for
Android FINE/COARSE permission once, collects while the panel is started, and sends
48-byte IDLC records through `BatteryLink`. The official kernel sensor path and
`guest/location/idroid-location.m` relay those fixes through `CLSimulationManager` to
locationd. See `docs/architecture.md`. This merge does not validate that path on a device
and does not claim a direct GNSS hardware-provider implementation or verified Maps behavior.

The older collector is now separately named **`VirtualLocationLink`**. Despite its
historical name, it does not generate coordinates or inject Android mock GPS. It accepts
real Android callbacks, rejects mock fixes and writes the private **80-byte** `location-v1`
snapshot. `LocationSnapshot` and the C reader remain independently testable; **no guest
consumes this experimental snapshot**. It is not the official 48-byte battery protocol.

Settings → Connectivity and hardware → Experimental location snapshot controls only this
default-off collector. Disabling it clears its snapshot, but **does not disable the official
LocationLink**, whose permission/lifecycle behavior is preserved. Android grants are shared
by both collectors; granting permission in Settings may therefore also allow the official
bridge to collect on the next panel start. Denying/revoking Android location permission is
the Android-wide permission gate. No ACCESS_BACKGROUND_LOCATION or location service is added.

## Experimental snapshot: remaining guest interface

The original 0.7.1 investigation concerned a non-simulated provider and this private
snapshot, before the official bridge existed. Its missing-provider findings are historical
and are not a description of current main. Motion/orientation IOHID FastPath remains a
separate interface. No Apple provider ABI is inferred from the private snapshot format.
The new C reader is **iDroid's own cleanroom transport contract**, not an Apple ABI and not a
locationd plug-in. It intentionally has no daemon job, framework interposition, kernel device,
or automatic registration. A future end-to-end implementation needs all of:

1. Evidence for an actual real-location provider entry in the target firmware's locationd:
   matching/service contract, message/record shape, subscription and disconnect semantics,
   accuracy/timestamp provenance, required entitlements, and error behavior. Preserve iOS's own
   per-application location authorization instead of broadcasting fixes to unauthorized apps.
2. An app-UID-checked transport with an explicit active foreground session/revocation signal;
   a verified guest path or socket cannot be inferred from the snapshot filename. All guest
   children share the Android app's UID; owner-only storage is **not** per-guest-app authorization.
3. Independently authenticated Android elapsedRealtimeNanos / Linux CLOCK_BOOTTIME and Android
   BOOT_COUNT inputs for the reader. Darwin uptime, mach_absolute_time, CFAbsoluteTime, a guessed
   clock conversion, or values copied from the record itself are not acceptable freshness checks.
4. On an explicitly authorized test device, a CoreLocation client test showing genuine Android
   fixes reach an authorized iOS app with retained accuracy, time, coarse precision, and provenance;
   denial/revocation, background, provider-disable, sleep, restart and stale-fix tests must also pass.
   Then test Maps. No device operation has been performed for this change.

## Android integration contract

Create one collector per panel Activity in onCreate, and close it in onDestroy. The constructor
accepts only an Activity context and canonical storage under that app's files directory. The
selected device's Kernel.home directory is appropriate for phone and iPad; do not construct the
collector in BackgroundService or SettingsActivity. Main-thread lifecycle calls are required.

```java
location = new VirtualLocationLink(this, Kernel.home(this));
// In onResume, only for the selected supported iOS device and outside PiP:
location.onActivityResumed(this); // Optional explicit notification; idempotent.
location.start(prefs.getBoolean("location-enabled", false));
// In onPause (also when entering PiP, disabling opt-in or stopping the panel):
location.stop();
// In onDestroy:
location.close();
```

The existing FINE/COARSE manifest permissions are shared with the official bridge. The
experimental collector is **default-off** and requires a user-initiated Settings opt-in.
Settings requests FINE and COARSE together and accepts coarse-only permission; approval
alone does not opt in to this snapshot. Its Settings request never retries denial itself.
The official bridge still asks once at panel launch, independently of this experimental
preference. Recheck the preference on resume; disabling it stops only the experimental
collector. The preserved preference is:

```text
SharedPreferences: hardware-bridges
Boolean key: location-enabled (default false)
Settings permission request code: 7303 (owned by the UI integrator)
```

The collector independently observes its exact Activity through Application lifecycle callbacks:
paused/stopped/destroyed activities cannot continue recording. Calling start before the resume
callback only arms the opted-in request. Explicit resume notification plus the subsequent system
callback is idempotent. PiP is not considered location foreground. Close unregisters the observer.

Only enabled GPS (with FINE) and network (FINE or COARSE) providers are subscribed, at a requested
minimum one-second interval. There is no passive provider or last-known-location query; callback
samples still must be younger than 15 seconds. No permission, disabled providers, unavailable
boot count, invalid/missing timestamps or accuracy, mock locations, and invalid coordinates all
fail closed. Coarse data is not relabeled precise. Coordinates, timestamps and accuracy come from
Android; altitude/speed/bearing are not invented. No coordinate appears in logs or status strings.

Permission is checked before registration, on every fix, and at each foreground watchdog tick.
A fine-to-coarse change clears the old GPS fix and recreates subscriptions. Each start has a new
listener; queued callbacks from an earlier listener cannot recreate a file after pause, stop or
close. The watchdog clears expired samples and detects provider/permission changes. A slower
provider cannot replace a newer sample with an older valid one.

Public package-local API:

```java
VirtualLocationLink(Context activity, File privateHome)
static boolean VirtualLocationLink.hasPermission(Context context)
void VirtualLocationLink.start(boolean userEnabled)
void VirtualLocationLink.stop()
void VirtualLocationLink.close()
synchronized VirtualLocationLink.Status VirtualLocationLink.status()
```

Status values:

```text
DISABLED, FOREGROUND_REQUIRED, PERMISSION_REQUIRED, CLOCK_UNAVAILABLE,
PROVIDERS_DISABLED, WAITING_FOR_FIX, HOST_FIX_READY, MOCK_REJECTED,
INVALID_FIX, STORAGE_ERROR, STOPPED, CLOSED
```

HOST_FIX_READY means only that a validated host sample was published. It must not be displayed
as "Maps fixed", "iOS GPS enabled" or an iOS location service success. No experimental guest status is
known. The watchdog removes an expired file on its next tick (up to one second later); consumers
must enforce the exact TTL themselves rather than trusting file existence or a cached UI status.

## Private, bounded snapshot format

One current snapshot, replaced atomically with Android AtomicFile; no location history. The
new write's descriptor is explicitly chmod 0600 before writing; data is synced and the published
bytes are read back to detect silent AtomicFile rename failures. Pause/stop/close and new sessions
delete current and temporary data. If the process is killed or Android cannot remove the file,
the reader still rejects it at expiry or on boot-count mismatch. A storage failure deletes rather
than preserves an old success. File existence is never evidence of guest delivery.

```text
Filename: <selected app-private home>/location-v1
Length: exactly 80 bytes, little-endian; double fields are IEEE-754 binary64.
Offset  Bytes  Value
0       4      ASCII IDLC
4       2      Version = 1
6       2      Record length = 80
8       4      Flags: bit 0 = Android coarse permission; all other bits rejected
12      4      Provider: 1 = GPS, 2 = network (coarse GPS rejected)
16      8      Capture time, Android elapsedRealtimeNanos
24      8      Android sample getElapsedRealtimeNanos
32      8      Android sample getTime, Unix milliseconds
40      8      Latitude degrees [-90, 90]
48      8      Longitude degrees [-180, 180]
56      8      Android horizontal accuracy, meters, finite and nonnegative
64      8      Expiry = sample elapsed nanos + 15 seconds, overflow rejected
72      8      Android Settings.Global.BOOT_COUNT, nonnegative signed int64
```

The sample's clock must be positive and no later than capture. Capture must precede expiry.
A consumer requires capture <= independently verified now < expiry and matching independently
verified boot count. Receipt of an old callback never extends its TTL. NaN/infinity, unknown
versions/flags/providers, truncated/overlong records and timestamp overflow are rejected.

The C API returns 0 on successful decoding/read and -1 with errno otherwise; every failure clears
the output structure, preventing accidental reuse of a previous successful location.

```text
EINVAL  malformed/unsupported record, invalid numbers, size or null arguments
ESTALE  expired/future capture, independently checked boot count mismatch/unknown boot
ENOENT  no current private snapshot (normal when not collecting)
EACCES  not a same-UID, owner-only, single-link regular file
ELOOP   final path is a symlink (open with O_NOFOLLOW)
Other   underlying filesystem error, e.g. EIO
```

O_NONBLOCK prevents an unexpected FIFO from hanging the reader; fstat rejects it. The file reader
also refuses group/world permissions, directories, devices and hardlinks. It rechecks for trailing
data after a size-checked read. Callers must not retain a successful snapshot beyond its expiry or
foreground revocation. There is no caller of this snapshot reader connected to locationd; the official bridge is separate.

## Reproducible offline tests and limits

Commands below run entirely on the development host, without adb or a phone. Use JDK 17 to
compile with Java release 8, matching the APK build. Output directories are task-specific.

```powershell
$root='\\wsl.localhost\Ubuntu-24.04\home\wymk\idroid\repo'
& 'D:\software\miniconda3\python.exe' "$root\tests\java\location\run-tests.py" `
  --javac 'D:\software\Java\jdk-17.0.8\bin\javac.exe' --java 'D:\software\Java\jdk-17.0.8\bin\java.exe' `
  --work-dir "$root\build\v08-android-merge-check"
# LocationSnapshotTest: 43 assertions; LocationLinkTest: 35 assertions.
# The legacy LocationLinkTest filename now tests VirtualLocationLink, not the official bridge.
# Collector tests use generated API doubles, NOT real Android hardware/lifecycle timing.

$out="$root\build\v08-android-merge-check\java"
New-Item -ItemType Directory -Force $out | Out-Null
& 'D:\software\Java\jdk-17.0.8\bin\javac.exe' --release 8 -d $out `
  "$root\app\src\dev\idroid\panel\LocationSnapshot.java" "$root\tests\java\location\LocationSnapshotTest.java"
& 'D:\software\Java\jdk-17.0.8\bin\java.exe' -cp $out dev.idroid.panel.LocationSnapshotTest `
  "$root\build\v08-android-merge-check\java-fixture.bin"

$jar='\\wsl.localhost\Ubuntu-24.04\home\wymk\idroid\repo\build\android-sdk\platforms\android-36\android.jar'
$out="$root\build\v08-android-merge-check\android"
New-Item -ItemType Directory -Force $out | Out-Null
& 'D:\software\Java\jdk-17.0.8\bin\javac.exe' --release 8 -Xlint:all -cp $jar -d $out `
  "$root\app\src\dev\idroid\panel\LocationSnapshot.java" "$root\app\src\dev\idroid\panel\VirtualLocationLink.java"
# Compiles against Android 36; two expected deprecated compatibility-API warnings.
```

```sh
cd /home/wymk/idroid/repo
mkdir -p build/v08-android-merge-check/c
cc -std=c11 -O2 -Wall -Wextra -Werror -pedantic \
  guest/location/location_snapshot.c guest/location/location_snapshot_test.c -lm \
  -o build/v08-android-merge-check/c/location_snapshot_test
build/v08-android-merge-check/c/location_snapshot_test build/v08-android-merge-check/java-fixture.bin
# Historical result: 112 assertions including Java/C byte-for-byte wire parity; not rerun in this Android merge.
cc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
  -fno-omit-frame-pointer guest/location/location_snapshot.c guest/location/location_snapshot_test.c \
  -lm -o build/v08-android-merge-check/c/location_snapshot_sanitized
build/v08-android-merge-check/c/location_snapshot_sanitized build/v08-android-merge-check/java-fixture.bin
# Historical result: 112 assertions passed with ASan/UBSan; not rerun in this Android merge.
```

Tests include strict serialization, mock/future/stale/overflow rejection, boot replay, coarse
provenance, permission revocation, fine-to-coarse downgrade, old-listener isolation, pause without
an explicit stop, PiP, provider re-enable, missing boot count, registration SecurityException,
close/destroy with queued callbacks, idempotent resume, exact-TTL status, silent publication failure,
default-off state, and private directory enforcement. C tests
cover owner-only modes, symlink/hardlink/FIFO/directory rejection, size errors, output clearing and
Java/C format parity. Coordinates in test fixtures are **synthetic offline test data only** and
are never loaded by the production collector.

Historical pre-merge evidence: the C code was built/tested on x86_64 Linux, not signed/built with an arm64e iOS SDK. JVM
doubles do not verify Android LocationManager hardware, AtomicFile mode enforcement or actual
OS lifecycle callback ordering. Android API compilation is not an APK/device test. Neither these
tests nor the private file demonstrate locationd consumption or a working Maps location.

## Android merge verification

During this main merge, JDK 17 `--release 8` passed **43 LocationSnapshotTest assertions**
and **35 legacy LocationLinkTest assertions** against VirtualLocationLink API doubles.
`tests/java/location/test_merge_contract.py` passed **6 offline source/manifest contracts**,
including the fixed official LocationLink SHA-256 and independent default-off snapshot hooks.
LocationSnapshot and VirtualLocationLink compile against Android 36 with two expected
deprecated compatibility-API warnings. These are not Android runtime or device tests.

The official LocationLink bytes match 8122616; 12 protected Android sources (including
BatteryLink, MotionSensors, PanelView, PanelLink, Gpu, Kernel, MacControls and InputTrace)
match the perf-integrated main 1037958 byte-for-byte. LocationSnapshot and both Bluetooth
helpers match the v0.8 donor 9a9de06. The root integrator performs the full resources/Java/D8
checks separately. No C/guest SDK build, device operation, background-location test or
Maps end-to-end verification was performed in this Android merge task.
