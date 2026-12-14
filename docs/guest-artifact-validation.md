# Project-owned guest artifact validation

The shared Python-stdlib validator in `scripts/macho-smoke-verify.py` checks the
**project's own DNS, core-device and AKS smoke artifacts**. It is not Apple code,
an Apple SDK, a certificate/CMS trust evaluator, a signing-service bypass, or
proof that a guest ran successfully. No firmware, Apple implementation, keys or
certificates are needed or generated.

## Required metadata and integrity

- Thin, little-endian 64-bit Mach-O; CPU `0x0100000c`, exact ARM64E/PAC00 subtype
  `0x80000002`, and `MH_EXECUTE` (`2`). Masking the subtype is not sufficient.
- A valid iOS `LC_BUILD_VERSION` with platform `2`, or a valid legacy
  `LC_VERSION_MIN_IPHONEOS`. Non-iOS platform/minimum-version commands fail.
- Nonempty, file-backed executable `__auth_stubs` with symbol-stub section
  metadata, and a bounded `LC_DYLD_CHAINED_FIXUPS` header, starts/import tables
  and symbol strings. Load-command, segment, section and linkedit bounds are
  checked before use. Signature data must terminate at EOF; trailing signature
  allocation padding must be zero.
- Normal ad-hoc signing: **every** CodeDirectory has flags exactly `2`; at least
  **one** valid SHA-256/full or SHA-256/truncated directory is required. One
  valid SHA-256 directory is sufficient; the old two-directory requirement is
  deliberately not reintroduced. SHA-1-only signatures fail.
- Every directory's code-page hashes and all declared special-slot hashes are
  checked. Embedded special blobs must be covered; missing special slots must
  have zero hashes, not unverifiable external resource hashes. CodeDirectory
  versioned headers include the 64-bit code limit and executable-segment fields
  in version `0x20400`. All pre-signature bytes must be covered. Unsupported
  scattered/pre-encrypted/linkage forms fail explicitly rather than silently
  skipping checks.
- Requirements are bounded nested blobs and are hashed, not evaluated as Apple
  trust expressions. An absent CMS slot or the regular **empty CMS wrapper** is
  accepted; a nonempty CMS is outside this ad-hoc validator's scope.
- Core, AKS and DNS smoke clients have no XML/DER entitlements. The DNS daemon
  must have XML entitlements equal to `guest/dns/idroid-dns.entitlements`; if a
  DER entitlement blob is present, its independently decoded plist values must
  match the same policy. Both blobs are covered by every directory's hashes.

These are structural/integrity checks, **not certified compiler provenance**.
Ad-hoc hashes are publicly reproducible. They cannot prove that somebody did
not deliberately rebuild or re-sign a changed executable. Build scripts use
normal Clang/LLD/ldid generation with no Mach-O header patching; tests that
repair hashes operate only on explicitly synthetic wire fixtures. Authentic
instructions and guest ABI/runtime still require separate execution evidence.

## Build and compatibility interfaces

All three existing Linux build scripts call the shared validator. Existing CLI,
output-path guards, opt-in host negatives, authorized `IOS_SDK` branch and
clean-room declaration branch remain available. The scripts do not download,
accept an SDK agreement, deploy, or touch a device. The build report records
artifact SHA-256, validation mode, directory/hash/page metadata and validator
source SHA-256, explicitly distinguishing validation from runtime.

Core/AKS output directories still provide `verify-signature.py ARTIFACT` for
existing negative-call tests. This small entry point delegates to the common
source by absolute checkout path; it does not generate another validator copy.
Move/rebuild the checkout if that absolute path is no longer available. Nested
AKS output directories use checkout-root includes for the existing host facade.

Example local checks:

```sh
python3 scripts/macho-smoke-verify.py build/round1-dns-build/idroid-dns \
  --entitlements guest/dns/idroid-dns.entitlements
python3 scripts/macho-smoke-verify.py build/core-smoke/virtual_core_devices \
  --dependency /usr/lib/libSystem.B.dylib
python3 -m unittest discover -s tests/host -p macho_smoke_verify_test.py -v
python3 scripts/test-guest-smoke-device.py --self-test
```

## Staging and assessment

The device runner validates ELF64 little-endian executable headers including
`e_machine == 183` for the kernel and, when needed, the private worker. It runs
the full shared Mach-O verifier on the guest **before output creation or any
ADB invocation**. The runner writes `artifact-validation.json` and embeds that
report and validator SHA in its new summary. Original safety checks, unique
scratch/staging names, runtime commands, Data restrictions and native-status
handling are unchanged.

Assessment is still anchored to actual programme output, including the digit
in `cf-string-utf8`, and requires native exit status zero plus a complete final
record. It now records actual `checkCount`, expected count, reported core flags
and flags from the actual runtime argv. Current complete profiles are:

| Profile | Checks | Additional flags |
| --- | ---: | --- |
| DNS default | 11 named checks | none |
| Core default | 11 | owned services absent |
| Core software | 160 | test-unlock/P256/owner-fork all off |
| Core strong | 266 | test-unlock/P256/owner-fork all on |
| AKS software | 66 | software compatibility profile |
| AKS legacy | 24 | legacy-only, not hardware security |

Repeated final records, wrong counts or inconsistent flags fail. Profile counts
are an explicit contract with the current owned clients and must be updated
alongside intentional client changes. This runner is for real guest execution;
a host-facade PASS or ADB exit status alone cannot satisfy it.

## Offline regression evidence

Task-27 ran 24 unit tests, including every truncation of a synthetic complete
fixture, 1,000 deterministic malformed/mutation fuzz cases, header/load-command
and chained bounds, absent iOS/auth stubs, SHA-1-only and bad alternate directory,
page/special hashes, 64-bit limits, requirements, empty/nonempty CMS, DNS XML/DER
policy, compatibility CLI and pre-ADB rejection. All passed. The original four
locally built positive artifacts also passed **without modification**: each had
one SHA-256 CodeDirectory, version `0x20400`, flags `2`.

New build/host evidence is isolated from previous runtime evidence:

- `build/task27-dns`: DNS daemon and smoke rebuild with the existing toolchain.
- `build/task27-core`: core rebuild, 19 offline negatives and two production
  dispatcher/real-worker host-facade executions (160 and 164 checks). The second
  enables test-unlock only, **not** the 266-check guest strong profile.
- `build/aks-compat-smoke/task27`: AKS rebuild and 16 host-facade cases, including
  the 66-check software client and 11 explicit refusal cases.
- `build/task27-validation-report.json`: original artifact hashes, independent
  output hashes and shared validation reports. Different output paths can alter
  embedded debug/link metadata and therefore whole-file hashes; unchanged
  original artifacts, not byte identity across different output paths, are the
  preserved runtime-evidence inputs.

No device action was taken and no old raw log/summary/assessment was replaced.
This hardening does not overturn the separately recorded successful real-device
DNS/default/core/strong/AKS/legacy results, nor claim Apple authentication,
hardware SEP protection, production securityd or real-radio/baseband completion.
