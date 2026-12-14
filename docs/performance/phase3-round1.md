<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Phase 3 round 1: IPC and synchronization attribution

## Status and scope

This round adds independent probes and an **offline** analyzer, without changing
production kernel/GPU behavior, priorities, affinities, wakeups, batching, or locks.
The subtask ran no adb, deployment, installation, or device process operations.
The root coordinator alone may stage/run the device commands below.

- `tests/perf/ikernel_phase3_probe.c`: Linux/Android-native reference measurements,
  plus a separate Apple-SDK branch for actual guest Mach APIs.
- `tests/perf/ikernel_phase3.py`: JSONL trial summaries and existing GPU Host /
  ikernel GPU log parsing. It never invokes subprocesses, adb, or device APIs.
- `tests/perf/test_ikernel_phase3.py`: offline parser and Linux-native integration tests.

**Mach IPC has not been built or measured in this subtask.** The Android build
cannot implement Mach by substituting sockets or futexes. The Apple branch must
first be built/signed with the iOS SDK, then run under ikernel with an isolated
scratch directory. Isolated ikernel CPU and Android runnable-to-running delay are
also **not measured** by the current production logs.

## What the measurements mean

| Observation | Clock / scope | Interpretation and limits |
| --- | --- | --- |
| Native `wall_ns` | `CLOCK_MONOTONIC`, around one operation | Caller elapsed latency; contains probe clocks and synchronization/peer waits |
| Native `caller_cpu_ns` | `CLOCK_THREAD_CPUTIME_ID`, same caller | CPU consumed by this caller during the bracket; includes probe/libc/Linux work, excludes the peer |
| `off_cpu_estimate` | Per-sample `wall_ns - caller_cpu_ns` | Blocking, peer/lock waits, possible preemption and clock bracketing; **not Android scheduling latency** |
| Guest Mach wall | Guest monotonic clock around actual Mach APIs | Guest/libc/trap/IPC end-to-end latency, not isolated kernel CPU |
| Guest CPU | `null` | No trustworthy guest CPU source is used; ikernel currently zero-fills `getrusage` and does not implement `thread_info` |
| `gpu calls: ... took ...` | Kernel monotonic wall around `host_method` | Non-completion calls from the guest-side transport; no thread CPU data |
| Host `calls: ... ms here` | Host steady-clock elapsed duration | Sum of host call wall durations, **not CPU time or core utilization** |
| Host `4/0x107` | Completion-wait elapsed duration | Kept separately; a completion thread sleeping ~1 second per second is not a stall by itself |
| `the GPU: ... GPU's time` | GPU command-buffer timing | Not CPU, IPC latency, or frames/s |

The code evidence is in `kernel/gpu.cpp` (`method`, `--log frames`),
`gpu/host/gpu-host.cpp` (`note_call`), and `kernel/bsd_misc.cpp` (`B_getrusage`).
The earlier Phase-2 claim that 109 ms/s of host call time is “~11% of one core” is
not supported by these wall clocks. It must not be reused as a CPU conclusion.

The parser preserves host and guest windows independently. Their counters are
rounded, windows may cross scene boundaries, and there is no common call ID.
**Do not subtract their aggregates to name transport overhead**, join windows by
line order, add overlapping windows as utilization, or equate command buffers/s
with display frames/s. Current logs can identify selectors with large wall sums,
not say whether their time was computation, blocking, or Android runqueue delay.
A later separately reviewed opt-in instrument would need paired wall/thread CPU
at the same kernel boundary, and scheduler state/events for runnable delay.

## Probe cases and safeguards

The default `--mode all` native build runs six cases:

1. `clock_bracket`: empty timing bracket, for overhead/resolution context.
2. `pthread_mutex_uncontended`: lock/unlock with no competing thread.
3. `pthread_cond_roundtrip`: condition-variable request/reply with predicate loops.
4. `native_socketpair_roundtrip`: anonymous Unix stream socketpair echo, sequence
   and payload checked; no socket path, listener, firmware service, or network.
5. `sleep_1ms_control`: deliberately blocking control; high wall-minus-CPU is expected.
6. `native_futex_roundtrip`: private Linux futex turn handoff between two own threads.

