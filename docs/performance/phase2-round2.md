<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Phase 2 round 2: preserve the GPU evidence, separate the clocks

## Status and the correction to round 1

[Phase 1](baseline.md) and [Phase 2 round 1](phase2-round1.md) are preserved, not
rewritten. Their figures remain records of their particular runs, not a new
measurement. This round adds opt-in instrumentation and offline review; it makes
**no rendering, IPC, batching, cache, scheduling, driver, or protocol optimization**.

Round 1's `cb ... ran 12.5–19.1 ms` values came from the completion record's GPU
time, not from CPU command encoding. The repeated 832×384 single-draw passes and
full-screen composites are real **workload-shape evidence**. Those observations
do not establish that per-pass begin/end or barrier overhead dominates the GPU
work, or that pass coalescing will save the measured time. Per-pass GPU timestamps
and runtime encode/queue-submit instrumentation are still needed to make that
attribution. The former recommendation is a hypothesis, not a proven bottleneck.

Likewise, round 1's 271 `4/0x105` calls / 109 ms and type 536 count 232 do not
measure 109 ms of one CPU core or a 0.4 ms end-to-end guest round trip. The old
`calls:` timer surrounds host dispatch and includes waits. It excludes guest
packing, transport before dispatch, and reply transport. The new instrument
separates some of those host-side intervals without assuming their cause.

## Opt-in host instrumentation

[GPU host](../../gpu/host/gpu-host.cpp) accepts `--phase2-timing`, enabling `-v`
but not the much larger `--trace-draws` output. Existing `calls:`, `the GPU:`, and
`cb ... ran` output formats remain unchanged. New diagnostic lines are versioned
`perf-life v=1` and `perf-cb v=1` key/value records. No new diagnostic clock reads
occur with the flag off; the normal `-v` timer is unchanged. Per-record logs and
census work perturb the experiment: keep a matched no-instrumentation control.

### Lifecycle Submit (`4/0x105`)

Each instrumented host dispatch records the internal client ID, context, message
type, object, seqno, route and transport `IOReturn` status. This is not a guest
PID. `posted`, `size_cache`, `refusal_cache`, `queue_destroy`, and `rejected` routes
are distinct; cache hits do not pretend to be runtime posts. A refusal-cache
seqno is retained even though no runtime post happened. `reply_type` describes
the instrumented runtime post, not a cached answer. `status` is dispatch's
transport result, not a pipeline-reflection success code.

| Fields (all ns) | Boundary / interpretation |
| --- | --- |
| `host_ns` | `CLOCK_MONOTONIC` at entry into dispatch, after admission to the client's in-flight calls |
| `wall_ns`, `cpu_ns` | Dispatch entry to return, before writing its `perf-life` line; wall is monotonic elapsed time, CPU is `CLOCK_THREAD_CPUTIME_ID` of this **dispatch thread only** |
| `post_lock_*_ns` | Entry into the instrumented `post` to acquiring the control-ring producer mutex |
| `ring_room_*_ns` | Producer mutex acquired to finishing the ring-room loop; includes header/seqno setup and any doorbell/sleep when the ring is full, not a pure sleep counter |
| `publish_*_ns` | Ring room established to publication/doorbell and producer-mutex release; includes copy, waiter-map lock/registration, and any synchronous runtime work inside `write_reg` |
| `reply_wait_*_ns` | Publication to waiter check/condition-variable wait, reply move and waiter erase; includes the host mutex and caller rescheduling, **not solely runtime processing**; zero for no-answer posts |
| `other_*_ns` (offline) | Dispatch total minus the four stages: validation, cache work, input preparation/copy before `post`, reply/cache processing, cleanup and clock-boundary overhead |

The four stages are sequential, non-overlapping intervals on each clock, nested
inside dispatch total. Add them plus `other` to reconstruct total, **never add
total again**. Wall and thread CPU are alternative measurements, not additive.
Worker-thread CPU, guest CPU and GPU time are not included in `cpu_ns`. A blocking
runtime query can have a large `reply_wait_wall_ns` and little calling-thread CPU
while the runtime does work on other threads.

