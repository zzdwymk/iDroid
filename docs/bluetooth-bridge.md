# Bluetooth: host diagnostics, not yet a guest controller

## What works in this change

`BluetoothLink` observes Android's **actual host adapter state** while its owning activity
is started. Its snapshot has `source = "android-host-only"` and distinguishes inactive,
permission required, no adapter, off, turning on, on, turning off and unknown. It never
substitutes a serial number, MAC address, prompt result, preference or registry flag for
`BluetoothAdapter.getState()`. `guestBridgeAvailable()` is deliberately false even when
the host is on. No guest daemon, fake IOKit controller or guest-enabled flag is installed.

The only enable operation opens Android's `ACTION_REQUEST_ENABLE` system consent dialog,
from an explicit user button. Denial or cancellation does not retry; returning `RESULT_OK`
does not set the state to on. A fresh adapter observation determines the report. This code
does not call `enable()`/`disable()`, scan, advertise, enumerate bonded devices, pair,
connect, read adapter/device names or addresses, or keep Bluetooth active in the background.

## Why iOS Bluetooth is still unavailable

There is no verified end-to-end controller-consumption path in this tree:

1. `tools/fwprep/launchd.go`, the comment immediately before `launchdDisabledLabels`,
   intentionally **retains** iOS `bluetoothd` to prevent its clients' retry loops. Retaining
   a daemon is not a controller driver. The separate macOS policy disables bluetoothd.
2. `kernel/bsd_sysctl.cpp`, the `kern.hv_vmm_present` entry, explicitly returns 1 only to
   iOS `/usr/sbin/bluetoothd`. The existing comment records that without a chip it otherwise
   reports "chip boot failure", exits and gets restarted; the virtual-machine path makes
   it remain idle. Removing this guard does not supply a controller and would reintroduce
   that failure loop. This change leaves the guard alone.
3. `kernel/iokit.cpp` implements selected device user clients, not a Bluetooth controller.
   The `accepting()` list has no Bluetooth class; the end of `io_connect_method` returns
   `kIOReturnUnsupported` for other classes, and `user_client_trap` only implements the
   IOSurface trap path. No Bluetooth-specific transport/command/event handler is present.
   A registry node and `IOServiceOpen` returning a connection would therefore not prove
   that controller commands, events or data reach a driver.
4. The public Android 36 SDK `BluetoothAdapter`, `BluetoothManager`, `BluetoothDevice`,
   `BluetoothSocket` and `BluetoothGatt` APIs offer managed adapter/profile operations,
   RFCOMM/L2CAP channels and GATT operations. They do not expose a raw HCI command/event/ACL
   transport or ownership of the built-in controller to an ordinary application. GATT or
   L2CAP payloads cannot be passed off as HCI packets. Granting `BLUETOOTH_CONNECT` or
   `BLUETOOTH_SCAN` does not add that missing interface. No hidden API/reflection,
   privileged Bluetooth service, root, SELinux bypass or firmware patch is attempted.

These are repository and SDK boundary findings, **not a completed reverse engineering of
this firmware's Bluetooth user-client ABI**. The exact service match, selectors, shared
buffers, async notifications and daemon state transitions would still have to be measured
on an authorized firmware/reference device. No connected phone or iOS SDK was available
for such validation here. Consequently iOS Settings' Bluetooth toggle, CoreBluetooth,
pairing, AirPods, Bluetooth audio, AirDrop and guest accessory connectivity remain unsupported.

A real future bridge needs both a verified guest-facing service/transport and a legitimate
host backend providing its required semantics. Public Android higher-level operations might
support a narrowly scoped higher-level guest feature only after its consumer protocol is
understood; they cannot transparently replace an arbitrary HCI controller. A different
external-controller backend would require separate hardware/user authorization and design.

## Activity integration contract

This component is package-local, matching the rest of the plain-Java app. The integrating
activity owns one instance:

```java
bluetooth = new BluetoothLink(this, snapshot -> {
    // Always label this as Android host status. Also say guest Bluetooth is unsupported.
    // snapshot.status and snapshot.source are available without querying identifiers.
});
```

- Call `bluetooth.onStart()` after the activity's `super.onStart()`, and
  `bluetooth.onStop()` before `super.onStop()`; do not start it from a background service.
- Forward `onRequestPermissionsResult(code, permissions, grants)` and
  `onActivityResult(code, resultCode, data)`; both return whether the code was handled.
  Request codes are **7301** for CONNECT permission and **7302** for the enable dialog.
- `requestPermissionFromUser()` is only for an explicit authorization button. Android 31+
  dynamically requests `BLUETOOTH_CONNECT`, not SCAN. Older Android requires the legacy
  manifest permission; a missing legacy declaration returns `UNAVAILABLE` rather than
  attempting an impossible runtime prompt.
- `requestEnableFromUser()` is only for an explicit "Ask Android to enable Bluetooth"
  button. It returns `PERMISSION_REQUIRED` when authorization is absent: **do not chain an
  enable request automatically after the permission callback**. Let the user press again.