The native build prints explicit skip records for Mach message and Mach semaphore
cases. The Apple build instead has `mach_msg_queued_send_receive`,
`mach_msg_thread_roundtrip`, and `mach_semaphore_roundtrip`, using SDK Mach APIs.
Its socket case is named `bsd_socketpair_roundtrip`, not native Mach. The current
Mach timing bracket also includes test-buffer initialization and validation;
interpret it as this reproducible test transaction, not bare trap cost.

There are no persistent synchronization files or accesses to booted Mach ports.
Peer waits and socket I/O have 2-second limits; a 60-second alarm bounds the probe's
own process. It never signals another process or changes scheduling policy.
Iterations are bounded to 1..100000, warmup to 0..10000 and payload to 0..4096.
Very large sleep trials can intentionally hit the self-alarm; do not treat partial
output as a complete trial. Both peers belong to the standalone test process.

Warmup samples are excluded. Sample lines are emitted after each measured batch,
not in each timing bracket. `wall` encloses the caller CPU bracket. Negative
residuals are counted as `cpu_exceeds_wall_samples`, not silently clamped to zero.
The report uses nearest-rank percentiles and summarizes **paired** residuals,
not a subtraction of independently computed percentiles. Never automatically
subtract the empty-bracket median from microsecond/submicrosecond measurements.

Output is JSONL (`schema=idroid.phase3.v1`) with `meta`, `sample`, `skip`, and a
final `end/status=complete` marker. A sample includes backend, case, iteration,
payload bytes, wall ns, and caller CPU ns or `null`. Guest output uses stderr
with the `IDROID_PHASE3 ` prefix so `--log trap --only ikernel_phase3_probe` can
forward it; the analyzer strips this prefix even behind an ikernel log prefix.
Separate trials must be separate input files; duplicated sample IDs are rejected.
Missing metadata/end markers and incomplete sample counts produce warnings.
The root coordinator must also retain the process exit status and stderr.

## WSL builds and offline validation (performed)

From `~/idroid/repo`, with the already installed offline NDK:

```sh
mkdir -p build/perf/phase3
cc -std=c11 -O2 -g -Wall -Wextra -Werror -pthread \
  tests/perf/ikernel_phase3_probe.c \
  -o build/perf/phase3/ikernel_phase3_probe-linux
"$HOME/.cache/idroid-offline-toolchains/android-ndk-r29/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android28-clang" \
  -std=c11 -O2 -g -Wall -Wextra -Werror -pthread \
  tests/perf/ikernel_phase3_probe.c \
  -o build/perf/phase3/ikernel_phase3_probe-android
python3 -m unittest discover -s tests/perf -p test_ikernel_phase3.py -v
build/perf/phase3/ikernel_phase3_probe-linux \
  --mode all --iterations 1000 --warmup 100 --payload 64 \
  > build/perf/phase3/linux-native.jsonl
python3 tests/perf/ikernel_phase3.py \
  --probe build/perf/phase3/linux-native.jsonl \
  --gpu-log build/perf/phase4-final-abba-20261213/01-normal-current-gpu.log \
  --output build/perf/phase3/offline-summary.json
```

All **18 offline tests passed**. Both strict builds succeeded; Android output is an ARM aarch64 PIE with
`/system/bin/linker64`, not a guest Mach-O. Offline tests cover GPU completion
separation with interposed submits/refusal-cache clauses, guest/host non-joining,
missing CPU, invalid/duplicate records, clock residuals, native echo payloads of
0 and 4096 bytes, all native modes, and argument failures.

The WSL x86_64 1000-sample trial produced 6000 samples, two explicit Mach skips,
a complete end marker and no missing CPU samples. Its deliberately blocking
sleep control had wall p50 **1.137 ms**, caller CPU p50 **0.0116 ms**, and paired
residual p50 **1.117 ms**. This is an example of a known sleep wait, not a phone
result or evidence of scheduler overhead. Timing magnitudes vary across runs.
The saved Phase-4 log parsed into **7 host-call windows and 7 GPU windows**, with
no selector-count warnings; CPU/off-CPU attribution remains unavailable.
These artifacts are under ignored `build/perf/phase3/` and are not committed.

## Native device argv (root coordinator only; not executed here)

