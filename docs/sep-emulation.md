<!-- SPDX-License-Identifier: GPL-3.0-or-later -->

# Local software SEP / security-chip model

> Coordinator runtime update: The real Android worker now served an iOS IOKit/Mach client: standard160 and strong266 checks, plus original AKS compatibility66, all native exits0. This verifies the tested ephemeral software interfaces, not persistent user keybags, Apple UID/attestation, a full SEP firmware or hardware isolation. See [coordinator device-runtime results](device-runtime-results.md). Earlier build-agent statements below saying offline/not executed describe their earlier stage, superseded only for these exact tests; full-system/Apple-authentication boundaries remain.


`tools/sepemu` is an independent, dependency-free Go module implementing **real
local cryptographic operations**, not just a capability stub. It is an explicitly
opt-in **SOFTWARE_SIMULATED** model, not Apple's Secure Enclave or a hardware
confidentiality boundary. It does not authenticate to Apple, FairPlay, carriers,
or any other external service. It cannot make App Store, Apple ID, DRM, biometric
authentication, or CommCenter work merely by reporting that a chip exists.

## Safety and compatibility boundary

- `New(Config{})` and `sepemu` / `sepemu info` are **OFF**, locked, with no keys.
  Construction does not consume entropy; no listener, daemon, persistence,
  networking, radio access, or automatic device action is implemented.
- Everything is ephemeral process memory. There is no import/export API for raw
  AES keys or private scalars. Wrapping returns authenticated ciphertext;
  unwrapping returns a new opaque handle, not key material. P-256 public keys and
  local signatures are public outputs, never Apple certificates/attestations.
- `Info` always includes `source="SOFTWARE_SIMULATED"`,
  `hardwareProtected=false`, `AppleUIDKey=false`, `AppleAttestation=false`.
  `fmt` formatting of a model pointer redacts secret state; JSON of the model
  itself is `{}`. Use `Info()` for non-secret diagnostics.
- Keys and private scalars are never logged by the library or CLI. The CLI
  emits only fixed check names, booleans, limits and lifecycle information. It
  never emits a key, handle, signature, blob, public key, or user data.
- Owned secret byte buffers are cleared on delete/reset/off, on failed random
  acquisition and on abandoned unwrap. Go runtime/crypto/OS copies cannot be
  guaranteed erased. A debugger, compromised host, or code in this process may
  inspect secrets; **this is not hardware protection**.
- `OwnerID` is an adapter-assigned nonzero principal. It is **not authentication**.
  The same untrusted process holding this library can request any owner. A future
  kernel adapter must derive the owner from a trusted connection/process context,
  not a wire field, caller-chosen number, unverified PID or arbitrary open socket.
- `AllowTestUnlock=true` is the creator's explicit local test authorization.
  Only then can `UnlockForTesting()` change **this instance's** lock state.
  This does not verify a person/passcode, simulate biometric success, modify any
  host/guest passcode/TCC, or grant Apple authentication. It defaults to false.
- This module does not edit `kernel/iokit.cpp`, existing AppleKeyStore selectors,
  old `IDKW` envelopes, existing Data volumes, or iOS keybags. There is no migration
  or attempt to reinterpret/decrypt an existing keybag. The new wire magics are
  distinct, and `IDKW` inputs are rejected. Do not replace old keybag data with
  this ephemeral format.

## Functional API

Import path: `idroid.local/sepemu`. All methods on a model serialize operations
with one mutex; the Go model is process-local, **not a shared-arena/fork backend**.
Do not copy a model after construction. The model has no C ABI and is not
embedded into C++ shared memory. A separate [native core adapter](virtual-core-iokit.md)
now uses a private worker; its host integration is verified, actual guest ABI pending.

