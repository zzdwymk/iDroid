<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Official v0.8 + connectivity integration

> **Historical v0.8 snapshot:** The scope, hashes and tests below describe the earlier integration on tag `v0.8`, not new device results from current `main`. The current official-first main merge, including performance diagnostics and the separate production/experimental location bridges, is documented in [INTEGRATED-MAIN](INTEGRATED-MAIN.md).

This is the consolidated source tree. Base: `v0.8`, commit `5513f0fb126205b2e983ee9810548dd8be78907d`.

## Priority and scope

Official v0.8 and the connectivity trial are primary. Production DNS, Wi-Fi, Private DNS, VPN/default-route behavior, VM caches, IOKit registry publication, GPU and new UI stay on the official implementation. Existing connectivity software/owned interfaces remain opt-in or default-off. They are not physical SEP, Apple credentials, SIM, carrier or complete daily CommCenter/AppStore repairs.

The initial 112 connectivity source files were hashed and snapshotted before integration. Their bytes remain unchanged. The supplemental maps optimization touches only the original `visit_maps` path, not the official `MapsSnap` cache. Its full callback semantics are preserved. The test runner links the new connectivity dependencies rather than dropping production guards.

## This integration's verification

- Fresh complete Android/ARM64/API33 kernel build passed.
- Maps full-callback differential: 65,316 comparisons passed; ASan/UBSan passed.
- Official with-apfs fwprep tests and vet passed.
- sepemu Go tests/vet and real owned worker host tests passed; compatible decoder/default/bootstrap reached 10,976 checks.
- DNS standalone helpers: 183 + 76 checks passed. These are not proof of all production DNS/network scenarios.
- Virtual baseband: 352,516 checks; virtual Bluetooth: 295,084 checks; virtual GPS: 9,375 assertions; location snapshot: 107 assertions passed. Simulated interfaces only.
- Android resources, 75 Java inputs/163 classes and D8 passed. Pure Java location/Bluetooth tests passed.
- Complete host-test runner builds 24 AArch64 executables (23 official + maps); workqueue ARM64/C11 GPS link also builds. These ARM64 tests were not run on a phone in this integration.
- A portable x64 socket test ran 37 checks, including production sendmsg rejection of a registered private endpoint and acceptance of an ordinary high fd. Its portable lock fixture does not validate production shm owner-death or ARM context code.

Fresh logs live in `build/v08-integrated-final`; UI and source-preservation records are in the Windows integration artifact directory. Old documents and real-device records describe historical releases and must not be relabeled as new v0.8 device results.

## Boundaries

No phone install, restart, data extraction or firmware preparation was performed. This is not a signed installable merged APK. Original phone APK/Data and the live DNS bridge rollback originals are retained in a separate recovery backup. The old 0.7/0.7.1 worktrees are disposable only after their source increments and recovery originals are preserved.
