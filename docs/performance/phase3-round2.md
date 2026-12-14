<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Phase 3 round 2: SDK-free real Mach traps (build completed)

## Result and boundary

The offline Linux NDK r29 **can build an arm64 iOS Mach-O executable without an
iOS SDK or downloaded tools**. This closes the round-1 *build* gap, not the
runtime or attribution gap. The Mach subtask did not run adb, install anything,
operate a device, read firmware/disassembly, or inspect Apple APSL sources.
The root coordinator alone performs any subsequent guest execution.

New clean-room GPL sources are under [phase3_mach](../../tests/perf/phase3_mach/).
The original four Phase-3 files, kernel/product sources, firmware, boot arena,
priorities, affinity and GPU Host are unchanged by this subtask.

This is **`sdk-free-raw-mach-v1`**, not the SDK/libSystem API benchmark from round 1.
Its C code has no system headers, allocator, pthread dependency or libc calls;
[traps.S](../../tests/perf/phase3_mach/traps.S) supplies original `svc #0x80`
veneers. The public interface subset and provenance are documented in
[abi.h](../../tests/perf/phase3_mach/abi.h), using only the repository's clean-room
kernel code and its generated numeric interface tables.

There is one intentionally declared runtime dependency, `/usr/lib/libSystem.B.dylib`:
[libsystem.tbd](../../tests/perf/phase3_mach/libsystem.tbd) is an original empty,
link-only install-name declaration, **not an SDK stub copied from Apple**. It
lets dyld load/initialize the ordinary guest runtime for `LC_MAIN`; the probe
imports no symbol from it. No stub library is deployed. SDK-free *build* does
not mean dyld-free runtime: the existing ikernel always maps the shared cache
and starts the firmware's `/usr/lib/dyld`, as
[kernel/proc.cpp](../../kernel/proc.cpp) and
[kernel/loader.cpp](../../kernel/loader.cpp) show. Only the new probe binary is
needed in a previously absent guest executable path.

## Reproducible build and concrete evidence

From the actual WSL checkout, not the Windows migration marker:

```sh
cd /home/wymk/idroid/repo
python3 tests/perf/phase3_mach/build.py
python3 tests/perf/phase3_mach/test_probe.py -v
```

The default toolchain directory is
`~/.cache/idroid-offline-toolchains/android-ndk-r29/toolchains/llvm/prebuilt/linux-x86_64/bin`.
Clang reports Android build 13989888 / Clang 21.0.0 / revision
`5e96669f06077099aa41290cdb4c5e6fa0f59349`. `ld64.lld` is a symlink to `lld`;
`lld -flavor darwin --version` reports LLD 21.0.0. The exact compile/link argv,
source hashes and structural results are saved in the ignored build manifest.

| Artifact / check | Verified result |
| --- | --- |
| WSL executable | `/home/wymk/idroid/repo/build/perf/phase3_mach/phase3_mach_probe.arm64` |
| Windows-accessible executable | `\\wsl.localhost\Ubuntu-24.04\home\wymk\idroid\repo\build\perf\phase3_mach\phase3_mach_probe.arm64` |
| Size / SHA-256 | 50,432 bytes / `f113d2301eebcf86591c249844e24d3080718e13dacc7b2bca6307becb30a400` |
| Format | thin 64-bit Mach-O, CPU arm64, subtype ARM64_ALL (0), MH_EXECUTE, iOS platform 2, minimum 16.0 |
| Entry / runtime commands | `LC_MAIN` entry file offset `0x4000`; `LC_LOAD_DYLINKER=/usr/lib/dyld`; `LC_LOAD_DYLIB=/usr/lib/libSystem.B.dylib` |
| Segments / symbol boundary | valid bounded command/segment table, executable entry in `__TEXT`, zero undefined symbols, cryptid 0 |
| Signature | `LC_CODE_SIGNATURE` offset 49,872, size 560; ad-hoc SHA-256 CodeDirectory; all 13 code slots independently hash-verified |
| Manifest | `build/perf/phase3_mach/build-manifest.json`; `runtime_executed=false`, `sdk_used=false` describe this build subtask |

