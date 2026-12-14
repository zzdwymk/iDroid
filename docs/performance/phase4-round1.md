<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Phase 4 round 1: Android power policy and system-state observation

This round continues the performance route's **system-level** stage. It does not
assume that phases 2 or 3 are complete, and does not introduce a production
optimization without repeatable evidence.

## Scope and safety

The causal intervention in this round is **Android battery saver OFF versus ON**.
CPU scheduling, reclamation and other background processes are observed, not
independently manipulated. Battery saver is a combined policy, not a CPU-only
experiment: `app/src/dev/idroid/panel/PanelView.java` dynamically caps its rate
requests at 60 Hz under saver, whereas `Gpu.java` samples the guest's `--refresh`
once at boot. A guest/panel pacing mismatch is possible.

The device already places the app, GPU host and guest processes in `top-app`.
Read-only process status/cgroup and CPU policy snapshots are retained. A denied
`run-as taskset -p` query, CPU/memory PSI, swappiness and zram `mm_stat` are **not
measured**, not zero. No `su` fallback is used.

Never disable thermal protection, lock frequencies, change global VM/reclamation
knobs, drop caches, freeze/kill another application, or clear/reinstall iDroid's
data in this round. Android saver is the only persistent setting changed; its
original value is saved before the intervention and restored/verified in
`finally`. A recovery command is recorded in each run's `restore-plan.json`.

## Collector and protocol

`tests/perf/system_phase4.py` defaults to a read-only inventory. `--run` enables
bounded motion and saver changes, with explicit device selection. Run the
collector on the host that owns the **authorized adb server** and localhost
panel forward. On this workstation that is Windows Python/adb, not WSL adb
(the latter has a different, unauthorized identity). Builds and offline tests
remain in WSL; no rebuild or installation is needed for these experiments.

The final workload is a **previously verified Settings main list**, kept in place
with `--scene current` (the default). Before every trial, identical downward
swipes warm the scene and move it toward its top; there are no navigation taps.
The timing window contains 0.4-second vertical swipes driven through the panel
link. Coordinates are scene-specific, not portable UI selectors.

Before/after validation uses **Android `screencap -p`**, outside the motion window.
A panel socket snapshot is not reliable scene truth during GPU rendering: a tap
that Android showed had returned to Settings still produced an old StandBy
picture through `panel.py shot`. The GPU's AHardwareBuffer display path is
separate from the snapshot's CPU readback/notifications. `Frames.settled()` does
not require an action-new frame. This is a freshness/notification/readback
limitation, not evidence that the touch failed; its exact root cause is not
established here. Earlier clock-bounded navigation runs and their 83.8-second
soak remain diagnostic artifacts, **not** the final controlled list comparison.

Optional `--scene settings` navigation remains available but is not used in the
final comparison. `key home` is a watch crown, not the iPhone home gesture. The
final protocol avoids both navigation ambiguity and stale panel snapshots.

Formal short-run order is two **OFF, ON, ON, OFF** blocks, 8 trials total, each
with 8 back-and-forth swipe pairs of 0.4 seconds per direction and a 15-second
inter-trial cooldown. Screenshots and full system snapshots are outside the
motion window. Five-second thermal checks and SF polling have the same cost
in both groups. This is an exploratory sample, not a significance test.

### Frame and GPU measurements

- Poll SF `--latency` throughout motion and merge actual-present timestamps,
  removing duplicates and pending/zero sentinels. Keep every new frame interval,
  including intervals >=100 ms. Report nearest-rank p50/p95, maximum, interval
  counts, and `(frames - 1) / present span` rather than claiming that rate is GPU
  throughput or full-workload FPS.
- **Smoke-test discovery:** `--latency-clear` returned success but old presents
  remained in the ring. A watermark read **after** clearing was zero and did not fix the problem, so
  both the smoke and first ABBA run are excluded from comparisons. The corrected
  run brackets motion with an NDK-built read-only `CLOCK_MONOTONIC` probe
  (`tests/perf/system_phase4_clock.c`) and retains SF timestamps only within
  these device-clock boundaries. `/proc/uptime` is not interchangeable: this
  phone showed boot-time ~793,327 s versus monotonic ~471,000 s after suspend.
  No intervals are filtered by duration.
- Preserve SF's reported period, raw polling data, and possible ring-overrun
  flags. That API period alone is not proof of physical display refresh rate;
  retain `dumpsys display` as well.
- Read a bounded GPU log segment from a cursor established before motion to a
  cursor after motion. GPU and IPC use this **same** segment. Retain raw log
  windows, including windows crossing setup/idle boundaries; summarize throughput
  only from interior near-one-second windows. A command buffer is not a frame.
- Verbose per-buffer execution times are retained separately. Instrumentation
  and the extra panel connection can influence throughput; comparisons are only
  valid with identical observation overhead.

### System observations

Keep SOC, charging status, brightness, saver value, app process table, CPU
policies, process RSS/swap, whole-system meminfo/vmstat, and **current HAL**
temperatures. Cached thermal temperatures can be stale and are not used for
guards. Never add fork-process RSS together: shared arenas/mappings would be
counted repeatedly. VM counter deltas include system activity and pre/post
observation overhead and cannot identify iDroid as the cause.

Terminate on mode/command failures, missing current thermal telemetry, thermal
status >= MODERATE (2), sensor status >=2, battery >=42 C, skin >=43 C, or CPU/GPU
>=80 C. These are conservative experiment guards, not manufacturer limits.
Stop and verify recovery after device/input failures. An interruption/failed
restoration is recorded rather than silently accepted. A separately labeled
normal-mode short soak is not a long-run stability regression test.

## Reproduction and offline checks