The root coordinator may stage the Android PIE as a new file
`files/dev/phase3-native-r1/probe`, owned by `dev.idroid.panel`, with executable
permission. Use a **new, checked, app-private directory per trial**; never replace
APK native libraries, overwrite an existing trial, or touch the boot arena.
After staging, the exact invocation is:

```sh
adb shell run-as dev.idroid.panel sh -c '
  cd files || exit 2
  test -x dev/phase3-native-r1/probe || exit 2
  test ! -e dev/phase3-native-r1/native.jsonl || exit 2
  umask 077
  dev/phase3-native-r1/probe --mode all --iterations 1000 --warmup 100 --payload 64 \
    >dev/phase3-native-r1/native.jsonl 2>dev/phase3-native-r1/stderr.log
'
```

No scratch argument is needed by the native binary: it has no arena or file
sockets. Its directory isolates executable/log artifacts; every IPC object is
anonymous and process-local. For a payload sweep, stage separate trials and run
`--mode socket --iterations 1000 --warmup 100 --payload 0`, then 64, 256, 4096.
Retain separate JSONL files. Native results remain host references even on the
same app UID/phone, not a substitute for ikernel guest measurements.

## Actual guest Mach build/run steps (pending)

On a Mac with the iOS SDK, not an Android compiler:

```sh
mkdir -p build/perf/phase3
xcrun -sdk iphoneos clang -arch arm64e -miphoneos-version-min=27.0 \
  -std=c11 -DIDROID_GUEST=1 -O2 -g -Wall -Wextra -Werror \
  tests/perf/ikernel_phase3_probe.c \
  -o build/perf/phase3/ikernel_phase3_probe
codesign -s - build/perf/phase3/ikernel_phase3_probe
```

This branch was not SDK-compiled here; any SDK compile/ABI/runtime issue must be
resolved before claiming Mach results. The root coordinator may stage the signed
guest as a **previously absent** `root/usr/local/bin/ikernel_phase3_probe`, and a
standalone ikernel copy in `files/dev/phase3-guest-r1/ikernel`. The unique guest
file is necessary because the loader resolves executable paths under `--root`;
`--scratch` isolates the arena, not executable-path translation. Do not overwrite
a live guest program or install/modify system libraries. After staging:

```sh
adb shell run-as dev.idroid.panel sh -c '
  cd files || exit 2
  test -x dev/phase3-guest-r1/ikernel || exit 2
  test ! -e dev/phase3-guest-r1/run || exit 2
  test ! -e dev/phase3-guest-r1/guest.log || exit 2
  mkdir dev/phase3-guest-r1/run || exit 2
  dev/phase3-guest-r1/ikernel --root root --scratch dev/phase3-guest-r1/run \
    --panel-port 0 --log trap --only ikernel_phase3_probe \
    /usr/local/bin/ikernel_phase3_probe --mode mach --iterations 1000 \
    --warmup 100 --payload 64 >dev/phase3-guest-r1/guest.log 2>&1
'
```

Run the semaphore mode in another new scratch directory. Do not use `run.sh`,
`test-host.sh`, boot scripts, or shared scratch directories for this protocol:
existing scripts can stop prior processes or stage broadly. No GPU Host is
started, stopped or signaled. Reuse the root coordinator's already captured GPU
logs offline with repeated `--gpu-log` options. No changes to production logging
configuration are required by the analyzer.

## Remaining limits

- No phone or true Mach result was generated by this subtask; root-owned device
  trials and iOS-SDK build are separate work.
- Native caller CPU is not ikernel CPU, and guest CPU is explicitly unknown.
- Two-thread same-process IPC does not cover cross-process rights transfer, OOL
  descriptors, port sets, task teardown, global-arena contention, or GPU batching.
  Existing `tests/host/msgtest.cpp`, `tests/host/locktest.cpp`,
  `tests/abi/semaphore.c`, and `tests/abi/portsets.c` remain semantic tests; this
  probe neither replaces nor edits them.
- Guest `--log trap` adds overhead. It is required by current stderr forwarding;
  compare like-for-like logging, not native vs guest absolute costs.
- App UID execution can coexist with the booted system, but test CPU work still
  competes with that system. Keep trials short, repeat with thermal/scene context,
  and do not run native stress concurrently with a frame baseline.
- Only scheduler-specific tracing/counters with known state can establish
  Android runnable delay. A wall-minus-CPU residual alone never does.