Build uses `-ffreestanding -nostdinc -fno-builtin -fno-stack-protector -O2
-Wall -Wextra -Werror`, original C/assembly objects, then direct Darwin LLD with
`-arch arm64 -platform_version ios 16.0 16.0 -e _phase3_main -adhoc_codesign
-no_uuid -needed_library ...`. No external library file, crt object, SDK or
code-signing tool is used. CodeDirectory verification is a build integrity check,
not proof that the target dyld has accepted/executed this binary.

### Failed attempts, diagnosed rather than hidden

1. Initial shell discovery interpolated an unset path through the Windows/WSL
   quoting boundary, giving `/clang` and `/lld` missing-file errors. Absolute
   tool paths removed this wrapper error; the installed tools exist.
2. `lld -flavor darwin -version` is not a supported spelling. The diagnostic
   requested `--version`; that exact spelling succeeded.
3. LLD initially rejected the source TBD as `unhandled file type` because its
   SPDX/provenance comment preceded the YAML magic. The build emits a comment-free
   declaration into ignored `build/perf/phase3_mach/libsystem-link-only.tbd`,
   preserving the license/provenance in source, and linking then succeeded.
4. Clang's `arm64e-apple-ios16.0` objects have subtype **2**, verified with
   `llvm-readobj --file-headers`. This installed Darwin linker, even with
   `-arch arm64e`, emitted a final executable subtype **ARM64_ALL (0)**.
   The independent verifier rejected it, rather than calling that binary an
   arm64e executable or modifying/silently relabeling a signed header. The
   experimental `phase3_mach_probe.arm64e` file is **not a validated deploy
   artifact**. Default builds deliberately select the verified arm64 path.

## Cases and timing semantics

[probe.c](../../tests/perf/phase3_mach/probe.c) implements:

| Case | Real guest operations, once per sample | Scope / exclusions |
| --- | --- | --- |
| `clock_bracket` | two raw ARM abstime traps (`x16=-3`) | bracket/context overhead and clock quantization; no automatic subtraction |
| `mach_queued_self_send_recv` | raw Mach port allocation + send-right insertion outside batch; separate `mach_msg_trap` send and receive on this process's private port | genuine queued Mach IPC, no service/boot port, no peer/thread handoff; payload preparation and integrity validation outside bracket |
| `mach_semaphore_self_signal_wait` | clean-room MIG 3418 create outside batch, raw signal trap plus zero-timeout timedwait trap, MIG 3419 destroy after batch | genuine own semaphore/count synchronization, no peer, contended wait, scheduler handoff or pthread mutex claim |

The probe first gets `mach_timebase_info` through trap -89 and rejects zero
numerator/denominator. Each raw -3 call takes the actual ikernel trap route;
[kernel/trap.cpp](../../kernel/trap.cpp) dispatches it to
[commpage.cpp](../../kernel/commpage.cpp), which reads the host virtual counter
and scales to 24 MHz. The current timebase is 125/3 ns per tick, so nominal
resolution is about **41.67 ns**, not a nanosecond CPU clock. Wall samples
include trap/context/IPC work and any preemption; the two clock calls are
part of the bracket. Quotient/remainder conversion checks overflow and a
backwards clock fails the trial.

Warmup is excluded; sample emission follows the entire case batch. Sizes are
bounded (iterations 1..10,000, warmup 0..1,000, payload 0..4,096); queued send and
receive use explicit 2-second timeout options. Semaphore wait uses timeout zero
on a count just signaled, so a logic error cannot silently become an unbounded
semaphore sleep. Create/destroy MIG RPCs have 2-second receive bounds.
No process-global alarm/watchdog is installed: the coordinator must apply an
external bounded timeout and retain exit status for loader/trap failure.

