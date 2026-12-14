# Bluetooth guest protocol: feasible BLE subset, missing consumer evidence

Research-only, 2026-12-14. No device operation, source change, firmware extraction,
Apple source copy, entitlement override or guest-powered-on claim was made for this task.
The existing [host component](bluetooth-bridge.md) remains host diagnostics only.

## Conclusion

**Raw HCI is not the only possible bridge.** Android's public APIs can perform real BLE
scan/connect/GATT operations, and CoreBluetooth exposes corresponding high-level operations.
A clean-room, explicitly limited BLE central proxy is therefore a reasonable design. It
would not need to own the Android controller or manufacture HCI packets.

**That design is not an implemented guest connection.** This checkout and the saved snapshots
identify launchd services and public API names, but do not establish this firmware's
CoreBluetooth-to-bluetoothd registration, request, reply and asynchronous-event protocol.
No Bluetooth request number, dictionary key, return value or entitlement was inferred from
a service name. In particular, Android adapter ON is not evidence that a guest
`CBManager` can operate; returning `poweredOn` without the guest consumer chain is incorrect.

There are three distinct routes:

| Route | What it can honestly deliver | Current blocker |
| --- | --- | --- |
| Existing iOS framework to a replacement/mediated bluetoothd high-level service | Potential compatibility for a measured subset of unmodified CoreBluetooth clients | Actual service selection, typed request/event protocol and authorization checks are unobserved |
| Explicit per-app clean-room API adapter to Android BLE | A controlled test app can use real BLE through an iDroid-owned protocol, without reverse engineering an Apple wire protocol | No such adapter/transport exists; it must not be described as native CoreBluetooth, Settings Bluetooth, or an unmodified-app fix |
| Full guest controller/stack transport | Potential full radio integration with a suitable legitimate backend | No Bluetooth IOKit implementation or public Android raw-controller backend exists here; much more than BLE is required |

For the first route, retain iOS framework-side behavior where possible and translate only
observed high-level messages into Android managed operations. Do not replace the entire
multi-service daemon and claim compatibility from a handshake alone. For the second route,
start with an explicitly linked, foreground test application and its own named API; replacing
Objective-C class methods or changing global shared-cache bindings is a separate, unverified
compatibility project, not something `DYLD_INSERT_LIBRARIES` proves automatically.

## Local evidence and provenance

### Saved launch job: names, not a message schema

Read-only Python `plistlib` decoding of the saved `launchd-current.plist` found:

- SHA-256: `24a84a6c81dfd5639929d9e74776fc2cc62bf424895712b46c88dada1dfce6db`.
- Top-level `LaunchDaemons` contains the job whose `Label` is `com.apple.bluetoothd`.
- Its program argument is `/usr/sbin/bluetoothd`, `UserName` is `mobile`, `RunAtLoad`
  is true, and `KeepAlive` has `SuccessfulExit = false`.
- Its `MachServices` dictionary declares, among others:
  `com.apple.bluetooth.xpc`, `com.apple.server.bluetooth`,
  `com.apple.server.bluetooth.general.xpc`, `com.apple.server.bluetooth.classic.xpc`,
  `com.apple.server.bluetooth.le.att.xpc`, `com.apple.server.bluetooth.le.pipe.xpc`,
  `com.apple.server.bluetooth.bbprovider.xpc`, `com.apple.BTAudioHALPlugin.xpc`,
  `com.apple.bluetooth.cloudkit.xpc`, `com.apple.wirelessproxd`.
- The job publishes event names `com.apple.bluetooth.connections`,
  `com.apple.bluetooth.discovery` and `com.apple.bluetooth.scalablePipe`.
- Separate jobs declare `com.apple.bluetoothaudiod`, `com.apple.bluetoothaudiod.cb`
  and `com.apple.BluetoothUIService`.

These are interface names taken from the user's saved local job snapshot, not copied
firmware plists. The declarations do **not** say which service a `CBCentralManager`
initializes against, whether any connection uses XPC dictionaries, an NSXPC interface or
another Mach protocol, or what operation numbers and payload types mean. Published event
names are likewise not verified per-client callback schemas. Replacing audio/UI/classic/
cloud services is outside a BLE central subset.