Build the clock probe with an Android NDK compiler (in WSL), then `adb push`
the generated executable to a new development path and make it executable.
Never overwrite an existing device file without checking it first. Pass that
exact path as `--clock-device-path`; a missing/broken probe fails before input
or saver intervention. For example:

```sh
"$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android28-clang" \
  -Wall -Wextra -Werror -O2 tests/perf/system_phase4_clock.c -o build/perf/system-phase4-clock
```


```powershell
$env:ANDROID_SERIAL = '<authorized-device>'
python <repo>\tests\perf\system_phase4.py --run --scene current --rounds 8 --cooldown 15 --clock-device-path /data/local/tmp/idroid-phase4-clock
python <repo>\tests\perf\system_phase4_summary.py <run-directory>
```

```sh
cd ~/idroid/repo
python3 -B -m unittest discover -s tests/perf -p test_system_phase4.py
python3 -m py_compile tests/perf/system_phase4.py tests/perf/system_phase4_summary.py
git diff --check
```

The 49 pure-stdlib unit tests block real subprocess execution. They cover raw
parsers, stalled frames, current-vs-cached HAL data, guard boundaries, command
errors/timeouts/OSError, saver verification, unknown initial states, exceptions,
KeyboardInterrupt, and successful/failed restoration. Raw run artifacts are
under `build/perf/` and remain ignored, not committed.

## Results (2026-12-13, OnePlus 13 / PJZ110, Android 17)

Final controlled artifacts: `build/perf/phase4-final-abba-20261213/`.
`comparison.json` includes every trial, raw-window limitations, system deltas
and two ABBA-block contrasts. Native before/after images verify Settings main
list; the corrected device clock bounds every SF timeline. All 8 trials completed,
critical app/GPU/relay process IDs remained present, and no ring-overrun risk
was detected by the overlapping-sample check. This is a risk check, not a proof
that the SF API exposes every frame.

| Trial | Policy | Present span rate (/s) | p95 interval (ms) | Longest interval (ms) |
| --- | --- | ---: | ---: | ---: |
| 01 | normal | 43.0 | 33.21 | 630.93 |
| 02 | powersave | 33.3 | 83.02 | 232.41 |
| 03 | powersave | 37.6 | 83.00 | 166.01 |
| 04 | normal | 50.9 | 49.81 | 232.41 |
| 05 | normal | 56.8 | 16.61 | 149.43 |
| 06 | powersave | 55.8 | 16.61 | 83.02 |
| 07 | powersave | 54.5 | 16.60 | 182.63 |
| 08 | normal | 51.4 | 49.81 | 132.82 |

| Across-trial median | Normal | Battery saver |
| --- | ---: | ---: |
| Present span rate (/s) | 51.12 | 46.02 |
| Per-trial p95 interval (ms) | 41.51 | 49.80 |

**Do not adopt battery saver as a performance optimization on this evidence.**
The two blocks disagree: saver reduces span rate by 11.54/s and increases p95
by 41.50 ms in block 1, but increases span rate by 1.02/s and reduces p95 by
16.60 ms in block 2. Sample size and time/order/cache/background variation do
not support a stable benefit or a significance claim. No energy/power measurement
was made, so neither energy efficiency nor a performance-per-watt gain is claimed.

### System-level observations and next experiments

1. **CPU scheduling:** app/GPU host/guest processes were already in `top-app`.
   CPU policies used the vendor `walt` governor. Do not add blind global governor
   or priority changes. Affinity/priority causal tests remain future work using
   application-owned, reversible controls with checked return values.
2. **Display/power policy:** Android display snapshots showed normal mode about
   120 Hz versus saver about 60 Hz, while SF latency reported 16,666,667 ns in
   both. The device also changes the peak-refresh setting to ~60 under saver and
   restores it to 120. That confirms a compound policy and warns against treating
   the SF header or GPU buffers/s as physical refresh or guest FPS.
3. **Memory:** available memory across pre/post samples was 5.74–5.98 GiB.
   Whole-system reclaim/swap/fault counters are retained, and observed `oom_kill`
   deltas were zero. This does not exclude transient reclaim or process-specific
   stalls: CPU/memory PSI and some zram/VM knobs were unavailable. It does not
   justify forced cache dropping or aggressive reclaim; test only known
   application-owned rebuildable caches in a later controlled experiment.
4. **Background management:** no unrelated application/system process was killed
   or frozen. Background load and process tables are observed confounders, not
   individually measured causes. Fully backgrounded versus PiP versus foreground
   recovery are separate future tests because app lifecycle also changes links.
5. **Thermal:** status remained 0; current HAL battery was 31.5–31.6 C and
   skin 32.06–34.23 C. No guard fired. The earlier normal-mode
   diagnostic soak captured a bounded 83.84-second SF span, 4,222 presents,
   33.21-ms p95 and 166.01-ms maximum, without changing critical process IDs.
   Its panel screenshots did not reliably verify the scene, so it is not merged
   into the formal comparison or claimed as a long-run stability pass.

### Recovery and validation

Final `restored.json` verifies the original `low_power=0`; an independent adb
check returned `low_power=0` and `peak_refresh_rate=120.0`. No thermal, VM, affinity
or background-process settings were changed; firmware/app data were untouched.
Only a 6-KiB read-only development clock probe was deployed, without rebuilding
or reinstalling the app. The final 49 offline unit tests passed, Python compile
checks passed, and the NDK probe compiled with `-Wall -Wextra -Werror`.

This completes **phase-4 round 1**, not all four system-level causal optimizations.
Next: repeat the controlled workload with more independent blocks and stable
device state; then isolate an app-owned CPU hint/priority change, reclaimable
cache policy, and background/PiP recovery separately before phase-5 regression.
