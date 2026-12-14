# Opt-in software SEP and virtual baseband IOKit services

> Coordinator runtime update: Real iOS guest runs on PJZ110 passed default absence 11, software 160 and strong 266 checks with native exit 0. The strong run exercised actual iOS Security/P256 and owner-fork behavior. This is not daily launchd/CommCenter integration or physical Apple/enterprise identity. See [coordinator device-runtime results](device-runtime-results.md). Earlier build-agent statements below saying offline/not executed describe their earlier stage, superseded only for these exact tests; full-system/Apple-authentication boundaries remain.


These are iDroid-owned **software simulations**, not Apple SEP hardware, a real
cellular modem, or a CommCenter/QMI provider. Default boot and AppleKeyStore/Data
paths are unchanged. No service is published unless explicitly enabled.

## Start only a stateless test

```
ikernel --root ROOT --scratch SCRATCH --virtual-core-devices \
  --sep-worker /absolute/native/path/sepemu-host /usr/local/bin/virtual-core-smoke \
  --expect-enabled
```

On Android use the separately built Android worker, not the host executable.
The worker path is an explicit native executable path, not a guest-root path. All core profiles are stateless experimental tests: initial launchd is refused, including basename/repeated-slash and resolvable guest-symlink aliases. This prevents reasonable accidental misuse, not malicious wrappers.
Add **both** `--allow-test-unlock` to ikernel and `--expect-test-unlock` to the
smoke only when deliberately testing local synthetic unlocking. Authorization is
off by default, even with `--virtual-core-devices`. Boot always starts locked.
The test method is not passcode/biometric authentication and changes no real
host/guest security state. No install, radio, Data-volume write or device command
is needed by this implementation. The root agent owns any later device smoke.

Registry services are `iDroidSoftwareSEP` and `iDroidVirtualBaseband`, each with
its own `...UserClient`. Public IOService matching/open and synchronous
IOConnectCallStructMethod are used. Open type must be zero. No scalar parameters,
async methods or OOL outputs are accepted. No existing Apple registry node is
replaced, and no Apple private selector is guessed. Neither bluetoothd, Maps nor
CommCenter automatically consumes these self-owned APIs.

## Owned C wire API

`kernel/virtual_core_devices.hpp` is the single wire definition shared with the
guest smoke. Version 1 is little-endian with natural eight-byte alignment, only
fixed-width scalar fields and arrays. Each header is `{version=1,size=sizeof(T)}`.
Request and output sizes are exact; unused array bytes and reserved fields must
be zero. No pointer, native model layout, owner or PID appears in a request.

SEP selectors:

| Selector | Input | Output / behavior |
|---|---|---|
| 0 Info | header (8) | info (80), truthful software source/state |
| 1 Boot, 2 Off, 3 Lock, 4 TestUnlock, 5 Reset | header | info; **creator only** |
| 6 Wrap, 7 Unwrap | SEP request (432) | SEP reply (344), RFC 3394 |
| 8 P256Generate | request | opaque 64-byte lowercase ASCII-hex handle + SEC1 public key |
| 9 P256Public | request with handle | 65-byte SEC1 public key |
| 10 P256Sign | request with handle/message | SHA-256-message ECDSA DER signature |
| 11 P256Verify | request with handle/message/signature | one byte 0/1; verifies owned key |
| 13 Destroy | request with handle | empty reply payload |

Selector 12 is reserved/unsupported (no ECDH in this version). Crypto access
classes 1/2/3 mean WhenUnlocked/AfterFirstUnlock/Always **within this model**.
Wrap requires a nonzero domain, input 16..256 bytes divisible by eight, and
returns input+8; unwrap accepts 24..264 and returns input-8 after integrity
checking. Domain is otherwise zero. Generate takes no handle/data/signature;
Public and Destroy take only a handle. Sign messages are at most 256 bytes;
Verify messages are at most 180, DER signatures 1..72. Keys are per native PID.
Private key material never enters the kernel arena or guest wire output.

Baseband selectors:

| Selector | Input | Output / behavior |
|---|---|---|
| 0 Info | header | info (72); initially disabled |
| 1 Enable | enable (32) | info; explicit SIM/ICMP profile, TEST-NET addresses |
| 2 Stop, 3 Reset | header | info; reset discards queues/increments session |
| 4 ATSubmit | AT (176) | header; one bounded complete AT command |
| 5 OutputPoll | header | output (544); response or explicit synthetic URC |
| 6 TestSIM, 7 TestRegistration | test (16) | info; **explicit test inputs**, not network events |
| 8 PacketSubmit | packet (608) | header; bounded TEST-NET IPv4 ICMP echo only |
| 9 PacketPoll | header | packet (608), synthetic reply/session/source |

Enable/Stop/Reset/TestSIM/TestRegistration are creator-only. AT and packet
operations are bounded and serialized; their source must be SIMULATED (1).
Registration never happens automatically after CFUN/SIM insertion. Queue-full
input is not consumed; malformed or unsupported AT may queue ERROR without
changing state. Poll validates output size before popping. Packet requests use
the current non-recycled session and active PDP context. Nothing is forwarded to
a real network and no operator authentication, IMEI/IMSI identity, SMS or call is
simulated. See `docs/virtual-baseband.md` for the model's exact AT subset.