```go
m, err := sepemu.New(sepemu.Config{
    MaxKeys: 64, MaxDataBytes: 64 * 1024,
    AllowTestUnlock: false, // true only in an explicitly authorized local test
})
// Check err. Nothing is powered on yet.
err = m.PowerOn() // fresh lifecycle, powered but locked
// A local test with creator-authorized AllowTestUnlock may explicitly call:
// err = m.UnlockForTesting()

// owner MUST be derived by the trusted adapter; do not accept it from a guest.
h, err := m.GenerateAES256(owner, sepemu.Always)
wrapped, err := m.WrapKey(owner, sepemu.Always, h)
restored, err := m.UnwrapKey(owner, sepemu.Always, wrapped)
data, err := m.Encrypt(owner, sepemu.Always, restored, plaintext, callerAAD)
plaintext, err = m.Decrypt(owner, sepemu.Always, restored, data, callerAAD)

p, err := m.GenerateP256(owner, sepemu.Always)
public, err := m.PublicKeyP256(owner, sepemu.Always, p)
signature, err := m.SignP256(owner, sepemu.Always, p, message)
valid, err := sepemu.VerifyP256(public, message, signature)
// "valid" means only this public key verifies this message; no identity claim.

err = m.DeleteKey(owner, sepemu.Always, h)
err = m.Lock()
err = m.Reset() // destructive, new locked lifecycle; every old handle/blob fails
m.PowerOff()   // destructive/idempotent; never persists a key
```

The fragment is an API outline, not error-handling sample code: an adapter must
check every result before consuming an output. No import of model key material or ECDH operation
is exposed; the additional caller-data wrapping path below is separate. AES-256-GCM and P-256 generation/signature/verification are
implemented using Go's standard `crypto` packages only.

### Lifecycle and key classes

These classes are iDroid model identifiers, **not undocumented Apple keybag IDs**:

| Model state | `WhenUnlocked` (1) | `AfterFirstUnlock` (2) | `Always` (3) |
| --- | --- | --- | --- |
| OFF | rejected | rejected | rejected |
| Fresh powered/locked, before explicit test unlock | rejected | rejected | usable |
| Explicit creator-authorized test unlock | usable | usable | usable |
| Locked after first explicit test unlock | rejected | usable | usable |
| Reset / fresh power-on | old keys invalid; new keys locked | old keys invalid; new keys locked | old keys invalid; new keys usable |

`PowerOn()` is idempotent if already powered; it does not silently reset/unlock.
`Lock()` preserves first-unlock state. `Reset()` requires a powered model, removes
all handles, replaces the wrapping root/epoch, increments its generation, and
starts locked. Entropy failure during reset leaves the model OFF with old secrets
destroyed. `PowerOff()` is idempotent and preserves only the monotonic generation
counter. Fresh power-on requires fresh entropy and invalidates old envelopes.
Generation exhaustion fails closed. Another model instance cannot open a blob.

`DeleteKey()` frees capacity and clears that record's owned buffer. It invalidates
the handle, **not already wrapped copies**: such copies may still restore the key
within the same powered lifecycle. Use reset/off to revoke every existing blob.
Restored AES keys can decrypt data encrypted with the original key, provided the
owner, class, lifecycle and caller AAD are unchanged.

### Bounds and errors

- Defaults: 64 key records, 64 KiB user data and caller AAD. Configured hard maxima:
  1024 records and 1 MiB each for plaintext/AAD; zero selects defaults, negative
  or larger limits are rejected. Every key record is a 32-byte AES key/P-256 scalar.
- Handles contain 192 random bits plus a lifecycle generation, serialized as
  64 opaque hex characters. A collision gets at most eight retries and cannot
  replace an existing key. Every handle use checks owner and class.
- Every encrypted operation checks state, owner/class, key type and input sizes.
  No plaintext/handle is returned on authentication failure. Capacity errors do
  not commit a partial key. Wrong owner/class, locked/off, stale/malformed/tampered
  data and oversized arguments all reject explicitly.
- Nonces are 12 bytes: a fresh random 4-byte lifecycle prefix plus a serialized,
  monotonic 64-bit invocation counter. One mutex and one aggregate counter cover
  both data encryption and key wrapping. Restoring identical keys cannot cause
  a nonce reuse. The aggregate limit is `2^32` seals per lifecycle, then reset is
  required. No custom cipher, KDF, PRNG or signature algorithm is implemented.
- AES wrap and data encryption use **standard AES-256-GCM** with a 16-byte tag;
  this is not RFC 3394 AES-KW and does not claim Apple-format compatibility.
- P-256 generation uses `ecdsa.GenerateKey(elliptic.P256(), crypto/rand.Reader)`.
  Public keys are 65-byte SEC1 uncompressed points. Signing hashes a bounded
  message with SHA-256 and uses Go's standard deterministic RFC 6979 ECDSA
  (`PrivateKey.Sign(nil, digest, crypto.SHA256)`); signatures are ASN.1 DER.
  Verification is stateless public cryptography, not an unlock/authentication API.
