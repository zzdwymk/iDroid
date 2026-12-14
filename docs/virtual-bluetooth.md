<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# SIMULATED Bluetooth HCI device backend

## Status and safety boundary

This is a functional, clean-room **offline device backend**, not an Android adapter status
flag and not an iOS Bluetooth repair. The header-only [controller](../kernel/virtual_bluetooth.hpp)
parses H4 command/ACL frames and emits actual H4 events/ACL replies. It owns scan, connection,
attribute, duplicate-filter and credit state. The [tests](../tests/host/virtual_bluetooth_test.cpp)
verify bytes, lengths, ordering, state changes, errors, backpressure and reset recovery.

- **Disabled by default.** Only `enableSimulation(config)` enables the instance. No Android
  radio API, Bluetooth socket, real scan, pairing, authentication or host device access exists.
- `source()` is `SIMULATED`; `deviceName()` is `iDroid SIMULATED HCI`; every output packet
  carries `Source::Simulated`. Every configured peripheral advertises a `SIMULATED-` name.
  An eventual UI/adapter must retain these labels and require the user's explicit simulation
  opt-in. Never reinterpret Android adapter ON or the synthetic local address as a real device.
- Zero peripherals means zero reports/connections. Up to four explicitly configured static
  random test addresses are accepted. No public address from a real accessory is imported.
- No Apple company identity, serial, credential or authentication is borrowed. The local test
  address `02:00:00:00:00:01` is synthetic; company identifier `0xffff` denotes internal testing,
  not an assigned vendor. These bytes must not be routed to a real Bluetooth controller.
- This is a deliberately limited development model, **not a qualified/compliant complete
  Bluetooth controller**. Version `0x06` selects 4.0-era HCI framing; it is not a certification.

No existing Android Bluetooth bridge, IOKit handler, `hv_vmm_present` idle-daemon guard,
shared-cache binding or private selector has been changed. The original performance tree is
untouched. The current guest controller consumption path is still absent/unverified;
**iOS Settings Bluetooth / CoreBluetooth functionality has not been established.**

## Public interface and ownership

Namespace: `idroid::virtual_bluetooth`. C++20, standard library only, no OS dependency.
Headers: `<algorithm>`, `<array>`, `<cstddef>`, `<cstdint>`, `<optional>`, `<span>`,
`<string_view>`. The backend does not allocate heap storage, throw exceptions, use RTTI,
start threads or require callbacks. An NDK r29 standalone API-instantiation object built with
`-fno-exceptions -fno-rtti` has only `memcpy`, `memmove`, `memset` undefined symbols
(no allocator or C++ runtime symbols). The test harness itself uses vectors/iostream.

Exact packet/result declarations for adapter authors:

```cpp
enum class Source { Simulated };
enum class SubmitResult { Accepted, Disabled, Malformed, Unsupported, QueueFull, NoCredit };
struct Packet {
    Source source = Source::Simulated;
    std::array<uint8_t, 260> bytes{};
    size_t size = 0;
    std::span<const uint8_t> view() const; // exactly bytes[0..size)
};
```

These are C++ objects, not a stable C/IPC ABI. Do not transmit `sizeof(Packet)` bytes,
assume enum size/padding or use host layout as an arm64e ABI declaration. Send only
`packet.view()` as HCI traffic and carry the simulation source separately. No arm64e
guest dylib compilation/linking or Apple transport ABI validation is claimed here.

| API | Contract |
| --- | --- |
| `Controller()` | Disabled; no peripheral, queue or active radio |
| `Peripheral::named(Address, suffix)` | Builds mandatory labeled legacy advertising; optional failure for nonprintable/overlong names |
| `Config::peripherals`, `peripheral_count` | Explicit fixtures; up to 4 unique static random addresses |
| `Peripheral::attributes`, `attribute_count` | Up to 8 increasing, nonzero known handles and 16-bit types; values up to 64 bytes; explicit read/write permissions |
| `enableSimulation(config)` | Validates and copies configuration; repeated enable/invalid config returns false without changing state |
| `submitH4(span)` | Accepts exactly one complete H4 frame, never an unbounded byte stream |
| `pollH4(Packet&)` | Takes one complete output frame and simulation metadata; false on empty |
| `advance()` | One explicit logical scan cycle, at most 4 reports; returns report count |
| `enabled/scanning/connected/queued/aclCredits` | Observable model state, not guest or host radio availability |
| `disable()` | Clears queued traffic, connection, scan, attributes and opt-in state |

The instance is single-owner, not thread-safe or a shared-memory/process ABI. An adapter must
serialize input, polling, time steps, reset and close; isolate clients; preserve guest permission
checks; and invalidate its own outstanding callbacks on reset/disable. Do not expose a public
unauthenticated socket just because all guest processes share the Android app UID.

`submitH4` results:

- `Accepted`: input was consumed; protocol failure may still be reported by the queued HCI
  Status/Complete event or ATT Error Response. Do not equate acceptance with operation success.