`caller_cpu_ns` is always `null`; metadata explicitly marks caller, peer and
isolated kernel CPU unavailable. ikernel's `getrusage` is zero-filled in
[kernel/bsd_misc.cpp](../../kernel/bsd_misc.cpp), and no untrusted successful
zero is promoted to CPU data. Wall-minus-CPU, utilization, runnable-to-running
delay, isolated Mach kernel cost and synchronization critical-path attribution
**cannot be computed** from these records. Native Android socket/futex/pthread
controls still do not equal Mach IPC.

## Output / offline tests

Records use `schema=idroid.phase3.v1`, `backend=ikernel-guest`, explicit
`probe_identity=sdk-free-raw-mach-v1`, `meta`, `sample`, and final
`end/status=complete`; `scope` and raw-clock fields prevent libc/peer confusion.
They are stderr JSONL prefixed `IDROID_PHASE3 `. Each record is whitespace-padded
to one 1024-byte write, avoiding ikernel's **less-than-1024-byte** 199-character
write preview duplicating/truncating the JSON marker in logs. Padding/emission
is outside all timed brackets. Retain the whole stderr/log, including process
exit code. Failed traps/integrity/arguments emit an `error` record and exit 2;
failed output exits 3. Such files are intentionally not complete analyzer trials.

Six offline tests pass (last run **0.245 seconds**): strict host compile plus
synthetic trap ABI assertions, 0/4,096-byte payload cases, independent IPC/sem
modes, argument bounds, send/receive/integrity/semaphore/MIG/timebase/clock fault
rejection, partial/failed writes, and Mach-O signature tamper detection.
[mock_traps.c](../../tests/perf/phase3_mach/mock_traps.c) is explicitly **HOST LOGIC
TEST ONLY**: its synthetic values are never saved or reported as performance
measurements. No real guest timing has been obtained by this subtask.

## Exact runtime argv for the root coordinator (not executed here)

Stage only the validated arm64 executable as a new uniquely named guest file,
for example `/usr/local/bin/phase3_mach_probe`, without replacing any existing
file. Use a separately checked standalone ikernel copy and fresh private scratch
for every run. Do not use boot/run/test wrappers that stop prior guest systems.
The following are argv templates, **not permission for this subtask to operate
a device**, with `ROOT`, `SCRATCH` and `IKERNEL` selected/checked by the root:

```sh
# First smoke: 25 send/recv pairs, 20 measured; expected 40 sample records.
IKERNEL --root ROOT --scratch SCRATCH --panel-port 0 \
  --log trap --only phase3_mach_probe \
  /usr/local/bin/phase3_mach_probe --case ipc --iterations 20 --warmup 5 --payload 64

# Separate fresh scratch: self semaphore count consumption, expected 40 samples.
IKERNEL --root ROOT --scratch SCRATCH --panel-port 0 \
  --log trap --only phase3_mach_probe \
  /usr/local/bin/phase3_mach_probe --case semaphore --iterations 20 --warmup 5 --payload 0

# Only after both smoke runs succeed; fresh scratch/log per payload and repeat.
IKERNEL --root ROOT --scratch SCRATCH --panel-port 0 \
  --log trap --only phase3_mach_probe \
  /usr/local/bin/phase3_mach_probe --case all --iterations 1000 --warmup 100 --payload 64
```

An all-case run produces 3,000 samples + metadata/end (~3.1 MB padded records),
plus trap logs; wall runtime is **not empirically estimated**. Smoke runs are
small but loader/shared-cache setup may dominate; use a coordinator-owned
external 60-second bound initially rather than promising a completion time.
Keep loader failure, sem failure, no end marker, timeout and nonzero exit as
failures, never as Mach timing. Compare payload 0/64/256/4,096 only in distinct
complete repeated trials. All guest runtime claims and any numeric latency
results must be appended by the root coordinator from actual retained logs.
