<!-- SPDX-License-Identifier: GPL-3.0-or-later -->

# ISSP v1: software SEP private-parent worker

> Coordinator runtime update: The Android private worker and production dispatcher were exercised by a real iOS guest over IOKit/Mach: core standard 160 checks and strong 266 checks, native exits 0. Strong includes actual iOS Security public verification and owner fork, not Apple identity or hardware isolation. See [coordinator device-runtime results](device-runtime-results.md). Earlier build-agent statements below saying offline/not executed describe their earlier stage, superseded only for these exact tests; full-system/Apple-authentication boundaries remain.


This is an **iDroid-owned, SOFTWARE_SIMULATED**, in-memory helper protocol. It is
not an Apple SEP protocol, an authenticated public service, or a hardware security
boundary. HardwareProtected, AppleUIDKey and AppleAttestation remain **false**.
No Apple UID/attestation, private scalar/key export, PIN/biometric/person
authentication, DRM, vendor credential, keybag, Data volume or migration is used.
The existing standard-crypto model is unchanged.

## Explicit launch and trust

Default `sepemu`, `sepemu info` and `sepemu selftest` retain their existing JSON
behavior. Only this separate invocation enables a worker:

```sh
sepemu --private-worker --broker-owner PID [--allow-test-unlock]
```

The trusted native kernel parent creates an **unnamed AF_UNIX SOCK_STREAM
socketpair**, duplicates its worker endpoint to stdin/stdout and executes this
binary. The CLI requires both descriptors to be anonymous pipes or empty-path
AF_UNIX stream sockets (Go Linux normalizes an empty socket path to the at-sign). It
rejects TTYs, regular files, directories, named FIFOs/Unix sockets, IP sockets,
datagrams, missing or closed descriptors. These checks narrow descriptor types;
they are not proof that the parent created a socketpair. It does not create,
bind, connect, discover or listen on any network/named socket, nor open a key file.
Descriptor-type checks are **not peer authentication**; the parent must not
expose/forward these descriptors or raw frames to guests. Inherited anonymous
pipes are also suitable for a trusted parent's tests.

`--broker-owner` is required and is a positive decimal PID through 2147483647.
The request owner is trusted **native broker metadata**, not any public guest
request or guest-supplied PID. The parent derives/binds it from its own trusted
process context and protects the channel. PID alone has process-reuse limitations;
the adapter must enforce its lifecycle and native access policy. A compromised
parent/process/host can inspect or forge this state: this is not hardware security.

Boot, Off, Lock, Reset and TestUnlock all require the exact explicitly configured
broker owner, and the native adapter applies the same creator/admin policy. Info
and owner-bound crypto operations may serve other native-derived principals.
This prevents other clients changing shared lock/power state. TestUnlock additionally
requires the independent explicit `--allow-test-unlock`; this only unlocks this
fresh model for testing, never authenticates a human/PIN/biometric.

The model starts **OFF and locked**, with zero keys. All state exists only in one
worker's memory. Off/reset/death/exit invalidates secrets and handles. EOF/error
cleanup performs best-effort clearing; Go/runtime/OS copies are not guaranteed
erased. The parent must not silently replay a possibly accepted operation after
timeout, partial response or worker death. Every new worker is a new lifecycle.

## Frame layout (frozen v1)

All integers are **little-endian**, with no native alignment or JSON dependency.
Each frame is exactly its 48-byte header plus `handleLength + dataLength` bytes.
Both request and response **total lengths are at most 1024 bytes**.

| Offset | Type/size | Field |
| --- | --- | --- |
| 0 | bytes[4] | ASCII `ISSP` |
| 4 | u16 | Version, exactly 1 |
| 6 | u16 | Operation |
| 8 | u64 | Nonzero request ID, echoed by response |
| 16 | u64 | Nonzero trusted native owner, echoed |
| 24 | u32 | Model access class, echoed |
| 28 | u32 | Opaque wrapping domain, echoed |
| 32 | u16 | Handle length, at most 64 |
| 34 | u16 | Data length, bounded by frame and operation |
| 36 | u32 | Request status exactly zero; response status enum |
| 40 | u64 | Reserved, exactly zero |
| 48 | bytes[handleLength] | Opaque handle (not a bearer credential) |
| following | bytes[dataLength] | Operation data |

Handles are exactly **64 lowercase ASCII hex characters** for operations that
use them; they are not binary raw key material. Possessing a handle does not
override owner/class checks. The worker echoes only header metadata, not request
body, on errors. **Any nonzero status has empty handle and data**.

