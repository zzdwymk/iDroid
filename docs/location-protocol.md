<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Experimental snapshot: historical guest protocol research and gates

## Current merge boundary

Official main now includes the separate 48-byte `LocationLink` → `BatteryLink` → kernel
sensors → `idroid-location` route, using `CLSimulationManager` for locationd. It is
preserved; this task does not verify its device/Maps behavior. The older 80-byte snapshot
collector is renamed `VirtualLocationLink`, remains default-off, and has no integrated
guest consumer. Its Settings switch does not control the official bridge. See
`location-bridge.md` for the distinction.

## Historical 0.7.1 investigation (not current main status)

**The experimental 80-byte snapshot does not deliver a location to locationd, CoreLocation, or Maps.**
The Android collector and C snapshot reader are useful, separately testable upstream
components. They are not a GPS device, a locationd provider, or proof that Maps works.
There is no verified upstream-provider ABI in the available evidence.

The shortest defensible next step is a **cooperating, first-party guest test app** with
normal CoreLocation authorization and an explicitly named iDroid sample callback. That
can prove real Android data reaches one authorized guest consumer. It cannot fix the
unmodified Maps app. A real locationd provider, if the firmware supports a suitable
interface, is the preferred eventual Maps path because locationd remains responsible
for per-app authorization and precision reduction. Neither path is implemented here.

This investigation changed only this document. It performed no device operations,
firmware modification, library injection, Apple-source copying, or guest ABI build.

## What was actually inspected

The local reference work directory contains only GPU source dependencies. There is no
local firmware root/shared cache or Apple SDK. The lead confirmed that the firmware is
on an offline device. Binary inspection below is limited to already-saved diagnostics;
it is not a live daemon trace. Job availability does not establish current process
liveness, working hardware, or successful client callbacks.

Historical source evidence, with line numbers at the time of the original investigation
(before official main added its independent simulated-location route):

```text
E1  app/src/dev/idroid/panel/VirtualLocationLink.java (formerly LocationLink):149-168,224-268
    Host BOOT_COUNT read independently from Settings.Global; GPS/network callback
    validation, mock rejection, original sample time/accuracy, private publication.
E2  guest/location/location_snapshot.h:8-36
    Explicitly iDroid-owned 80-byte wire contract; caller must supply independently
    verified CLOCK_BOOTTIME and BOOT_COUNT. No integrated guest adapter.
E3  guest/location/location_snapshot.c:32-69,72-105
    Exact-format, TTL, boot, finite-value and private-file validation.
E4  kernel/commpage.cpp:42-43,83-88,134-144
    Guest absolute time uses CNTVCT minus an ikernel-start counter plus a 24 MHz
    offset. The commpage declares no continuous hardware clock and sets
    continuous == absolute. It is not Android elapsedRealtimeNanos.
E5  kernel/mach.cpp:225-237
    Guest timebase/wait traps use that commpage clock, not CLOCK_BOOTTIME.
E6  tools/fwprep/registry.go:615-727
    iDroid OSSerializeBinary format and motion HID service construction.
E7  kernel/iokit.cpp:1112-1115
    Existing locationd FastPath client is device motion, not latitude/longitude.
E8  tools/fwprep/launchd.go:263-266,305-312
    locationd was reenabled for motion/orientation. Enabling it is not GPS plumbing.
E9  kernel/proc.cpp:224-241,338-404,745-765
    Guest environment forwarding, image tracking, dyld launch and container state.
    These are not proof that DYLD_INSERT_LIBRARIES is accepted by this firmware.
E10 docs/building.md:6-12; AGENTS.md:129-133
    Apple SDK requirement; actual launchd job cache; ad hoc signing requirement.
```

Saved inputs were read with Python, not modified. The launchd input was decoded with
plistlib. The registry was decoded completely using the repository's own
OSSerializeBinary tags; all 284,296 bytes were consumed and 372 nodes traversed.

```text
Diagnostics directory: D:\study\code\iDroid\network-diagnostics-20261214
Input                       Bytes    SHA-256
launchd-current.plist        1113387  24a84a6c81dfd5639929d9e74776fc2cc62bf424895712b46c88dada1dfce6db
disabled-current.plist          8157  7662adc68235051542a870f4d81875563573c208e3009436c1ff742d01701f99
registry-before.bin           284296  c6d6e57ede1cb68b26ccbe85b29a0ea367ae823b89a33e267a25ee8b5df83b07
```

The saved cache contains the locationd job at the following program, with no job-level
Disabled=true and no disabled override. It advertises 17 Mach services, including the
following names. Names alone establish neither MIG nor XPC payload schemas.

```text
locationd program: /usr/libexec/locationd
Observed Mach services of interest:
  com.apple.locationd.registration
  com.apple.locationd.spi
  com.apple.locationd.synchronous
  com.apple.locationd.simulation
  com.apple.locationd.diagnostic
geod program: /System/Library/PrivateFrameworks/GeoServices.framework/geod
  com.apple.geod
  com.apple.geod.cachedelete
  com.apple.private.alloy.geoservices-idswake
```