Wall and CPU are sampled sequentially, not atomically. Failed clock reads and
reversed intervals are `-1` (unknown). The parser keeps an unavailable clock as
unknown instead of turning it into zero. `wall_minus_thread_cpu_ns` is only an
approximate non-running interval: scheduling, locks, condition-variable sleep,
driver blocking and other effects are mixed. CPU > wall produces `None` plus a
clock warning, not a clipped zero. Transport failure (including an aborted reply
wait) still records the dispatch and completed stage boundaries. A request
rejected before client admission has no instrumented dispatch.

### Command buffers

The host records `(client, context, queue object, seqno)` with `posted`,
`submitted`, `scheduled`, and `complete` events, on the **host service thread**.
The offline join also includes input source, so queue/seqno reuse across clients
or captured runs cannot merge unrelated records.

- `posted` is when the service thread notices a command-buffer record in its
  ring. It is **not the guest's publish time**: `note_posted` runs on interrupts,
  can miss the first look or an overrun, and may see a buffer only just before
  its completion. Missing events remain missing.
- `census_wall_ns` / `census_cpu_ns` time the host's diagnostic record copy and
  census scan on the service thread, including trace-text work if enabled. They
  are **not runtime Metal→Vulkan encode time** and not dispatch-thread CPU.
- `submitted`, `scheduled`, and `complete` timestamps are when the service
  thread reads those records, not when the runtime emitted them. Several events
  already in the ring can be read back to back and collapse their true spacing.
  The protocol itself does not promise that a `submitted` or `scheduled` record
  is a literal Vulkan queue-submit timestamp.
- The parser reports `observed_posted_to_submitted_ns`,
  `observed_submitted_to_scheduled_ns`, `observed_scheduled_to_complete_ns`, and
  `observed_posted_to_complete_ns`. These are **observed event intervals**, not
  exact queue latency. The end-to-end interval contains the smaller intervals;
  do not sum it with them. Census can overlap these observation windows.
- Completion `gpu_start_ns` / `gpu_end_ns` are kept verbatim and separately. Only
  a successful completion with a nonzero start and non-reversed pair produces
  `gpu_duration_ns`. For a buffer committed in parts the wire contract permits
  end = first start + summed parts' GPU work, not the last part's actual end.
  Therefore it is not generally an elapsed end-to-end buffer interval. Neither
  pass cost nor shader/barrier cost follows from the buffer's GPU work time.
- Do **not subtract** GPU timestamps from host observation timestamps without
  verifying runtime clock calibration and split-buffer semantics. This parser
  deliberately does not invent host-to-GPU queue delay or completion latency.
- Duplicated events, reversed observations, failed/unknown GPU timing, missing
  records and malformed diagnostic lines are surfaced rather than imputed.

The upstream clean interface documents these semantics in
`RgfxCbComplete` / `RgfxCbSubmitted` / `RgfxCbScheduled` in
`work/src/reims-vgpu/crates/reims-vgpu-graphics/include/reims_graphics_wire.h`
(working copy, ignored; no firmware-derived source was used).

## Offline parser and retained data

[Parser](../../tests/perf/gpu_phase2.py) is stdlib-only and never imports a device
helper or calls adb. It supports both new diagnostic lines and old `calls:`,
`the GPU:` and `cb` lines. Each input records absolute path, byte length and
SHA256; parsed records retain the original line and its 1-based line number.
Reports are exclusively created (`--output` refuses an existing file), and
input files are never overwritten. p95/p99 use nearest-rank; median uses the
arithmetic middle value. The JSON records that method explicitly.

Legacy GPU lines keep the GPU timestamp window they actually describe; legacy
calls keep their own host-dispatch window. Counts divided by those windows must
not be called display FPS, combined across clients as utilization, or assumed to
match the action's same-window interval. Legacy `cb` has no queue ID and no raw
GPU pair, so it is **not joined** into host command-buffer latency. New stages
are unknown for old logs; an empty list is not evidence of zero cost.

A prior clock-ABBA capture was reviewed offline, without modifying its inputs:
`build/perf/phase4-clock-abba-20261213/*-gpu.log`. It is **not** a recapture of
round 1 and is **not** the new same-window round-2 experiment. The report
`build/perf/gpu-phase2-legacy-clock-abba-v2.json` and compact review
`build/perf/gpu-phase2-legacy-overview.json` are ignored build artifacts.

For the four prior normal Settings logs, client `2749 backboardd`:

