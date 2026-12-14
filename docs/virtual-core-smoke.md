<!-- SPDX-License-Identifier: GPL-3.0-or-later -->

# Stateless software SEP / virtual baseband guest smoke

> Coordinator runtime update: This exact signed client now ran on the authorized PJZ110: default 11, standard software 160, and strong 266 checks; all native exits 0. The strong options were explicitly selected, including actual iOS Security verification and owner fork. See [coordinator device-runtime results](device-runtime-results.md). Earlier build-agent statements below saying offline/not executed describe their earlier stage, superseded only for these exact tests; full-system/Apple-authentication boundaries remain.


[The guest C client](../tests/guest/virtual_core_devices.c) uses the **public**
`IOServiceMatching`, `IOServiceGetMatchingService`, `IOServiceOpen`,
`IOConnectCallStructMethod`, `IOServiceClose` and `IOObjectRelease` APIs loaded
from the actual IOKit framework with `dlopen`/`dlsym`. It sends only the
[iDroid-owned v1 C wire](../kernel/virtual_core_devices.hpp), with compile-time
size/offset checks. It never serializes a C++ modem/crypto model, supplies an
owner/PID, or invents an Apple private selector. Function pointers are copied
from `dlsym` normally; no pointer stripping/re-signing or header patching occurs.

The test is intentionally ephemeral: synthetic keys/messages and RFC 5737 packet
bytes only; no files, Data/keybag/keychain writes, TCC/passcode changes, Apple
attestation/DRM/identity, real SIM/operator/radio, or external network traffic.
It does not boot `launchd` or prove that Apple daemons/CommCenter use these services.

## Modes and actual assertions

- Default / `--expect-disabled`: IOKit must load and both `iDroidSoftwareSEP` and
  `iDroidVirtualBaseband` must be absent. A missing framework is **failure**, not
  evidence of default absence.
- `--expect-enabled`: both services must match/open; initially the SEP is OFF and
  locked and the baseband is disabled. SEP source is `SOFTWARE_SIMULATED`, hardware
  protection and Apple credentials are false. Unknown selectors, bad versions,
  short outputs and nonzero unused request bytes reject.
- SEP: explicit boot remains locked; `WhenUnlocked` rejects; `Always` wraps the
  caller's synthetic 32 bytes to exactly 40 RFC 3394 bytes, unwraps the identical
  bytes, and rejects opaque domain 6 versus 7, ciphertext mutation and a pre-reset
  blob. Reset rotates generation, clears keys/first-unlock and relocks; OFF clears
  the ephemeral model. RFC 3394 is headerless: post-reset and tamper both map to
  `BadArgument`; the test does not demand an invented distinct stale-blob status.
- `--expect-test-unlock` additionally performs the **explicit test-only** unlock
  selector, then verifies `WhenUnlocked`, relock rejection and `AfterFirstUnlock`.
  This flag never authenticates a person or changes a guest/Android passcode.
  Without this flag the client requires worker info to report unlock unauthorized
  and verifies that the test-unlock selector rejects. The broker must obtain
  its authorization from its local creator, never a guest wire field.
- Baseband: explicit RFC 5737 echo fixture with SIM absent; CFUN, absent-SIM error,
  explicit virtual SIM, rejection of preregistration attach, three registration
  URCs and corresponding AT queries, visibly simulated operator, attach/PDP CID1,
  address query and a real queued IPv4/ICMP echo reply. It verifies addresses,
  checksums, odd payload, source/CID/session, eight-slot backpressure/empty poll,
  reserved-field and arbitrary-source rejection, detach/session staleness,
  reset/restored SIM absence and stop.
- `--p256` adds real owned P-256 generation/public/signature/verification/destruction
  and stale-handle rejection after reset. Crucially, it also imports the returned
  65-byte SEC1 point into **the actual iOS Security framework** using public
  `SecKeyCreateWithData` and independently verifies the DER signature with
  `SecKeyVerifySignature` and
  `kSecKeyAlgorithmECDSASignatureMessageX962SHA256`; changing the message must fail.
  CFData/CFNumber/dictionary objects are temporary, never keychain objects.
  Verification is local cryptography, not an Apple identity verdict.