Classes 1/2/3 are only the software model's WhenUnlocked / AfterFirstUnlock /
Always access policy. They are **not physical Apple protection classes**. Wrapping
domain is a nonzero opaque uint32 context: 7 and 6 select different contexts, not
guessed Apple policy. The native adapter must decide class from verified policy;
it must not trust a guest to choose a more permissive class.

## Operations and exact successful response shapes

For Info/Boot/Off/Lock/TestUnlock/Reset: class=domain=0 and no handle/data. For all
crypto operations: class is 1..3. Only Wrap/Unwrap have nonzero domain; all P-256
operations require domain=0.

| Op | Name | Request body | Successful response |
| --- | --- | --- | --- |
| 1 | Info | empty | empty handle, data64 below |
| 2 | Boot | empty, broker owner | empty; power-on is idempotent, remains locked |
| 3 | Off | empty, broker owner | empty; destructive/idempotent |
| 4 | Lock | empty, broker owner | empty; preserves first-unlock history |
| 5 | TestUnlock | empty, broker owner + explicit launch flag | empty |
| 6 | Reset | empty, broker owner | empty; requires powered model, new locked lifecycle |
| 7 | WrapDataRFC3394 | empty handle, data16..256, multiple of 8 | empty handle, data=input+8 (32→40) |
| 8 | UnwrapDataRFC3394 | empty handle, data24..264, multiple of 8 | empty handle, data=input−8, only after integrity check |
| 9 | GenerateP256 | empty | handle64, empty data |
| 10 | SignP256 | handle64, message0..256 | empty handle, ASN.1 DER signature up to72 |
| 11 | PublicKeyP256 | handle64, empty data | empty handle, 65-byte SEC1 uncompressed point |
| 12 | DeleteKey | handle64, empty data | empty |
| 13 | VerifyOwnedP256 | handle64, verification body below | empty handle, exactly one byte 0 or 1 |

Sign hashes the bounded message with SHA-256 and invokes the model's existing
standard P-256 signer. Verify first obtains the public key under the actual
owner/class/handle checks and calls existing public verification. Its data is:
`u16 messageLength, u16 signatureLength, message, DER signature`, exactly their
combined length; message0..180, signature1..72, total at most256. A successful
byte0 means an invalid cryptographic signature, **not authentication failure or
success of a person/vendor identity**. No ECDH/private-export operation is added.

The RFC3394 output wraps only original **caller-supplied data**, never a
model-generated AES key/scalar/root/KEK. Wrong owner/class/domain/tamper/reset
ciphertexts reject; the headerless RFC3394 format cannot distinguish lifecycle
staleness, so reset ciphertext rejection is Tampered rather than Stale. Standard
RFC3394 deterministic equality leakage and 64-bit integrity bound still apply.

### Info data (exactly 64 bytes)

| Offset | Type | Meaning |
| --- | --- | --- |
| 0 | bytes[32] | ASCII `SOFTWARE_SIMULATED`, zero-padded |
| 32 | u8 | HardwareProtected, always 0 |
| 33 | u8 | AppleUIDKey, always 0 |
| 34 | u8 | AppleAttestation, always 0 |
| 35 | u8 | Powered, 0/1 |
| 36 | u8 | Locked, 0/1 |
| 37 | u8 | FirstUnlock, 0/1 |
| 38 | u8 | TestUnlockAuthorized, 0/1 (launch authorization only) |
| 39 | u8 | Reserved, 0 |
| 40 | u64 | Generation |
| 48 | u32 | Current key count |
| 52 | u32 | Max keys, 64 |
| 56 | u32 | Max caller data, 256 |
| 60 | u32 | Max messages per process, 65536 |

## Status and stream behavior

| Value | Status |
| --- | --- |
| 0 | OK |
| 1 | BadFrame (reserved adapter framing status; worker terminates malformed framing instead) |
| 2 | Unsupported (unknown op or unsupported RFC3394 length) |
| 3 | InvalidInput |
| 4 | PoweredOff |
| 5 | Locked |
| 6 | TestUnlockDisabled |
| 7 | InvalidHandle (also deleted/reset stale handles) |
| 8 | WrongOwner |
| 9 | WrongClass |
| 10 | KeyType |
| 11 | Capacity |
| 12 | Entropy |
| 13 | Tampered |
| 14 | Stale (existing model sentinel; not distinguishable for headerless RFC3394) |
| 15 | Internal |

Partial header/body reads and writes are supported with strict full-frame loops.
EOF before a new header is clean exit0. EOF anywhere within a header/body, corrupt
magic/version/reserved, oversized total length/handle, transport error or
zero-progress write is terminal exit1 with model cleanup. There is **no resync,
fake success, automatic retry or error log on stdout**. Since corrupt framing
cannot provide reliable echo metadata, the worker sends no response to it.