| Old capture | CB lines | GPU work median / p95 / max (ms) | CB lines >8.33 ms | Maximum render-pass count |
| --- | ---: | --- | ---: | ---: |
| 01-normal | 507 | 4.3 / 9.0 / 14.0 | 40 | 33 |
| 04-normal | 709 | 5.2 / 7.4 / 16.6 | 14 | 33 |
| 05-normal | 698 | 4.2 / 7.6 / 12.9 | 21 | 33 |
| 08-normal | 787 | 6.0 / 7.6 / 13.2 | 13 | 33 |

Example: 01-normal line 19, seq 13779, has seven consecutive
`R832x384/CS:1d` passes and GPU work 14.0 ms. This independently confirms the
shape and occasional over-budget **buffer work**, not per-pass dominance or an
IPC/encode bottleneck. The first lines of these captures include transition /
between-action work; the table includes the captured logs whole and makes no
same-window present-cadence claim. There were zero new Lifecycle/CB diagnostic
records in these logs, as expected for the unchanged installed APK.

The old `build/perf/fling-segment.log` was found empty in this checkout. Its
round-1 raw 429-buffer trace was therefore not independently re-counted here;
the published round-1 record is retained, not reconstructed from these new logs.

## Current 16-trial ABBA capture (legacy instrumentation only)

After the coordinator completed all 16 trials, this worker analyzed
`build/perf/phase4-round2-abba-20261213/*-current-gpu.log` offline.
The requested preserved-data report is `build/perf/phase2-round2-abba.json`
(SHA256 `757bf0ae458b85994e9128c455e750eaaeeb2a912710d448955c9e698808ff5e`).
It contains source hashes and every parsed original line; the inputs were not
changed. A compact table / selector review is
`build/perf/phase2-round2-abba-overview.json`.

The installed host still used `-v --trace`, not the new flag: **0 Lifecycle
diagnostic records, 0 new CB diagnostic records, 0 malformed diagnostic records**.
All internal stages, thread CPU and CB host latency therefore remain unknown.
The table below is the complete captured GPU-log slice for client
`3524 backboardd`, not a clipping of each per-second line to the motion clock.
The capture has explicit device motion start/end in its trial JSON, but the
initial/last host summary lines can straddle setup/idle and are retained here.
No buffers/s, GPU utilization, present FPS, or powersave causal effect is
inferred from this table. The coordinator owns the matched-window Phase4 review.

| Trial | CB lines | GPU work median / p95 / max (ms) | >8.33 ms | `4/0x105` count / dispatch wall total (ms) |
| --- | ---: | --- | ---: | --- |
| 01-normal | 735 | 5.3 / 7.7 / 14.5 | 14 | 73 / 30.0 |
| 02-powersave | 419 | 5.4 / 9.4 / 17.0 | 40 | 7 / 0.1 |
| 03-powersave | 806 | 4.8 / 7.5 / 13.0 | 14 | 3 / 0.0 |
| 04-normal | 667 | 3.7 / 7.9 / 15.8 | 27 | 8 / 0.1 |
| 05-normal | 673 | 4.1 / 8.3 / 14.6 | 29 | 4 / 0.0 |
| 06-powersave | 788 | 4.7 / 7.3 / 14.8 | 17 | 0 / 0.0 |
| 07-powersave | 600 | 3.2 / 8.9 / 13.8 | 39 | 8 / 11.4 |
| 08-normal | 532 | 4.3 / 9.7 / 14.7 | 53 | 4 / 0.0 |
| 09-normal | 739 | 3.2 / 8.2 / 16.3 | 34 | 3 / 0.0 |
| 10-powersave | 496 | 3.1 / 9.7 / 17.9 | 47 | 9 / 0.1 |
| 11-powersave | 502 | 4.7 / 9.8 / 16.3 | 51 | 1 / 0.0 |
| 12-normal | 796 | 3.1 / 8.1 / 14.7 | 33 | 6 / 0.1 |
| 13-normal | 419 | 3.6 / 9.3 / 20.6 | 36 | 17 / 2.1 |
| 14-powersave | 564 | 4.1 / 9.1 / 18.0 | 48 | 9 / 0.0 |
| 15-powersave | 640 | 3.2 / 8.1 / 20.7 | 30 | 1 / 0.3 |
| 16-normal | 453 | 4.0 / 9.8 / 22.3 | 60 | 14 / 0.3 |