- `--owner-fork` implies `--p256` and additionally opens a fresh public IOKit
  connection in a child created by public `fork`. The child's native identity must
  reject the parent's opaque key handle and creator-only reset. No authoritative
  owner is ever transmitted. This option also tests the guest's fork/Mach behavior;
  use an external deadline, and do not silently downgrade a failure to a pass.

Existing AppleKeyStore selectors / old IDKW envelopes are not touched by this
client. A separate opt-in `--software-sep-test` compatibility path, if implemented
by the broker, must be tested separately; it is not inferred from this owned wire
smoke and is not a launchd/Apple-authentication profile.

## Linux build (no SDK download)

[The isolated build script](../scripts/build-core-smoke-linux.sh) defaults to
independently written minimal public libc/dlfcn declarations and a text-only
libSystem import stub. These are not an Apple SDK or runtime implementation.
Only the project-owned client is linked; IOKit/CF/Security are dynamically loaded
on the guest, not substituted by the stub.

From the independent repair tree:

```sh
cd /home/wymk/idroid/fix-connectivity-v071
bash scripts/build-core-smoke-linux.sh
# Reproducible Linux client/signature negative tests as well:
CORE_SMOKE_HOST_TESTS=1 bash scripts/build-core-smoke-linux.sh
```

Inputs default to the already available NDK r29 Clang 21, LLD 24 and normally built
ldid under `build/round1-dns-build/`. Nothing there is rewritten. All generated
interfaces, objects, binary, metadata and validation reports go to the independent
ignored `build/core-smoke/` directory. `CORE_SMOKE_OUT` must stay under `build/`.
Overrides: `CORE_LLVM_BIN`, `CORE_LD64`, `LDID`, `CORE_SMOKE_TOOLS`, `CORE_IOS_MIN`.
An already legally authorized `IOS_SDK` plus `CORE_IOS_SDK_VERSION` is optional;
the script never downloads an SDK or accepts an agreement. See the existing
[DNS toolchain notes](dns-linux-build.md) for local LLD/ldid provenance.

Compilation uses `-Wall -Wextra -Werror -fptrauth-calls -fptrauth-intrinsics`.
The verifier requires exact ARM64E/PAC subtype **0x80000002**, MH_EXECUTE, iOS,
chained fixups, nonempty authenticated stubs/GOT, only libSystem as a linked
runtime, no entitlements/certificate signer, exact ad-hoc CodeDirectory flags 2,
and all code-page/special-requirement hashes. No manual subtype repair is used.

`build-report.json`, `virtual_core_devices.macho.txt`,
`virtual_core_devices.imports.txt`, `toolchain.txt` and `verify-signature.py`
accompany the binary. `CORE_SMOKE_HOST_TESTS=1` additionally records
`host-negative-report.json`. Its **19 offline cases passed**: absent fixture
client path, erroneous service presence/absence, forged hardware/Apple/source
claims, unexpected/missing test-unlock authorization, short output, bad header,
transport error, accepting an unknown selector,
bad CLI modes/arguments, missing framework, flipped code page, non-arm64e subtype,
cleared ad-hoc flags and output-path guard.

The Linux call shim intentionally does **not** emulate a successful backend. Its
absent fixture checks the client's default control flow; its negatives ensure the
client fails closed. These tests are not guest execution, public-framework ABI
validation or SEP/baseband integration results.

## Additional actual-model host verification

Optional, after the new private worker and core host fixtures are available:

```sh
CORE_SMOKE_HOST_TESTS=1 CORE_SMOKE_REAL_METHOD_TESTS=1 \
  bash scripts/build-core-smoke-linux.sh
# Override only if needed:
# CORE_SMOKE_WORKER=/absolute/path/to/new/sepemu-host ...
```

