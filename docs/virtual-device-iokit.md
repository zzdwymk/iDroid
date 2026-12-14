# Explicit simulated devices over public IOKit

This is an **iDroid-owned test transport**, not an Apple Bluetooth/GPS provider ABI.
With the host CLI `--virtual-devices`, real guest programs can use public
`IOServiceMatching`, `IOServiceGetMatchingService`, `IOServiceOpen` and
`IOConnectCallStructMethod` to operate the functional virtual HCI and GPS backends.
Without that CLI flag, neither service is added and no virtual backend is allocated.
Even with the flag, Bluetooth starts disabled and GPS starts stopped, with no
default peripheral, coordinate, UTC or automatic timer. The guest must explicitly
select a simulated Bluetooth profile or configure synthetic GPS data.

## Services and ownership

| Service | User client | Open type |
| --- | --- | --- |
| `iDroidVirtualBluetooth` | `iDroidVirtualBluetoothUserClient` | 0 |
| `iDroidVirtualGPS` | `iDroidVirtualGPSUserClient` | 0 |

Each class conforms only to its own class, `IOService`, `IORegistryEntry` and
`OSObject`, never an Apple Bluetooth/GPS class. Dynamic registry augmentation adds
two nodes under `IOResources` (root fallback for a missing registry), with
`iDroidSource=SIMULATED` and `iDroidWireVersion=1`; it does not rewrite the prepared
registry, device tree, serial number or existing services. Their matching/open and
method replies reuse the existing public IOKit MIG route. There are no guessed
Apple private selectors, entitlement changes, TCC/signature bypasses, Android
radio calls, Android mock-location calls or real location collection.

State is allocated in the shared arena after `shm::init()` and **before fork**.
One external `shm::Lock` serializes all HCI and GPS calls across guest processes;
it is the project's process-shared futex lock, not a `std::mutex`. A fork sees the
same queue, connection, attributes, GPS session and trajectory. The GPS model's
reset cannot clear the external lock. Connections remain ordinary per-process
IOKit objects; closing one does not silently reset other clients' shared device.
Explicit disable/stop/reset selectors clear state when requested.

All configuration is copied into fixed-size owned model storage. No guest pointer,
temporary `string_view`, stack configuration, native enum/`bool`/`size_t`, or C++
`Controller`/`Packet` layout is stored or returned through the wire API. HCI poll
returns only `Packet::view()` bytes inside the owned wire envelope. GPS sample and
NMEA fields are mapped individually to the owned wire types.

## Version 1 wire ABI

The canonical, C-compatible declarations are in `kernel/virtual_devices.hpp`.
They use little-endian arm64 integers, IEEE-754 doubles and natural alignment;
do not add packing. All requests/replies begin with `uint32_t version=1` and
`uint32_t size=sizeof(the_exact_wire_type)`. **Input/output structure sizes must
match exactly**, input/output scalar counts must both be zero, reserved fields and
unused array tails must be zero. Unknown selectors and nonzero open types return
unsupported. Only synchronous calls are supported; async and trap calls are not.