The geod job also has no disabling flag or override. Its presence does not establish a
GPS input; reverse-geocoding/map-service availability is a different dependency.
**For a future non-simulated hardware provider, do not treat this service name as a
verified provider ABI.** Official main now uses its independent CLSimulationManager route;
that is distinct from proving a direct hardware-provider attachment.

The saved registry has eight IOHIDEventDriver services: touchscreen, buttons, accel,
gyro, compass, devicemotion, orientation, and ringer. Device motion uses page/usage
0xFF0C/0x05; orientation uses 0x20/0x8A. No node name or class contains GPS, GNSS, or
location. A device-tree product property named gps-capable contains little-endian 1;
this capability advertisement is not a GPS service or receiver. This narrow finding
does not exclude an unobserved provider inside the real locationd binary.

## Public client API is not a provider protocol

Apple's [location programming guide](https://developer.apple.com/library/archive/documentation/UserExperience/Conceptual/LocationAwarenessPG/CoreLocation/CoreLocation.html)
documents the client flow: link CoreLocation, create CLLocationManager, assign a
delegate, start/stop updating, and receive locationManager:didUpdateLocations: or
locationManager:didFailWithError:. Its authorization request requires a usage
explanation in the app's Info.plist. These are **consumer** operations. Constructing a
CLLocation object or calling a delegate yourself does not register a hardware provider,
feed locationd, or make another app receive that sample.