- Random acquisition uses `crypto/rand.Reader`, with no public weak-reader
  injection or fallback. Tests alone replace the private reader to force partial
  errors/collisions. Go 1.26's standard `crypto/rand` may terminate the process on
  catastrophic OS entropy failure rather than return an error; the model does
  not weaken this fail-closed behavior. Go 1.26 ignores custom readers in some
  ECDSA functions; no production `GODEBUG=cryptocustomrand` setting is needed.

Stable Go sentinel errors (use `errors.Is`): `ErrOff`, `ErrLocked`,
`ErrTestUnlockDisabled`, `ErrInvalidInput`, `ErrInvalidHandle`, `ErrWrongOwner`,
`ErrWrongClass`, `ErrKeyType`, `ErrCapacity`, `ErrEntropy`, `ErrTampered`,
`ErrStale`, `ErrInternal`, `ErrUnsupported`. Some header mutations produce owner/class/stale errors
before GCM verification; all are rejection, never authentication success. A
future untrusted adapter should avoid exposing detailed owner-existence oracles.

## Optional standard RFC 3394 caller-data wrapping

The additional `WrapDataRFC3394(owner, accessClass, domain, data)` and
`UnwrapDataRFC3394(owner, accessClass, domain, wrapped)` methods implement the
standard [RFC 3394 AES Key Wrap](https://www.rfc-editor.org/rfc/rfc3394.html)
index-based algorithms using Go `crypto/aes`. All six public numeric NIST
known-answer vectors from RFC 3394 sections 4.1–4.6 are tested, including the
256-bit KEK / 256-bit data vector. The model always uses a **256-bit KEK**.

- Only caller-provided data is wrapped/unwrapped. This API does not expose any
  model-generated key, private scalar, wrapping root or KEK; none is printed.
- The output is exactly `dataLen + 8`: **32 bytes -> 40 bytes**. There is no
  fabricated Apple/IDKW header or firmware key. It is not the GCM envelope below.
- Data must be at least 16 bytes and a multiple of 8; wrapped input must be at
  least 24 bytes and a multiple of 8. Unsupported lengths return
  `ErrUnsupported`; configured data bounds still apply. RFC 5649 padding and
  short-input fallback are deliberately unsupported, never silently invented.
- `WrappingDomain` is a nonzero **adapter-defined** context ID. It can bind
  distinct already-known external class IDs (e.g. 7 versus 6) without assuming
  their Apple lock-policy semantics. `accessClass` is separately one of this
  model’s three lock classes. The trusted adapter must decide that policy based
  on verified evidence, and must not let a caller select a more permissive one.
- KEKs are derived internally by standard Go `crypto/hkdf` (HKDF-SHA256), using
  the ephemeral root and epoch, a versioned iDroid-only domain separator, and
  the full owner/accessClass/wrappingDomain/generation tuple. No custom KDF is
  invented. Each context has a separate KEK; derived buffers are cleared after
  the operation. The process-local mutex protects root/lifecycle access.
- Wrong owner, access class or domain uses a different KEK and fails the
  constant-time default-IV integrity check without returning data. Reset/off
  destroys the root; generation additionally separates keys if test entropy
  repeats. Headerless RFC 3394 failures return `ErrTampered`, not `ErrStale`.
- This format is **deterministic** within a context (data equality is visible)
  and provides RFC 3394’s **64-bit integrity check**, not a 128-bit GCM tag.
  It is intended only for an explicit, verified narrow adapter requiring that
  shape, never as a fallback for existing IDKW data or arbitrary Apple selectors.
  Prefer GCM for the new model’s own envelopes. Standard cryptographic rejection
  has the RFC’s stated integrity bound, not an absolute hardware guarantee.
- RFC 3394 operations are bounded temporary work and do not create persistent
  key records or a per-caller unbounded KEK cache. The same default-OFF, explicit
  lock policy, owner-trust limitations and no-server constraints apply.

```go
// For a verified future adapter only: owner/accessClass are trusted context.
wrapped, err := m.WrapDataRFC3394(owner, sepemu.Always, sepemu.WrappingDomain(7), data32)
original, err := m.UnwrapDataRFC3394(owner, sepemu.Always, sepemu.WrappingDomain(7), wrapped)
// Calling with domain 6 must fail integrity even with the same owner/accessClass.
```

All six known-answer vectors, every 40-byte ciphertext mutation, wrong contexts,
unsupported/bounded lengths, deterministic behavior, reset/off/cross-instance
rejection, repeated test entropy, HKDF domain separation and concurrent reset
are tested. The CLI selftest includes six RFC 3394 checks (33 checks in total).
No existing AppleKeyStore selector or IDKW/Data/keybag is changed by this module.

## iDroid-only authenticated envelopes (v1)

All multi-byte integers are big-endian; unknown version/kind/class/reserved values
are rejected. The 40-byte header is authenticated AAD, not encrypted metadata:

| Offset | Length | Meaning |
| --- | --- | --- |
| 0 | 4 | `SSEK` for wrapped key; `SSED` for encrypted user data |
| 4 | 1 | Version: 1 |
| 5 | 1 | Kind: AES-256=1, P-256=2; data envelopes require AES-256 |
| 6 | 1 | iDroid key class: 1/2/3 |
| 7 | 1 | Reserved: zero |
| 8 | 8 | Monotonic model generation |
| 16 | 16 | Random ephemeral model epoch |
| 32 | 8 | Adapter-bound owner |
| 40 | 12 | GCM nonce |
| 52 | variable | Ciphertext followed by 16-byte GCM tag |

`SSEK` is exactly **100 bytes**: internally generated 32-byte key material is
encrypted under an ephemeral model wrapping root. `SSED` is `68 + plaintextLen`
bytes, bounded by configured data capacity, and encrypted under an internal AES
key. Its AAD is the fixed header followed by the exact caller AAD. Neither format
is persistent, portable across models, compatible with `IDKW`, or a firmware
keybag format. Altering generation/epoch cannot make old ciphertext current:
these fields are authenticated, and reset additionally replaces the root.

## Offline build and verification

Run **inside WSL**, from the new repair tree. No external Go dependency, download,
firmware input, Android device, `adb`, or change to the old performance tree is
needed. All outputs below are in the existing ignored `build/` directory.

```sh
cd /home/wymk/idroid/fix-connectivity-v071/tools/sepemu
GO=/home/wymk/idroid/fix-connectivity-v071/build/toolchains/go/bin/go
export GOTOOLCHAIN=local GOPROXY=off GOSUMDB=off
"$GO" version # verified: go1.26.12 linux/amd64
"$GO" test -count=1 -cover ./...
"$GO" vet ./...
CC=/usr/bin/gcc CXX=/usr/bin/g++ "$GO" test -race -count=10 ./...
"$GO" test -run='^$' -fuzz=FuzzUnwrapEnvelope -fuzztime=15s -parallel=2
"$GO" test -run='^$' -fuzz=FuzzDecryptEnvelope -fuzztime=15s -parallel=2
"$GO" test -run='^$' -fuzz=FuzzRFC3394Envelope -fuzztime=15s -parallel=2
mkdir -p ../../build/sepemu
"$GO" build -trimpath -o ../../build/sepemu/sepemu-host ./cmd/sepemu
GOOS=android GOARCH=arm64 CGO_ENABLED=1 \
CC=/home/wymk/.cache/idroid-offline-toolchains/android-ndk-r29/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android29-clang \
"$GO" build -trimpath -buildmode=pie \
  -o ../../build/sepemu/sepemu-android-arm64 ./cmd/sepemu
file ../../build/sepemu/sepemu-android-arm64
readelf -h -l ../../build/sepemu/sepemu-android-arm64
../../build/sepemu/sepemu-host info
../../build/sepemu/sepemu-host selftest
```

Verified locally: unit tests pass (library **93.8%**, CLI **85.0%** statement
coverage), `go vet` passes, `-race -count=10` passes, all three 15-second fuzz targets
pass, and the host CLI passes all **33** checks. Android output is an ELF64
**AArch64 PIE**, dynamically linked with interpreter `/system/bin/linker64` and
64-KiB load-segment alignment. It has been **built/inspected, not executed on a
phone**. No kernel adapter, guest AppleKeyStore integration or end-to-end iOS
authentication result is claimed.

Tests cover every wrapped-key/data-envelope byte mutation, all truncations,
extensions, wrong owner/class/key/AAD, bad P-256 signatures/public keys, actual
standard-crypto interoperability, restored AES/P-256 keys, capacity/delete,
partial entropy failure, collision retry bounds, repeated test entropy across
reset, off/lock/after-first-unlock transitions, reset/cross-instance staleness,
nonce/generation ceilings, secret-redacted formatting, CLI default OFF/argument
rejection and concurrent lifecycle operations.

### CLI JSON and exit status

The default `info` and explicit `selftest` commands retain their JSON behavior.
Exit 0 means successful info/all checks pass; exit 1 means selftest/output failure;
exit 2 means unsupported command/arguments. Results are one JSON object per run.
A separate, explicitly requested [ISSP private-worker mode](sep-private-protocol.md)
now serves a trusted parent's inherited anonymous channel. It opens no network or
named service and is not a public authenticated server. Its private protocol can
return opaque handles, caller-data wrapping outputs, public keys and signatures,
never raw model-generated key/private scalar material. The default CLI still emits
only non-secret information/check booleans. Test unlock requires its independent
explicit flag; it is not PIN/biometric/person authentication.

Default output:

```json
{"schemaVersion":1,"operation":"info","info":{"source":"SOFTWARE_SIMULATED","hardwareProtected":false,"AppleUIDKey":false,"AppleAttestation":false,"powered":false,"locked":true,"firstUnlock":false,"testUnlockAuthorized":false,"generation":0,"keyCount":0,"maxKeys":64,"maxDataBytes":65536}}
```

Selftest report schema (the `checks` array has 33 fixed entries; abbreviated here):

```json
{"schemaVersion":1,"operation":"selftest","passed":true,"info":{"source":"SOFTWARE_SIMULATED","hardwareProtected":false,"AppleUIDKey":false,"AppleAttestation":false,"powered":false,"locked":true,"firstUnlock":false,"testUnlockAuthorized":true,"generation":2,"keyCount":0,"maxKeys":8,"maxDataBytes":1024},"checks":[{"name":"construct","passed":true},{"name":"default_off","passed":true},{"name":"tamper_reject","passed":true},{"name":"reset_stale_blob_reject","passed":true},{"name":"off_reject","passed":true}]}
```

The selftest's `testUnlockAuthorized=true` is restricted to its fresh local
instance; it is powered off/cleared before returning. It is not biometric success.

## Implemented private core adapter and remaining gates

The [native core adapter](virtual-core-iokit.md) and [ISSP v1 worker](sep-private-protocol.md)
are implemented, not merely a draft. The public guest C wire has no owner/PID;
trusted native broker metadata is carried only in the private 48-byte header.
Frames are bounded at 1024 bytes, with strict statuses, exact shapes and no
resynchronization/replay after an uncertain accepted operation.

The native parent holds an anonymous socketpair/exact protected descriptor;
ordinary guest BSD/dup/SCM_RIGHTS cannot directly use it, and fork/exec keep the
native endpoint. All five control operations are creator-only. The independent
local test-unlock option defaults false. Death/corruption permanently poisons
this ephemeral profile rather than silently creating a different key lifecycle.

The same guest C sequence has passed host IOKit-facade -> production dispatcher ->
real Go worker tests (160/164 checks), with actual RFC3394 and virtual baseband
AT/PDP/ICMP data. Separate production host fixtures, race/sanitizer tests and
OpenSSL independent public-signature verification passed. These are not physical
guest/Mach/public-framework ABI or Apple authentication results.

Both services are explicitly iDroid-owned and source-labelled. Default kernel
behavior and old IDKW data remain unchanged. An optional stateless-test-only
known AKS 10/11 branch can exercise RFC3394; it is not a real-keybag migration or
full SEP firmware implementation. Every core profile rejects initial launchd,
including normal resolvable aliases. This is a misuse guard, not a guarantee
against malicious wrappers/native guests.

Remaining gates: online authorized device execution, original IOKit/Security
callbacks, per-guest/lifecycle identity validation beyond native PID, and any
carefully designed persistence/migration before real data use. The current
worker is ephemeral; reset/off/death destroys keys. Hardware isolation, Apple
UID/attestation/DRM and carrier authentication remain unsupported. Do not replace
or rewrap real keybags or claim hardware protection from host tests.