A complete well-framed request with bad owner/ID/status/operation arguments or
model errors receives the explicit status and the stream continues. A maximum of
65536 complete requests is processed (errors count too); a 65537th complete frame
receives Capacity then the worker exits1. Requests are sequential, with no
unbounded queue, owner map, KEK cache or key count. The native adapter must impose
bounded timeouts/backpressure; a pipe/socket descriptor alone does not add them.

## Cross-language golden vectors

These contain only fixed metadata and public test data. Runtime RFC3394 outputs
are intentionally not fixed: the model root is fresh standard OS entropy.

Info request, requestID=`0x0102030405060708`, owner42:

```text
495353500100010008070605040302012a00000000000000000000000000000000000000000000000000000000000000
```

Its default OFF/locked/no-test Info response:

```text
495353500100010008070605040302012a00000000000000000000000000000000004000000000000000000000000000534f4654574152455f53494d554c4154454400000000000000000000000000000000000001000000000000000000000000000000400000000001000000000100
```

Wrap32 request, ID2, owner42, model class3, opaque domain7, data00..1f:

```text
495353500100070002000000000000002a00000000000000030000000700000000002000000000000000000000000000000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f
```

Off ID3, owner43 with configured broker42: WrongOwner response:

```text
495353500100030003000000000000002b00000000000000000000000000000000000000080000000000000000000000
```

## Reproducible offline validation

Run in the independent WSL repair tree, never the old repository/phone. Outputs
are ignored `build/sep-worker`, separate from the original model's outputs:

```sh
cd /home/wymk/idroid/fix-connectivity-v071/tools/sepemu
GO=/home/wymk/idroid/fix-connectivity-v071/build/toolchains/go/bin/go
export GOTOOLCHAIN=local GOPROXY=off GOSUMDB=off
"$GO" test -count=1 -cover ./...
"$GO" vet ./...
CC=/usr/bin/gcc CXX=/usr/bin/g++ "$GO" test -race -count=10 ./...
"$GO" test -run='^$' -fuzz=FuzzRPCFrame -fuzztime=15s -parallel=2
"$GO" test -run='^$' -fuzz=FuzzRPCWorker -fuzztime=15s -parallel=2
mkdir -p ../../build/sep-worker
"$GO" build -trimpath -o ../../build/sep-worker/sepemu-host ./cmd/sepemu
GOOS=android GOARCH=arm64 CGO_ENABLED=1 \
CC=/home/wymk/.cache/idroid-offline-toolchains/android-ndk-r29/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android29-clang \
"$GO" build -trimpath -buildmode=pie \
  -o ../../build/sep-worker/sepemu-android-arm64 ./cmd/sepemu
file ../../build/sep-worker/sepemu-android-arm64
readelf -h -l ../../build/sep-worker/sepemu-android-arm64
../../build/sep-worker/sepemu-host selftest
```

Tests cover protocol golden bytes, all frame truncations, one-byte read/write,
malformed/oversized headers, unsupported ops, empty error payloads, actual
RFC3394/P256 operations, owner/class/domain/tamper/stale/lock/reset, key/message
ceilings and CLI pipe/socketpair versus regular-file/invalid-argument rejection.
Android compilation is **not phone execution** or end-to-end guest verification;
the native adapter and guest smoke have their own integration evidence.


## Verified results

The final offline test suite passed: library 94.6% statement coverage, CLI 90.2%.
Go vet and race tests with count=10 passed. Both 15-second RPC fuzz targets
passed again after the creator-only control policy was frozen (final runs:
4710 frame cases and 500961 stream cases; earlier runs also passed). The existing
selftest still passes all 33 checks with its fresh isolated model.

The actual built host executable, launched as a subprocess with one unnamed Unix
socketpair endpoint duplicated into stdin/stdout, passed 50 protocol assertions
across both independent test-unlock flag settings. Requests were sent in 3-byte
chunks. Checks include real RFC3394/P256 signing/owned verification, all five
creator-only controls, wrong owner/domain, key deletion/reset, EOF, partial-frame
exit1 and silence on stderr and outside framed stdout. These are host process
results, not just direct calls to the worker function.

The final Android binary is ELF64 AArch64 PIE with interpreter
/system/bin/linker64 and 64-KiB load-segment alignment. It was built/inspected,
not executed on an Android phone. No original repository, existing Data/keybag
or phone was changed by this task.
