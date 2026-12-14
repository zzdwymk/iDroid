<!-- SPDX-License-Identifier: GPL-3.0-or-later -->

# Original AppleKeyStore public-method smoke

> Coordinator runtime update: This exact signed guest now passed on PJZ110: SOFTWARE_SIMULATED 66 and unchanged LEGACY_IDKW_COMPAT_ONLY 24 checks, native exits0. Legacy remains plaintext compatibility, not hardware security. See [coordinator device-runtime results](device-runtime-results.md). Earlier build-agent statements below saying offline/not executed describe their earlier stage, superseded only for these exact tests; full-system/Apple-authentication boundaries remain.


[The stateless C client](../tests/guest/software_sep_compat.c) matches
`AppleKeyStore`, opens its original user client, and calls **public
`IOConnectCallMethod`** with selectors 10/11, following the existing
[persona test](../tests/guest/persona.c). Public IOKit/dlfcn declarations are
clean-room function shapes; function pointers use normal `dlsym`/`memcpy`, without
pointer stripping/re-signing or Mach-O header patches. It does not match an
iDroid-owned service or send Boot/TestUnlock before its first wrap.

All inputs are stack-resident synthetic bytes: bag handle 0, original AKS class
(software model's opaque domain) 7, and a 32-byte key pattern. There is **no**
Keychain/keybag/Data file access, persistence/migration, TCC/passcode/biometric
operation, Apple attestation/identity/DRM, network traffic, or real baseband/radio.
Neither profile provides hardware security. This smoke does not prove that
Apple daemons, launchd, Security.framework or CommCenter are integrated.

## Explicit profiles and assertions

Exactly one argument is required; unknown/missing arguments exit 2.

- `--expect-software`: the **first** public method is wrap with input scalars
  `[0, 7]`, input length 32, structure capacity **128**, and scalar capacity **4**.
  It must succeed directly and return actual structure length **40**, scalar
  count **1**, and class 7. Output must not begin with IDKW or contain the original
  plaintext key at any possible 32-byte offset in the 40-byte result.
- Unwrap uses capacity **64** and must return actual **32** with the identical
  synthetic key. The ordinary NULL scalar-output form is tested first; an
  additional capacity-4 scalar-output call must succeed with actual count 0.
- Software negatives must fail: unwrap under class 6, ciphertext mutation,
  wrap capacity 39, unwrap capacity 31, wrap scalar capacity 0, wrap lengths
  31/33, unwrap lengths 39/41, and scalar input counts 1/3. Capacity guard bytes
  outside the offered structures must remain unchanged. On the current real
  model, small structure/scalar capacities return `0xe00002db` (NoSpace), and
  wrong class/tamper/invalid input shapes return `0xe00002c2` (BadArgument).
- `--expect-legacy`: uses the unchanged persona scalar capacity **1**, not 4,
  because the old generic compatibility path echoes capacity as returned count.
  It checks IDKW, the original class, literal plaintext payload, unwrap identity
  and wrong-class rejection. It is labeled **LEGACY_IDKW_COMPAT_ONLY**, never
  encryption or hardware security. There is deliberately no legacy tamper-
  integrity assertion. Software output in legacy mode must fail the IDKW check.

The software bootstrap is exclusively the broker's explicit
`--software-sep-test` profile: one real private-worker Boot followed by Info
checks for powered/locked/no first unlock. The public caller does not know this
control interface. Ordinary core mode still starts OFF; default AppleKeyStore
compatibility stays IDKW. No test-unlock authorization is needed or requested.

## Isolated Linux build and actual host-model tests

[The standalone build script](../scripts/build-software-sep-compat-linux.sh)
uses locally available NDK r29 Clang 21, LLD 24 and normally built ldid. It never
downloads an SDK or accepts Apple agreements. Its default minimal libc/dlfcn
declarations and text libSystem import stub are independently written interfaces,
not an Apple SDK or a substituted runtime.

```sh
cd /home/wymk/idroid/fix-connectivity-v071
bash scripts/build-software-sep-compat-linux.sh
AKS_SMOKE_HOST_TESTS=1 bash scripts/build-software-sep-compat-linux.sh
# Optional existing private-worker override:
# AKS_SMOKE_WORKER=/absolute/native/host/path/sepemu-host ...
```

All generated files stay under the unique ignored `build/aks-compat-smoke/`;
`AKS_SMOKE_OUT` is restricted to that directory or its descendants, so it cannot
overwrite core/DNS build outputs. The toolchain input directory defaults to
`build/round1-dns-build/` and is not modified. Optional inputs: `AKS_LLVM_BIN`,
`AKS_LD64`, `LDID`, `AKS_SMOKE_TOOLS`, `AKS_IOS_MIN`; a previously authorized
`IOS_SDK` also requires `AKS_IOS_SDK_VERSION`.

Compilation uses `-Wall -Wextra -Werror -fptrauth-calls -fptrauth-intrinsics`.
The independent signature validator requires genuine ARM64E/PAC00 subtype
`0x80000002`, MH_EXECUTE/iOS, nonempty authenticated stubs/GOT, chained fixups,
only libSystem linkage, no entitlements/certificate signer, at least one valid
SHA256 CodeDirectory, exact ad-hoc **flags 2**, and all code-page/requirements
hashes. Flags 2 does **not** mean two CodeDirectories: this normal ldid invocation
produces one SHA256 directory. This is structural/hash validation, not Apple
trust or guest dyld execution.

Recorded build result:

| Item | Observed value |
| --- | --- |
| Guest executable | `build/aks-compat-smoke/software_sep_compat` |
| Bytes | **51,328** |
| SHA256 | `c8d4f0ec210917260525b64301bf18cdbd4beee79658d62703fb9e85556d0bd1` |
| Signature | one SHA256 CodeDirectory, flags 2, **13** verified code pages |
| Guest runtime | **not executed** |

The optional Linux facade compiles the **same C client**, serializes its method
arguments into a bounded LE frame, and calls the exact production
[decoder](../kernel/software_sep_test.hpp) followed by production
`compatibility_wrap`/ISSP and the actual Go private worker. Matching/open and
portable shared-memory/lock wrappers are host fixtures. It does **not** exercise
MIG dispatch, actual guest IOKit, Mach IPC or arm64e runtime ABI.

The actual worker used was `build/sep-worker/sepemu-host`, SHA256
`6a69053439087ecae571d9401205497fdc4236b9ae62c78443de8b57d091af53`.
The software sequence passed **66 checks**, including first-wrap order and all
11 rejection requests, with test unlock unauthorized. **16** overall cases passed:
one actual-worker software sequence; absent service/open/transport errors;
incorrect returned length/count; intentionally corrupted IDKW/plaintext output;
legacy-mode rejection of real software output; missing/unknown CLI; missing
framework; three signature mutations; and the disjoint-output-path guard.
Corrupted-output cases are client-validation negatives, not model successes.
No canned legacy-positive emulator is supplied or counted as real execution.

The ignored build directory includes `build-report.json`, `toolchain.txt`, Mach-O
metadata/import reports, `verify-signature.py`, and `host-test-report.json` with
exact statuses/output and worker hash. The host-only success marker is:

```text
PASS aks_compat_smoke HOST_PRODUCTION_DECODER_REAL_WORKER: 16 cases; NOT guest IOKit/MIG ABI
```

## Coordinator-only guest execution, not performed here

The coordinator must first confirm authorized online ADB and hash-check its
already staged native broker/worker and this guest artifact. Use the existing
prepared root and a **fresh unique scratch directory for every run**; never stop
the existing iOS, use generic shell-target run scripts, prepare/migrate Data,
install an APK, alter a keybag, or launch initial `launchd` for this smoke.
`NATIVE_WORKER` must be an absolute native Android executable path, not a guest
path; the broker starts its private worker without an open listener.

Exact argument shapes (all paths are the coordinator's verified staging paths):

```sh
# Explicit software test compatibility. No --allow-test-unlock.
run-as dev.idroid.panel timeout --preserve-status -k 2 60 "$IKERNEL" \
  --root "$ROOT" --scratch "$SCRATCH_AKS_SOFTWARE" --panel-port 0 \
  --virtual-core-devices --sep-worker "$NATIVE_WORKER" --software-sep-test \
  --log trap,missing --only "$GUEST_NAME" "$GUEST_PATH" --expect-software

# Separate untouched legacy default profile, in another unique scratch.
run-as dev.idroid.panel timeout --preserve-status -k 2 60 "$IKERNEL" \
  --root "$ROOT" --scratch "$SCRATCH_AKS_LEGACY" --panel-port 0 \
  --log trap,missing --only "$GUEST_NAME" "$GUEST_PATH" --expect-legacy
```

Require the **actual native exit status 0** and the appropriate final line:

```text
PASS software_sep_compat SOFTWARE_SIMULATED: 66 checks; publicIOConnectCallMethod; key32-wrap40-unwrap32; noData; noHardwareSecurity
PASS software_sep_compat LEGACY_IDKW_COMPAT_ONLY: 24 checks; publicIOConnectCallMethod; key32-wrap40-unwrap32; noData; noHardwareSecurity
```

The 66-check line was observed only through the explicitly labeled host facade;
the 24-check legacy line is the expected unchanged-default guest result, **not**
an observed runtime pass. Failure prints `FAIL software_sep_compat: ...` and
exits 1. Do not accept partial output, timeout, an ADB wrapper status or a host
facade marker as a guest pass. No device/guest run occurred during this work.