- Both requests return `RequestResult`; `STARTED` means the UI request was dispatched, not
  that Bluetooth was enabled. `IN_PROGRESS` prevents duplicate dialogs. Turning-on/off
  states return `WAIT_FOR_TRANSITION`; unknown state does not attempt enable.
- `refresh()` performs a foreground read, with permission-revocation and service-failure
  handling. Broadcast callbacks re-read the adapter rather than accepting state extras.
  API 33+ uses an exported receiver because Bluetooth broadcasts may come from a separate
  privileged Bluetooth process; its state-change action is Android-protected.
- `snapshot()` refreshes a foreground observation older than five seconds. The pure model
  also exposes `isFresh(nowElapsedRealtime, maxAgeMillis)` and the timed
  `hostEnabled(nowElapsedRealtime, maxAgeMillis)`. An inactive, expired or clock-reset record
  must not be shown as current "on". The no-argument `hostEnabled()` describes the recorded
  observation only. The component does not persist a stale enabled flag to guest files.
- All methods and listener callbacks require the main thread. `onStop()` unregisters the
  receiver and publishes `INACTIVE` with raw state -1, invalidating a previous ON observation.

Minimum manifest declarations for this status-only feature:

```xml
<uses-permission android:name="android.permission.BLUETOOTH" android:maxSdkVersion="30" />
<uses-permission android:name="android.permission.BLUETOOTH_CONNECT" />
<uses-feature android:name="android.hardware.bluetooth" android:required="false" />
```

There is no SCAN/ADVERTISE/location permission requirement because this implementation
does not discover or advertise. `MainActivity`/manifest/settings changes belong to the
integration, not these two new components.

## Offline validation and remaining device checks

From the repository root, with JDK 17 (targeting the app's Java 8 bytecode):

```sh
sh tests/java/bluetooth/run.sh
```

On Windows, where execution policy permits locally authored scripts:

```powershell
pwsh -File tests/java/bluetooth/run.ps1 -JavaHome 'D:\software\Java\jdk-17.0.8'
```

If your policy requires a signature for a script on a WSL UNC path, do not change or bypass
that policy. Run the compiler and test program directly from the repository root instead:

```powershell
$jdk = 'D:\software\Java\jdk-17.0.8'
New-Item -ItemType Directory -Force tests/java/bluetooth/.classes | Out-Null
& "$jdk/bin/javac.exe" --release 8 -Xlint:all -d tests/java/bluetooth/.classes `
  app/src/dev/idroid/panel/BluetoothSnapshot.java `
  tests/java/bluetooth/BluetoothSnapshotTest.java
& "$jdk/bin/java.exe" -cp tests/java/bluetooth/.classes dev.idroid.panel.BluetoothSnapshotTest
```

Actual local validation: **132 offline checks passed** using these direct JDK 17 commands;
both new app classes compiled with `--release 8 -Xlint:all` against Android 36, and the POSIX
runner passed `sh -n`. The PowerShell runner was blocked by the local unsigned-UNC script
policy and was not executed; neither the policy nor any device was changed.

The test does not need Android classes, firmware, adapter access, a device or an iOS SDK.
It checks permission/no-adapter/inactive precedence, all public adapter states, invalid
states, revocation, source/guest-support truthfulness and expiry/clock-reset boundaries.
Compile the real component separately with the SDK:

```sh
javac --release 8 -Xlint:all -cp "$ANDROID_HOME/platforms/android-36/android.jar" \
  -d tests/java/bluetooth/.classes/android \
  app/src/dev/idroid/panel/BluetoothSnapshot.java \
  app/src/dev/idroid/panel/BluetoothLink.java
```

SDK shape can be independently checked with `javap -classpath android.jar` for
`android.bluetooth.BluetoothAdapter`, `BluetoothManager`, `BluetoothDevice`,
`BluetoothSocket` and `BluetoothGatt`. Compilation/offline policy tests do not verify the
real Android system dialog or broadcast delivery. After integration, manual checks must
cover CONNECT denial/cancellation/revocation, unsupported hardware, system dialog refusal,
OFF/transition/ON observations, activity recreation and leaving/returning to the foreground.
Tests involving enabling Bluetooth require the user's explicit action. No device changes
were performed while implementing this component.

## Public interface references and source provenance

Clean-room Java code was written for iDroid; no firmware or Apple source was copied.
Public Android constant names and state numbers are interface facts. References:

- [Android BluetoothAdapter: state and ACTION_REQUEST_ENABLE](https://developer.android.com/reference/android/bluetooth/BluetoothAdapter)
- [Android Bluetooth permissions](https://developer.android.com/develop/connectivity/bluetooth/bt-permissions)
- [Android broadcast receiver export guidance](https://developer.android.com/develop/background-work/background-tasks/broadcasts)
- [AOSP public BluetoothAdapter interface documentation (Android 12)](https://github.com/aosp-mirror/platform_frameworks_base/blob/android-12.0.0_r1/core/java/android/bluetooth/BluetoothAdapter.java)

The older AOSP reference establishes public state constants/intent semantics; the local
Android 36 SDK, not that older source, was used for compilation and current API inspection.