Current Apple documentation for
[locationManagerDidChangeAuthorization:](https://developer.apple.com/documentation/corelocation/cllocationmanagerdelegate/locationmanagerdidchangeauthorization(_:))
was also retrieved through its official documentation JSON endpoint. It explicitly
requires inspecting the manager's authorizationStatus and accuracyAuthorization when
authorization changes. The
[accuracyAuthorization documentation](https://developer.apple.com/documentation/corelocation/cllocationmanager/accuracyauthorization)
says reduced accuracy is a permission limitation; desiredAccuracy cannot upgrade it.
These are documented public API names, not copied implementation or private ABI.

### Minimal cooperating-app adapter

1. Build a small normal guest app using legitimate SDK headers and frameworks. Give it
   its own bundle identity and NSLocationWhenInUseUsageDescription. A user action starts
   the test and requests When In Use permission if needed. Do not request Always access.
2. Keep an **unmodified** CLLocationManager for authorization, service-enabled status,
   normal start/stop behavior and authorization callbacks. Never override
   authorizationStatus, accuracyAuthorization or locationServicesEnabled, or edit the
   iOS location privacy database. Unknown/denied/restricted states are closed gates.
3. A separately named clean-room IDroidLocationClient uses the verified transport only
   while both the Android panel and this guest app are foreground and authorized.
   Report real data to an iDroid-owned callback/sample type, with Android GPS/network,
   coarse flag, actual coordinate/accuracy/time and explicit bridge provenance. Do not
   label this callback as an original locationd/CoreLocation event. Do not invent
   altitude, speed or bearing absent from the snapshot.
4. Full iOS accuracy permission does not make an Android coarse fix precise. If iOS
   grants reduced accuracy, **fail closed in the initial adapter** until a verified
   implementation can enforce iOS's required precision reduction. Merely increasing
   horizontalAccuracy while retaining a precise coordinate is not privacy reduction;
   Android coarse mode alone is not proof of equivalent iOS reduced-accuracy semantics.
5. Recheck gates before every delivery, cancel subscriptions on authorization changes,
   stop/background/transport disconnect, clear cached samples, and invalidate queued
   callbacks with a session generation. Do not wait for the 15-second TTL to implement
   revocation. Keep the original sample time; wall clock is presentation, not freshness.
6. Do not let other guest apps read the raw transport. All guest processes share the
   Android UID: mode 0600 and SO_PEERCRED UID checks are not per-guest authorization.
   Restrict the bridge endpoint to a verified first-party image/identity and establish
   the iOS authorization gate before exposure. An arbitrary caller-provided bundle ID,
   basename, authorization Boolean or environment variable is not trusted identity.
   A broker checking its *own* CLLocationManager cannot authorize Maps or another app.

This route establishes only a cooperating-app consumer. It does not intercept Maps,
replace CLLocationManager's location getter, broadcast fixes, or synthesize success
from an unauthorized/failing system API. If original iOS authorization cannot be
observed reliably, even this test adapter must refuse delivery.

### Eventual locationd provider: evidence required first

Preserve the real daemon and normal clients. Before implementing a provider, obtain
behavioral evidence from the target firmware, within the user's authorized test scope:

- Whether there is a real hardware-provider attachment path at all: service matching,
  plug-in loading, executable/dylib entry, IOKit client, Mach registration, or XPC.
- Which endpoint is used for public client registration versus upstream measurements.
  The registration/spi names above do not answer this distinction.
- For an observed MIG exchange: actual message IDs, sizes, descriptors/port rights,
  reply/callback ports, NDR/layout and errors. For XPC: actual methods/keys, permitted
  serialization classes, subscription/cancellation and invalidation semantics.
- Provider sample units, timestamp clock, coordinate/accuracy validity, provenance,
  supported optional fields, disconnect/reconnect and ordering semantics.
- Real entitlement/audit-token checks and which identity may attach. Do not add guessed
  private entitlements, make a denied attachment succeed, or bypass iOS authorization.
- A normal CoreLocation client receiving the daemon's real authorized callback, with
  denial, revocation, precision and foreground tests. Only then test Maps separately.

No message number, Apple struct layout, private selector, plug-in symbol, provider
entitlement, or successful daemon attachment was established here. There is consequently
no justified provider binary to build from the saved plists/registry alone.

## Concrete transport-clock repair, independent of Apple SPI

The existing 80-byte snapshot already includes Android boot count and elapsed times;
its C reader requires *independent* expected values. Passing fields from that same
record back into the reader defeats replay validation. Darwin uptime, process-relative
commpage time, wall time or a guessed offset is not a substitute (E2-E5).

An implementable **new iDroid-owned interface**, not an existing Apple ABI, should be:

1. A host-control channel created/owned by the Android panel gives ikernel independently
   read Settings.Global.BOOT_COUNT, active foreground/opt-in state and a fresh session
   generation. Unknown boot count disables the channel. Pin host identity/capability;
   a same-UID socket credential alone cannot distinguish the Android parent from guests.
   Keep control capabilities out of guest environment/inherited guest descriptors.
2. ikernel samples Linux CLOCK_BOOTTIME natively **at each guest read/validation**, and
   supplies this time plus the trusted boot count and live-session state through a
   versioned, bounded private ioctl or request/reply interface. Use an iDroid-specific
   namespace and document its fields; do not repurpose a Darwin clock ID or invent a
   locationd MIG request. Restrict raw location access to the authorized bridge path.
3. Decode the unchanged v1 record with that independent now/count. The invariant is
   capture <= now < sample + 15 seconds and exact boot equality. Revalidate before
   dispatch, not only when opening a file. The wall-clock timestamp never extends TTL.
4. Pause/stop/permission loss ends the host session and clears data; channel EOF or
   heartbeat timeout fails closed. Bind each consumer subscription to the session
   generation so an old file/queued callback cannot revive an ended session. Existing
   v1 has no generation field: independently record the current session's BOOTTIME
   start, reject capture times before that start, and invalidate all pending deliveries
   when its live control-channel generation changes. The host must publish only from
   the current listener. File existence alone cannot establish session membership.
5. On suspend/resume, compare a Java elapsedRealtimeNanos bracket against a native
   CLOCK_BOOTTIME query on the actual Android host. Test expiry across sleep, app/kernel
   restart, boot-count mismatch, disconnected channel and unavailable BOOT_COUNT.
   Do not infer clock parity from x86 host-only tests.

This closes a transport dependency only; it does not supply a locationd protocol or
per-app authorization by itself. It requires a separate scoped kernel/host integration
change and tests. No such change is hidden in this documentation task.

## SDK, loading and minimum end-to-end acceptance

A valid guest client needs a legitimately obtained iOS SDK/sysroot, its public
CoreLocation/Foundation (and UIKit for a foreground app) headers/link stubs, a compatible
Objective-C runtime/toolchain, arm64e ABI handling, and proper ad hoc signing/staging.
NDK clang 21 plus ld64.lld is not an Apple SDK. A successful compile against handwritten
Apple headers is not ABI, authorization, loading or callback verification.

The existing loader forwards selected environment strings and starts the firmware's
dyld (E9). That permits investigating loading later; it does **not** prove that this
dyld honors DYLD_INSERT_LIBRARIES, resolves a new dylib, or accepts it for Maps. Prefer
linking a clean-room library into the cooperating app. Do not inject into all processes,
patch the shared cache globally, bypass signature/entitlement checks or interpose
privacy getters. A targeted Maps adaptation remains a separate unverified project,
not a shortcut justified by environment forwarding.

Minimum future evidence must distinguish these levels:

| Level | Required observation | What it does not prove |
| --- | --- | --- |
| Host | User-authorized, non-mock GPS/network callback while panel foreground | Guest delivery |
| Transport | Real sample decoded using independent live BOOTTIME/BOOT_COUNT and session | iOS authorization or daemon input |
| Cooperating guest | Normal iOS permission gate plus explicit iDroid callback, exact provenance/time | locationd or Maps support |
| Native client | Original CLLocationManager delegate receives a real locationd-produced update | Maps UI/behavior |
| Maps | Authorized Maps locates with the real fix; denial/revocation/precision still hold | Background navigation or all location APIs |

At every consumer level test: default-off; Android and iOS denial; permission revocation;
precise-to-coarse/reduced change; provider off/on; no fix; stale/future/malformed/mock
record; panel/guest background; queued callback after stop; suspend past TTL; same-boot
restart; boot mismatch; host disconnect. Use actual user-authorized fixes for delivery
claims. Synthetic coordinates belong only in offline rejection/format fixtures.

**Completion boundary of this historical experimental-snapshot investigation: protocol
research and gates only. Its guest consumption, signed SDK build and non-simulated provider
remain unimplemented; this Android merge does not perform device or Maps verification.
These limitations do not remove or redefine the separate official location bridge.**