Errors are actual IOReturn failures, not success with empty fabricated output:
BadArgument `e00002c2` (including domain/integrity/stale/invalid handle),
Unsupported `e00002c7`, NotReady `e00002d8` (off/locked/state), NotPrivileged
`e00002c1` (owner/control/test authorization), NoResources `e00002be`, Underrun
`e00002e7`, Error `e00002bc` (entropy/worker/channel failure). False verification
is a successful operation returning zero, not authentication success.

## Native-private worker and fork semantics

Initialization occurs after shm init and before host threads or guest forks.
There is one unnamed `AF_UNIX SOCK_STREAM|SOCK_CLOEXEC` socketpair, no listening
socket/path or public worker service. The parent uses `F_DUPFD_CLOEXEC` starting
at fileport's 2000 floor, registers **only that allocated endpoint**, and the
child dup2s its endpoint to stdin/stdout, closes other non-stdio descriptors and
execs the explicit worker with its native creator PID. ISSP v1 uses the separate
48-byte LE protocol documented in `docs/sep-private-protocol.md`.

Native getpid derives every per-key owner. Creator PID is separately stored and
checked for all five SEP controls and baseband lifecycle/test controls; a guest
cannot supply/replace either value. The Modem and lock live in the shared arena.
A process-shared lock serializes each complete SEP exchange across forks, with
shared monotonically bounded request IDs. MSG_NOSIGNAL/nonblocking I/O/poll have
one absolute two-second deadline, fixed frame bounds and exact echoed field
validation. EOF/death/partial/error/invalid reply permanently poison the profile;
there is no retry, automatic restart or fake success. An in-flight marker detects
an owner death during an exchange when the shared lock recovers.

The exact endpoint is included in fileport's is_endpoint set so manual guest exec
preserves it, and ordinary Darwin close/dup-source/dup-target/read/write/vector/
socket/ioctl/filesystem/fileport calls reject it. The immutable local descriptor
copy in SCM_RIGHTS conversion rejects transfer; `/dev/fd/N` exact aliases are
also rejected. Other descriptors above 2000 remain usable. Native code still owns
this fd; **iDroid is not a malicious native-guest confidentiality/hardware security
boundary**, and this API hygiene must not be described as one. Software source,
HardwareProtected=false and AppleCredentials=false are always retained. No real
Apple UID, device identity, attestation, persistent key or DRM capability exists.

## Optional narrow AppleKeyStore compatibility test

`--software-sep-test` requires core devices plus the explicit worker. All core
profiles reject initial launchd. Use only stateless in-memory tests, never a real system keybag:
ephemeral keys disappear on reset/off/exit. Known synchronous selector 10/11
signatures only (two scalar inputs, original scalar class as nonzero domain;
wrap32->40 with one scalar output, unwrap40->32 with none) delegate to RFC3394
using Always class 3 and the native owner. Exact old IDKW magic/class envelopes
continue through the unchanged legacy reader. The flag is not on by default and
does not model selector 7/17 passcode state or any other Apple SEP selector. It is
not a full Apple SEP implementation. No appData/old keybag migration is attempted.

## Reproducible offline validation

From the independent v071 tree:

```
mkdir -p build/core-iokit
g++ -std=c++20 -O2 -Wall -Wextra tests/host/virtual_core_devices_test.cpp \
  kernel/virtual_core_devices.cpp -pthread -o build/core-iokit/host-test
timeout 20s build/core-iokit/host-test "$PWD/build/sep-worker/sepemu-host"
g++ -std=c++20 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
  tests/host/virtual_core_devices_test.cpp kernel/virtual_core_devices.cpp \
  -pthread -o build/core-iokit/host-test-sanitized
ASAN_OPTIONS=detect_leaks=0 timeout 30s build/core-iokit/host-test-sanitized \
  "$PWD/build/sep-worker/sepemu-host"
cmake -S . -B build/core-iokit/android-make -G "Unix Makefiles" \
  -DCMAKE_TOOLCHAIN_FILE=/home/wymk/.cache/idroid-offline-toolchains/android-ndk-r29/build/cmake/android.toolchain.cmake \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DCMAKE_BUILD_TYPE=Release
cmake --build build/core-iokit/android-make -j6
```

The host harness runs production core/ISSP code and the real separately-execed
Go worker. It replaces arm64-specific shared-arena allocation/lock with host
shared mmap/futex wrappers and uses the same portable exact endpoint registry
implementation as production fileport. It is not an iOS/MIG ABI runtime test.
Both allow=false (113 checks) and allow=true (116) profiles passed, including
concurrent fork calls/owner denial, wrap/unwrap/domain/tamper/reset, P256 real
sign/verify, bounded AT/PDP/IPv4 loopback and poisoned-channel behavior. The
transport/default harness passed 27 checks (partial writes, bad echo, oversized
response and timeout). ASan+UBSan passed the same runs. Counts include inherited
pre-profile checks and are not a single summed check count. The complete static
Android arm64 kernel compiled and linked successfully in the isolated build
directory, without changing the root's connectivity build. Guest Mach-O compilation
and host shims are separate evidence; physical guest/MIG runtime remains pending
while ADB is offline.