- `QueueFull` / `NoCredit`: **not consumed, no state mutation**; retain the frame and apply
  transport backpressure. Do not drop input or retry a partially committed operation.
- `Malformed`: discard the bad frame. A malformed command with a readable opcode queues
  Invalid HCI Command Parameters (`0x12`), using Command Status for create/disconnect. An
  unreadable command or malformed ACL has no invented opcode/event. Never retry malformed input.
- `Unsupported`: wrong H4 packet type, ACL handle, fragment/broadcast or unsupported L2CAP CID;
  no input state mutation/event. `Disabled` rejects everything without events.

Command frames are `01 opcode_le16 parameter_length_u8 parameters`. Exact lengths are checked
before any parameter access. Stream framing, partial reads and concatenated packets belong in a
bounded transport adapter; this model does not guess resynchronization after corrupted input.

## Implemented HCI subset

All integers on the HCI wire are little-endian. Command Complete/Status always return one
command credit. Unknown opcodes (including vendor commands) receive Unknown HCI Command
(`0x01`), never success or a fictional supported-command bit.

| Opcode | Command / modeled behavior |
| --- | --- |
| `0406` | Disconnect one virtual connection; Command Status then mask-controlled Disconnection Complete; local reason `16` |
| `0c01` | Set Event Mask, 8 bytes |
| `0c03` | Reset barrier: clears stale queue/scan/connection/ACL credit; restores masks and original fixture attribute values |
| `1001` | Read Local Version Information, synthetic internal-testing revision |
| `1002` | Read Local Supported Commands, exact 64-byte bitmap |
| `1003` | Read Local Supported Features: LE and BR/EDR-not-supported flags only |
| `1005` | Read Buffer Size: no classic ACL or SCO buffers |
| `1009` | Read BD_ADDR: synthetic local test address |
| `2001` | LE Set Event Mask, 8 bytes |
| `2002` | LE Read Buffer Size v1: 27-byte ACL payload, one ACL credit |
| `2003` | LE Read Local Supported Features: zero optional feature bits |
| `200b` | LE Set Scan Parameters: validates interval/window; passive, public local address, unfiltered only; unsupported options return `11` |
| `200c` | LE Set Scan Enable/Disable; duplicate filter 0/1; idempotent repeat with unchanged filter preserves duplicate cache |
| `200d` | LE Create Connection: explicit peer, public local address, no allowlist; single immediate deterministic virtual result |
| `201c` | LE Read Supported States: passive scanning bit 4 / initiating bit 6 only; no simultaneous-state claims |

Nonzero Supported Commands octets (zero-based):
`0:20 5:c0 14:a8 15:02 25:07 26:1c 28:08`; all other octets are zero.
**Octet 14 bit 4 is reserved**: Read Local Supported Commands has no self-query bit in the
public table. No connection-cancel, encryption, filter-list, extended advertising, active scan,
privacy, random-local-address command, role/PHY extension or classic profile support is claimed.

Reset event-mask defaults are `00001fffffffffff` and LE mask `1f`. A host must explicitly set
LE Meta bit 61 in Set Event Mask and the relevant LE subevent bit to receive advertisements or
connection events. Command Complete, Command Status and Number Of Completed Packets cannot
be masked. Masking connection completion does not undo the model's connection.

`advance()` emits legacy LE Advertising Report subevent `02`, one ADV_IND/random-address
report per packet with exact advertising length and configured RSSI. No asynchronous thread or
wall-clock radio timing exists: scan interval/window are validated, but cadence/duty-cycle/RF
loss are **not** simulated. Adapter scheduling is an explicit later concern. Duplicate reports
are remembered only after successful queueing; queue-full reports remain eligible. Stop prevents
new reports, not already queued historical reports. Restart/reset clears the duplicate cache.

Create Connection validates intervals, latency, supervision timeout and event-length ordering.
While scanning/connected it returns Command Disallowed. A configured peer yields Command
Status success followed by LE Connection Complete subevent `01`, central role, handle 1. An
unknown peer yields status success then deterministic failed completion (`3e`), not a fabricated
connection. There is no pending initiating operation, so create-cancel is unsupported. No link
layer RF scheduling, supervision clock, remote disconnect or simultaneous scan/connection exists.

## Real virtual ACL / ATT data flow

Host ACL: H4 type `02`, handle 1, PB=0 (complete non-flushable first packet), BC=0, length <=27.
No fragmentation/reassembly is implemented. The contained L2CAP header must have its exact
payload length and fixed ATT CID `0004`. Other CIDs including SMP/signaling are unsupported.
Controller replies use H4 ACL PB=2 and the same handle/CID, followed by an unmaskable Number
Of Completed Packets event (`04 13 05 01 01 00 01 00`). The one ACL credit stays occupied until
that completion is polled, not merely until input is accepted or an ATT reply is polled.

ATT MTU is fixed at 23. Implemented request/response opcodes:

- Exchange MTU `02/03` (advertises 23, rejects invalid client MTU).
- Read `0a/0b`; readable configured handles only; returns up to 22 value bytes.
- Read Blob `0c/0d`; long attributes only; validates offsets, including exact-end/invalid offset.
- Write Request `12/13`; writes at most 20 bytes, including an empty value, only when writable.
- Write Command `52`; same mutation/permission rules, no ATT response, still returns ACL credit.
- Standard Error Response `01` for invalid PDU, unknown handle, denied access, invalid offset,
  attribute-not-long and unsupported request. Unsupported commands receive no ATT reply.

The attribute UUID/permission/value configuration is an explicit fixture database, not discovered
GATT services. **ATT service/characteristic discovery, prepare/execute writes, notifications,
indications, signed/encrypted writes, security/bonding and dynamic L2CAP are not implemented.**
A test client must know fixture handles. This is a read/write data-path subset, not full GATT
compatibility for unmodified apps. HCI optional feature bits remain zero.

All queue and storage is fixed: 32 output packets of 260 bytes, at most 4 peripherals with 8
64-byte attributes. Operations reserve their maximum output transaction before changing state.
Conservative reservation can reject a create/disconnect/ACL frame when only one slot is free,
even when masking would suppress a second output. Reset is an intentional saturation-recovery
barrier that discards the old queue and returns only its own completion.

## What an iOS adapter still needs

The necessary backend API is now available: explicit enable/configure; HCI command/ACL ingress;
event/ACL egress with backpressure; logical scan stepping; reset/close and labeled diagnostics.
An adapter must still provide **observed and validated** controller service selection, user-client
open/close ABI, command/data submission shape, callbacks/read completion, queue/credit ownership,
process authorization and wakeup semantics. It must decide whether its measured transport uses
H4 prefixes or separate HCI command/data buffers; do not infer this from method names.

Independent read-only daemon metadata inspection identified `BTVCHciManager` methods named
`transportWriteCmd:length:amountWritten:dtor:` / corresponding data write and event/data read
completion setters. That is a possible research boundary, **not proof of a usable protocol,
runtime frame shape, private IOKit numeric selector or guest consumer integration**. The current
registry/IOKit gap is described in [Bluetooth protocol research](bluetooth-protocol.md). Do not
replace the idle-daemon guard or manufacture `poweredOn`/IOKit success to disguise this gap.

## Reproduce verification (WSL/Linux, no device)

```sh
mkdir -p build/virtual-bluetooth
g++ -std=c++20 -Wall -Wextra -Werror -O2 \
  tests/host/virtual_bluetooth_test.cpp -o build/virtual-bluetooth/virtual_bluetooth_test
build/virtual-bluetooth/virtual_bluetooth_test

g++ -std=c++20 -Wall -Wextra -Werror -O1 -g -fno-omit-frame-pointer \
  -fsanitize=address,undefined tests/host/virtual_bluetooth_test.cpp \
  -o build/virtual-bluetooth/virtual_bluetooth_test_asan
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
  build/virtual-bluetooth/virtual_bluetooth_test_asan

NDK=/home/wymk/.cache/idroid-offline-toolchains/android-ndk-r29
"$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android29-clang++" \
  -std=c++20 -Wall -Wextra -Werror -O2 -c tests/host/virtual_bluetooth_test.cpp \
  -o build/virtual-bluetooth/virtual_bluetooth_test_android.o
```

Both native variants passed **295,084 checks**, including byte-level
success/failure/scan/connection/read/write/reset/queue/credit checks plus 100,000
deterministic bounded H4 frames and 10,000 connected ATT fuzz frames. ASAN/UBSAN
reported no error. Android cross-compilation produces an ELF aarch64 relocatable
object only; it is not an Android runtime test or guest integration test.
No phone command, deployment, real scan or pairing was performed.

## Clean-room provenance

Only public interface facts were used, not implementation code:

- [Bluetooth Core 5.4, Vol 4 Part E: HCI functional specification](https://www.bluetooth.com/wp-content/uploads/Files/Specification/HTML/Core-54/out/en/host-controller-interface/host-controller-interface-functional-specification.html): sections 5, 6.27 (supported-command bit positions), 7.1/7.3/7.4/7.7/7.8 (commands, masks, buffers, events and LE states).
- [Bluetooth Core 5.4, Vol 4 Part A: UART/H4 transport](https://www.bluetooth.com/wp-content/uploads/Files/Specification/HTML/Core-54/out/en/host-controller-interface/uart-transport-layer.html): packet-type and frame envelope.
- [Bluetooth Core 5.4, Vol 3 Part F: ATT](https://www.bluetooth.com/wp-content/uploads/Files/Specification/HTML/Core-54/out/en/host/attribute-protocol--att-.html): MTU, read/blob/write/command/error packet layouts.

The implementation and fixtures are original project code under GPL-3.0-or-later. The standard
names/numbers/layouts are interface facts; no spec text, Apple source, firmware, SDK or binary is
included in these files.