Example: 01-normal line 35, seq 2783, reports GPU work 14.5 ms, a
`R1170x2532/LS:77d` full-screen composite, and seven consecutive
`R832x320/CS:1d` row passes. This independently confirms the round-1 style
workload in the current rendering path. It still does not time those passes
separately or prove a begin/end, barrier, shader, CPU-encode or IPC bottleneck.

The first/last summary windows are especially important for selectors. For
example, 01-normal includes 73 Submit calls / 30.0 ms host-dispatch wall total,
and its separately labelled `4/0x107` completion sleep totals 12275.6 ms.
Those totals cannot be added as one-core CPU, assigned to an individual frame,
or used as exact motion-window totals. Completion sleep is not evidence of load.

## Build and verify without a device (WSL)

The locally available library distribution is `build/gpu/official-lib`, not
`build/gpu/dist`; use the existing offline Linux NDK and API33 (the normal GPU
build script's API). API28 cannot compile the pre-existing
`AHardwareBuffer_getId` call, introduced in API31.

```sh
cd ~/idroid/repo
NDK="$HOME/.cache/idroid-offline-toolchains/android-ndk-r29"
mkdir -p build/gpu/host/bin
"$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android33-clang++" \
  -std=c++17 -O2 -g -Wall -Wextra -Werror -Wno-unused-parameter \
  -I build/gpu/official-lib/include \
  -I work/src/reims-vgpu/crates/reims-vgpu-graphics/include \
  -I work/src/reims-vgpu/guest/kext/src -I kernel gpu/host/gpu-host.cpp \
  -o build/gpu/host/bin/gpu-host-phase2 \
  -L build/gpu/official-lib/lib/arm64-v8a \
  -lreims_vgpu -lmediandk -lnativewindow -landroid -static-libstdc++ \
  -Wl,-rpath,'$ORIGIN/../lib:$ORIGIN'
"$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-readelf" \
  -d build/gpu/host/bin/gpu-host-phase2
sha256sum build/gpu/host/bin/gpu-host-phase2

g++ -std=c++17 -O2 -Wall -Wextra -Werror -pthread \
  gpu/host/test_phase2_timing.cpp -o build/perf/test-gpu-phase2-clocks
build/perf/test-gpu-phase2-clocks
python3 -m unittest discover -s tests/perf -p test_gpu_phase2.py -v
python3 tests/perf/gpu_phase2.py HOST.log --output NEW-report.json
git diff --check
```

Verified in WSL: Android ARM64 PIE compilation against the existing library,
RUNPATH `$ORIGIN/../lib:$ORIGIN`, 18 Python tests and native C++ fixed-clock /
failed-clock / sleep / default / disabled-no-clock tests. The reviewed candidate
SHA256 is `4754da794222c7cf903c2ab1daf12a355f46f4e1c0a8b03376d0f577f57d394e`.
The candidate has a separate output name; the existing host was not replaced.

## Device run handoff (coordinator only)

No device command was run by the Phase2 worker. The coordinator can stage this
candidate and compatible library into an isolated test directory / socket,
retaining the installed APK, running production host and shared firmware. Run
one matched test with `-v`, another with `--phase2-timing --trace`, then pull the
entire logs into new files and parse them with the command above. Check GPU output
correctness, expected new records, CPU/stage validity, timer availability, and
diagnostic overhead before using timings to select an optimization.

[Existing isolated test script](../../scripts/test-gpu.sh) takes
`HOST_FLAGS='--phase2-timing --trace'`, with `IDROID_TARGET=app BUNDLE=keep` to
retain the shared Metal bundle. It **always** stages the local
`build/gpu/host/bin/gpu-host`; there is no candidate-binary override. Coordinated
local staging/backup is required before using that script. Its existing bundle,
guest-test, helper, firmware and library prerequisites must also be satisfied;
this round's cross-link success alone does not prove runtime ABI compatibility.
Do not run it concurrently with another isolated test using the same scratch /
socket, and do not confuse a standalone test with Settings rendering in the
production host. Full-chain instrumentation requires a separately coordinated
restart and remains unmeasured here.

Until a device instrumentation log is available, fine-grained Lifecycle stages,
runtime encode time, exact Vulkan queue/wait time, pass-level GPU time, and a
same-window causal bottleneck assignment remain **unknown**. No performance
improvement or frame-rate regression result is claimed.