### Registry and kernel: no current controller consumer

Read-only decoding of saved `registry-before.bin` using the repository's OSSerializeBinary
format completed exactly at EOF: 284,296 bytes, 15,527 serialized objects, 372 registry nodes;
SHA-256 `c6d6e57ede1cb68b26ccbe85b29a0ea367ae823b89a33e267a25ee8b5df83b07`.
The two nodes with Bluetooth names were:

- `Root/device-tree/arm-io/apcie/pci-bridge2/bluetooth-pcie`;
- `Root/device-tree/arm-io/bluetooth`.

Both had class `IOService`, chain `IOService/IORegistryEntry/OSObject`, `planes = 2`
(IODeviceTree only), and no `IOUserClientClass` property. They describe firmware hardware;
they do not establish a registered IOService-plane controller or implemented command path.
No device address/serial or raw property data is reproduced here.

[Registry format](../tools/fwprep/registry.go#L615-L727) documents the encoding used for
this local inspection. [Kernel sysctl](../kernel/bsd_sysctl.cpp#L90-L93) deliberately
returns `kern.hv_vmm_present = 1` to iOS `/usr/sbin/bluetoothd` so an absent chip does not
cause a repeated chip-boot-failure exit. That is an idle-daemon guard, not Bluetooth support.
[IOKit accepting classes](../kernel/iokit.cpp#L2278-L2285) contain no Bluetooth class;
[IOConnectTrap](../kernel/iokit.cpp#L2351-L2359) only handles the IOSurface path and returns
unsupported otherwise. Leave these guards alone until there is a real replacement route.

The original `work/` root was listed before searching: it contains only `src/` GPU reference
repositories, not a firmware/shared-cache/rootfs tree. The lead confirmed no other local
firmware. The saved launch/registry snapshots contain no Bluetooth message trace or
code-signing entitlement blob. No private CoreBluetooth method, request ID or entitlement
can be validated from them. The unavailable phone was not contacted.

## Verified public API surface and semantic mapping

Public names/types below are API interface facts, **not Apple XPC payload fields**.
Apple's current documentation identifies `CBCentralManager`, `CBPeripheral`, `CBManager`,
`CBManagerState`, `CBManagerAuthorization`, `CBUUID`, `CBPeripheralManager`, `CBATTRequest`
and `CBCentralManagerDelegate`. It documents central initialization, service-filtered scan,
stop, connect/cancel and retrieval by peripheral identifiers.

The local Android 36 public SDK at the original checkout's
`build/android-sdk/platforms/android-36/android.jar` was independently inspected with JDK 17
`javap`. The following managed interfaces are present:

| Proposed feature | Guest public API boundary | Real Android backend / completion evidence |
| --- | --- | --- |
| Scan | `CBCentralManager.scanForPeripheralsWithServices:options:` / `stopScan`; central discovery delegate events | `BluetoothLeScanner.startScan` / `stopScan`, `ScanCallback.onScanResult` / `onScanFailed` |
| Connect/cancel | `connectPeripheral:options:` / `cancelPeripheralConnection:`; connection delegate events | `BluetoothDevice.connectGatt`, `BluetoothGattCallback.onConnectionStateChange`; cancel/disconnect/close lifecycle must be mapped |
| Discover attributes | `CBPeripheral` service/characteristic discovery and delegate completion | `BluetoothGatt.discoverServices`, `onServicesDiscovered`; further characteristic/descriptor enumeration is managed GATT |
| Read/write | `CBPeripheral` characteristic/descriptor operations and delegate completion | `readCharacteristic`, `readDescriptor`, modern byte-array `writeCharacteristic` / `writeDescriptor`; actual callbacks, not enqueue success |
| Notification subscription | `CBPeripheral` notification requests and value updates | `setCharacteristicNotification`, descriptor write as required by the remote service, `onCharacteristicChanged`; local registration alone is not remote subscription success |
| Peripheral role (later) | `CBPeripheralManager`, `CBATTRequest` | `BluetoothManager.openGattServer`, `BluetoothGattServer.addService` / `sendResponse` / `notifyCharacteristicChanged`, server callbacks; advertising is a separate capability/permission |
| Socket payloads (separate subset) | A measured CoreBluetooth L2CAP consumer, or an explicitly custom guest socket API | Public L2CAP/RFCOMM managed sockets; inspected SDK has `listenUsingL2capChannel`, `listenUsingRfcommWithServiceRecord` and `BluetoothSocket` input/output streams |

This is an implementability map, not proof of matching wire messages or one-to-one behavior.
Android UUIDs/device objects/attribute instances must be mapped to guest opaque peripheral
and attribute identities; never pretend that an Android MAC is an iOS peripheral UUID or
expose host identifiers needlessly. Preserve duplicate UUID/instance distinction, service
changes, connection epochs, queue ordering, MTU/write limits, timeout/cancel behavior and
both immediate rejection and asynchronous failure. Serialize GATT requests where needed.
Advertising data conversion, duplicate filtering and background restoration need independent
tests; Android scan throttling and foreground restrictions cannot be hidden.

The minimal first useful scope is **foreground BLE central**, one explicitly chosen test
peripheral/service, discovery, connection, service discovery, characteristic read/write,
notifications and disconnect. Include unsupported-operation errors. Do not initially promise
peripheral advertising, state restoration, background operation, system-wide pairing, classic
profile management, audio/AirPods, HID accessories, AirDrop or Apple ecosystem services.
RFCOMM/L2CAP application data are not HCI packets. Even real BLE success does not establish
full iOS Settings Bluetooth, the native radio toggle or the classic/audio stack.

## Authorization and process isolation are part of the protocol

- A normal guest app uses its own Bluetooth usage description and iOS authorization path.
  Apple's public `NSBluetoothAlwaysUsageDescription` key is required for Bluetooth usage;
  it is not an entitlement and does not itself grant permission. `CBManager.authorization`
  reports the guest-side authorization state. Never substitute Android's app-wide grant for
  another iOS client's authorization, and never hard-code allowed/powered-on results.
- On Android 31+, scan/connect/advertise operations have distinct runtime permissions
  (`BLUETOOTH_SCAN`, `BLUETOOTH_CONNECT`, `BLUETOOTH_ADVERTISE`), requested only for the
  selected operation after explicit user intent. Earlier Android scan/location rules and
  newer scan filtering requirements still apply. Do not set `neverForLocation` unless the
  application's actual use meets that assertion; it can also filter scan results.
- The present host status component asks CONNECT only and intentionally does not scan.
  Its successful 132 model checks are not proxy/GATT/guest-consumer tests.
- The saved job's `mobile` user and Mach names do not reveal the daemon's code-signing
  entitlements or its client access policy. No private Bluetooth entitlement spelling/value
  is established by this task; do not invent or globally grant one. DNS's entitlement is
  specific to SystemConfiguration and is not reusable Bluetooth authorization.
- A replacement service must authenticate the actual Mach/XPC peer identity/audit token,
  enforce that client's guest authorization, partition client IDs/connections, and revoke
  outstanding operations on permission loss. All guests share the Android app UID, so UID
  equality alone does not distinguish iOS clients. A custom host Unix socket also needs
  private endpoint placement plus session/client capability isolation; it must not become
  an unauthenticated cross-app Bluetooth service. Exact API for retrieving/enforcing the
  peer evidence must be checked against the acquired SDK and trace before implementation.

## What the DNS example and loader do prove

[DNS listener](../guest/dns/idroid-dns.c#L30-L51) is a genuine guest replacement Mach XPC
listener for `com.apple.dnssd.service`; [its handler](../guest/dns/idroid-dns.c#L76-L117)
consumes typed command/parameter fields, preserves the received request correlation ID,
acknowledges the request and sends later results from a real Android resolver. This proves
the repository can host a high-level replacement service; it does not make DNS keys or
request IDs valid Bluetooth keys. Its public resolver and SystemConfiguration-specific
[entitlement](../guest/dns/idroid-dns.entitlements) provide concrete dependencies that a
Bluetooth equivalent still lacks. [Build script](../scripts/build-dns.sh#L8-L12) shows the
arm64e iOS SDK/blocks/ad-hoc-signing deployment model.

[Guest environment propagation](../kernel/proc.cpp#L224-L241) supports `--guest-env` and
`--only` scoping; [spawn](../kernel/proc.cpp#L745-L748) and
[exec](../kernel/proc.cpp#L1058-L1072) append those variables, and
[loader stack construction](../kernel/loader.cpp#L922-L940) passes `envp` to guest dyld.
Thus passing a `DYLD_INSERT_LIBRARIES=...` string is possible at the kernel boundary. No
existing Bluetooth injected-library loader, method interception or successful insertion
test was found. Whether this firmware's dyld permits an inserted clean-room library in a
specific signed/restricted process, and whether it can mediate cache-bound Objective-C calls
without bypassing authorization, remains unverified. Do not enable global injection or
alter shared-cache/signing/entitlement policy to claim this route works.

## Concrete inputs required before implementation

1. **Authorized local target artifacts:** the exact build's CoreBluetooth image/shared-cache
   symbols, bluetoothd executable metadata and code-signing entitlements, and relevant SDK
   headers/stubs. Keep all firmware/disassembly/entitlement blobs out of Git; record only
   sourced interface facts and independently written code. No Apple source copying.
2. **A narrow real-client trace:** using an authorized reference environment and a foreground
   test client, observe which Mach service is connected and the sequence for initialize,
   guest authorization denial/grant, state query/event, scan/stop, connect/disconnect,
   service discovery, read/write and subscription. Record payload field names and XPC types,
   operation discrimination, correlation IDs, peer identity checks, reply-vs-event behavior,
   async ordering, invalidation and negative/error cases. Do not guess numbers from another
   iOS version. On a no-radio guest, initialization/state/error traces may still supply useful
   evidence, but success paths need an authorized functioning reference/backend.
3. **Build/test environment:** an arm64e iOS SDK and signing toolchain plus an authorized
   usable guest/reference runtime. Android 36 SDK inspection alone cannot compile/run the
   guest or obtain private service schemas. A controlled, user-owned BLE peripheral is needed
   for success-path comparisons. No current-device action is authorized by this document.
4. **Selection and ownership:** decide the observed guest service/adapter boundary, register
   only the intended replacement with fwprep's job mechanism, and avoid two processes
   owning the same Mach endpoint. Preserve other daemon services or mark them unsupported;
   have a reversible installation and leave the VM idle guard unchanged until tested.
5. **Acceptance evidence:** the actual guest `CBCentralManager` consumer (not a file reader)
   receives truthful state/errors and actual discovery, GATT read/write and notification
   callbacks from the selected real peripheral. Denial/revocation, adapter off, process death,
   reconnect, stale callbacks, malformed messages and cross-client isolation must fail safely.
   Test two guest clients with different authorization. Add a shared-cache/dyld insertion
   smoke test only if the per-app adapter route is selected. Model/SDK tests are insufficient.

With only the present snapshots, the next justified deliverable is this measured-input plan
or a separately labelled custom test-app BLE bridge—not a fabricated native Bluetooth
server. **Guest Bluetooth is still unsupported in the current repair.**

## Public references

- [Apple CBCentralManager](https://developer.apple.com/documentation/corebluetooth/cbcentralmanager)
  (public class, scan/connect API and delegate types; official documentation JSON inspected).
- [Apple CBManager](https://developer.apple.com/documentation/corebluetooth/cbmanager)
  (state and authorization types; official documentation JSON inspected).
- [Apple Bluetooth usage description](https://developer.apple.com/documentation/bundleresources/information-property-list/nsbluetoothalwaysusagedescription)
  (usage-description requirement; official documentation JSON inspected).
- [Android Bluetooth permissions](https://developer.android.com/develop/connectivity/bluetooth/bt-permissions).
- [Android BluetoothGatt](https://developer.android.com/reference/android/bluetooth/BluetoothGatt).
- [Android BluetoothLeScanner](https://developer.android.com/reference/android/bluetooth/le/BluetoothLeScanner).

Android web pages were reachable but their text fetch was truncated; the API-shape claims
above were verified against the local public Android 36 SDK, not inferred from truncated
web text. No public documentation supplies the private firmware XPC schema. This task made
only this documentation change and did not run the existing host test suite again.