This compiles the **same guest C request sequence** for Linux and routes it
through the production core dispatcher/ISSP and the **actual Go private worker**.
Only IOKit matching/open and the shared-arena host lock/allocation are fixtures;
the backend is not a canned reply implementation. It reuses the portable fixtures
in `tests/host/virtual_core_devices_test.cpp` without changing that file.

The new worker is `build/sep-worker/sepemu-host`, **not** the old info-only
`build/sepemu/sepemu-host`. The first attempt with the old binary correctly failed
initialization; using the new verified worker passed **160 checks** with test
unlock unauthorized and **164 checks** with explicit authorization. RFC3394,
AT/registration/PDP, actual ICMP replies, queue pressure and reset/stale rejection
all passed through real models. Results and worker hash are recorded in
`build/core-smoke/real-method-report.json`.

These are **host-facade results, not guest IOKit/Mach ABI results**. The P256
Security-framework and owner-fork guest options are not run in this host variant;
there is no fake Security implementation or fallback crypto verifier. The signed
arm64e guest artifact is unchanged by these extra tests.

## Coordinator-only guest execution

Device execution is **not done by this build agent**. The coordinator must first
confirm authorized online ADB, stage only the project-owned binary and native
private worker with hash checks, use the existing prepared root, and allocate a
**new unique scratch arena for every run**. Never use generic shell-target
`run.sh`, replace/install an APK, prepare Data, stop the existing iOS, or start
`launchd` for this test. The worker path is an absolute **native Android** executable
path; the guest path is inside the prepared iOS root. The broker, not the guest,
starts its private worker; do not launch an unauthenticated listener.

Exact argument shapes (variables are the coordinator's already-verified paths):

```sh
# No core flags: verify default absence, in its own unique scratch.
run-as dev.idroid.panel timeout --preserve-status -k 2 60 "$IKERNEL" \
  --root "$ROOT" --scratch "$SCRATCH_DEFAULT" --panel-port 0 \
  --log trap,missing --only "$GUEST_NAME" "$GUEST_PATH" --expect-disabled

# Core transport/crypto/data test, but no guest test-unlock request.
run-as dev.idroid.panel timeout --preserve-status -k 2 60 "$IKERNEL" \
  --root "$ROOT" --scratch "$SCRATCH_CORE" --panel-port 0 \
  --virtual-core-devices --sep-worker "$NATIVE_WORKER" \
  --log trap,missing --only "$GUEST_NAME" "$GUEST_PATH" --expect-enabled

# Optional strongest test: independently verified P256 + native owner isolation.
# Local creator must explicitly authorize test unlock before this variant.
run-as dev.idroid.panel timeout --preserve-status -k 2 90 "$IKERNEL" \
  --root "$ROOT" --scratch "$SCRATCH_STRONG" --panel-port 0 \
  --virtual-core-devices --sep-worker "$NATIVE_WORKER" --allow-test-unlock \
  --log trap,missing --only "$GUEST_NAME" "$GUEST_PATH" \
  --expect-enabled --expect-test-unlock --p256 --owner-fork
```

Check both the **actual native exit status 0** and exactly the appropriate final
line; do not accept an ADB wrapper's success, partial output, timeout or a shim log:

```text
PASS virtual_core_devices DEFAULT: N checks; owned services absent
PASS virtual_core_devices SOFTWARE_SIMULATED: N checks; SEP RFC3394 + baseband AT/PDP/ICMP; test_unlock=U p256=P owner_fork=F; no Apple authentication or real radio
```

`N` is a positive check count; `U/P/F` must match requested options. Failure prints
`FAIL virtual_core_devices: ... (check N)` and exits 1; unknown arguments exit 2.
The strong test's independent Security check can legitimately reveal a public ABI
or framework limitation; compilation is not evidence that it has run successfully.
ADB was offline during this work, so **no device/guest runtime PASS is claimed**.