The owned MIG decoder bounds the entire request envelope before reading it. Maximum
input is 3096 bytes; maximum output is 276 bytes. Version 1 requires **inband
output** (all replies fit below IOKit's 4096-byte threshold); OOL output is rejected
before a poll can consume an event. Optional OOL input is bounded, restricted to the
guest range and copied with the existing fault-safe `trap::copy_in`. Inband input
is copied before model dispatch. Existing Apple clients keep their previous decoder.

`idroid_vd_header` means the 8-byte header-only request below. The info reply is
48 bytes: source=1, kind=1 (Bluetooth) / 2 (GPS), actual enabled state, maximum H4
bytes / GPS points, GPS session (zero for Bluetooth), and `SIMULATED` source label.

### Bluetooth selectors

| Selector | Request | Reply | Operation |
| --- | --- | --- | --- |
| 0 `BT_INFO` | header | info | Read test-controller state |
| 1 `BT_ENABLE` | bt_enable (16) | info | Explicit profile 0 empty, or profile 1 four synthetic peers |
| 2 `BT_DISABLE` | header | info | Disable and clear controller/queue/configuration |
| 3 `BT_SUBMIT` | h4 (276) | header | One complete H4 command/ACL frame |
| 4 `BT_POLL` | header | h4 (276) | Consume exactly one queued event/ACL packet |
| 5 `BT_ADVANCE` | header | bt_step (32) | One logical scan cycle, at most four reports |

The H4 envelope has `length`, `source=1`, and 260 bytes. Submit requires nonzero
length and zero unused bytes. Poll zero-fills the unused bytes. Profile 1 explicitly
creates `SIMULATED-ONE`, `-TWO`, `-THREE`, `-FOUR`, static-random addresses
`C0:00:00:00:00:01` through `:04`, and one readable/writable test attribute per peer:
handle 1, UUID `0xfff1`, initial one-byte values 1..4. No real device is discovered.
Profile 0 creates no peers. Repeat enable is busy, not an implicit reset.

HCI Reset/version/address/masks/scan, a single LE connection and ACL→ATT read/write
are implemented by the clean-room backend. Reset is a queue barrier and restores
the initial profile/attributes. After Reset, explicitly set the HCI event mask's LE
Meta bit if advertising/connection events are wanted. Logical advance is not
wall-clock RF simulation. No encryption, pairing, real RF, classic audio, full
Bluetooth conformance or automatic `bluetoothd` integration is claimed.

### GPS selectors

| Selector | Request | Reply | Operation |
| --- | --- | --- | --- |
| 0 `GPS_INFO` | header | info | Current state/session |
| 1 `GPS_FIXED` | gps_fixed (64) | gps_status (24) | Explicit fix and UTC; `user_enabled=1` |
| 2 `GPS_TRAJECTORY` | gps_trajectory (3096) | status | 1..64 copied points; `user_enabled=1` |
| 3 `GPS_ADVANCE` | gps_advance (24) | status | Advance current session by `delta_ms` |
| 4 `GPS_SAMPLE` | session (16) | gps_sample (88) | Read structured current-session sample |
| 5 `GPS_NMEA` | session | gps_nmea (200) | Read current GGA/RMC text, lengths and state |
| 6 `GPS_STOP` | session | status | Clear position/UTC and rotate session |
| 7 `GPS_RESET` | header | status | Clear and rotate the current session |
| 8 `GPS_AVAILABLE` | gps_available (24) | status | Explicitly set available=0/1 for this session |

Fix fields are latitude/longitude degrees, mean-sea-level altitude meters,
synthetic speed m/s and course degrees. UTC must be in 2000..2099; first trajectory
offset is 0 and subsequent offsets strictly increase. The model validates finite
coordinates, physical bounds, clock overflow and session identity. Configuring a
new session invalidates older reads/steps; stop/reset rotate rather than reuse a
session number. State is STOPPED=0, VALID=1, UNAVAILABLE=2. A non-VALID sample has
zero coordinates, not a valid fix at (0,0). No default real-world coordinates exist.
NMEA GGA quality 8 and RMC warning status V/mode S explicitly mark simulation even
when the internal trajectory state is VALID; stopped/unavailable output uses
quality 0 and mode N. Satellite/HDOP/geoid measurements are not fabricated.

### Explicit errors/backpressure

| IOReturn value | Meaning |
| --- | --- |
| `0xe00002c2` bad argument | Wrong version/size/count, invalid config/frame or stale GPS session |
| `0xe00002c7` unsupported | Unknown selector, async/trap, unsupported H4 kind or client type |
| `0xe00002c0` no device | Test mode was not initialized |
| `0xe00002d8` not ready | HCI disabled, GPS stopped when stepping, or invalid model state |
| `0xe00002be` no resources | HCI event queue full; frame not consumed |
| `0xe00002d5` busy | Repeat enable or ACL credit not yet returned; frame not consumed |
| `0xe00002e7` underrun | Enabled HCI queue empty; no invented event |
| `0xe00002e8` overrun | GPS clock/session/NMEA bounds exceeded |

A malformed recognized HCI command can queue an HCI Invalid Parameters response
while the transport reports bad argument, matching the model's documented result.
Unknown *HCI opcodes* can be accepted as a frame and return a real HCI Unknown
Command event; unknown *owned IOKit selectors* always return unsupported. Poll the
Number Of Completed Packets event to return the single host ACL credit; reading
only the ATT response does not return it. Clients should not retry a queue-full or
no-credit frame until they drain pending output. No asynchronous notifications or
unbounded buffering are provided.

## Stateless guest smoke and validation boundary

`tests/guest/virtual_devices.c` dynamically resolves **public** IOKit functions and
has no filesystem writes. Its default (or `--expect-disabled`) asserts both services
are absent. `--expect-enabled` asserts explicit publication, strict version/size
errors, Reset bytes, four simulation-marked advertisements, queue saturation and
Reset recovery, actual LE connection events, ACL ATT reads/writes and credit,
synthetic GPS fixed/trajectory stepping, UTC, NMEA markers, unavailable/stop/reset
and stale-session rejection. It stops/resets the test backends before closing.

With a legally authorized iOS SDK, the usual guest build includes this test. A
standalone build needs only public C and IOKit declarations:

```sh
xcrun -sdk iphoneos clang -arch arm64e -miphoneos-version-min=27.0 \
  -std=c11 -O1 -g -Wall -Wextra tests/guest/virtual_devices.c -o build/guest/virtual_devices
codesign -f -s - build/guest/virtual_devices
```

Only the lead should stage/run on the authorized device, using a **separate scratch
arena** and an already prepared test root containing the signed binary:

```sh
ikernel --root TEST_ROOT --scratch TEST_SCRATCH /usr/local/bin/virtual_devices --expect-disabled
ikernel --root TEST_ROOT --scratch TEST_SCRATCH --virtual-devices \
  /usr/local/bin/virtual_devices --expect-enabled
```

Do not restart/install over the live iOS instance or run a second instance sharing
its arena. Do not change the global Android radio/location state to run this smoke.

Implementation-time offline evidence (not a real-guest execution): NDK r29 compiled
the C GPS backend and the adapter/IOKit/main C++ objects. The same C smoke compiled
against a test-only public-call shim passed **10 default + 104 simulated checks**
under ASan/UBSan. An adapter test using shared `mmap` and a test-only process-shared
futex shim passed four forked processes / 400 synchronized GPS advances, a child HCI
submission read by its parent and 20,000 bounded invalid-wire cases with unchanged
error outputs. These host shims do not validate the real MIG ABI or kernel lock's
owner-death recovery.

A clean-room minimal declaration build produced an actual arm64e Mach-O using NDK
Clang and LLD 24, with authenticated stubs/chained fixups and normal `ldid -S
-Cadhoc` signing, in the ignored `build/virtual-devices-guest` directory. No Apple
SDK/source/binary was copied. NDK LLD 21 alone accepts `-arch arm64e` but was observed
to emit ARM64 ALL; do not use it as evidence of an arm64e executable and do not patch
the output header to hide that limitation. Full kernel linking and **actual guest
public-MIG smoke** remain integration checks owned by the lead.

Successful direct guest IOConnect calls mean the guest can genuinely read/write
these simulated devices. They **do not mean** Apple's `bluetoothd`, CoreBluetooth,
`locationd`, CoreLocation or Maps automatically consume this owned protocol. That
requires a separate, documented and permission-preserving guest adapter; no private
provider selector has been guessed here.
