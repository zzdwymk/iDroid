<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Phase 1: performance baseline (OnePlus 13, Adreno 830)

Measured with `tests/perf/baseline.py` against the build installed on the device
(official v0.6 + the two verified fixes: the display link's `idroid_display_gpu_active`
and the blur-compute switches; the device's pipeline-cache blob carries what it carries).
Raw JSON lives in `build/perf/baseline-*.json` (on the machine that ran it); rerun the
script for the same six sections. Three runs are recorded below; the spread between them
is part of the finding.

## Method

- Present-to-present: `dumpsys SurfaceFlinger --latency` on the GPU display link's layer
  (`iDroid panel#N`), cleared before each section. `--timestats -dump` was rejected: on
  this phone its dump holds a lock for minutes (63 s for `-disable` alone).
- GPU throughput and call cost: `gpu-host.log`'s own 1-second lines (the verbose mode),
  sampled over the same seconds as the motion.
- Motions: Home Screen page swipes through the panel link (the real touch path), Settings
  list flings through Android input, two Settings opens (cold, warm), and 12 s idle.

## Present-to-present distribution (per run)

| Section | run 1 | run 2 | run 3 |
| --- | --- | --- | --- |
| Home page swipe | 52.5 fps, 17ms×53, >25ms=8 | 39.2 fps, 17ms×41 + 33ms×10, >25ms=19 | 37.6 fps, 33ms×27 + 17ms×26, >25ms=30 |
| Settings fling | 93.3 fps, 8ms×50 | 88.1 fps, 8ms×47 + 17ms×7 | 63.5 fps, 8ms×36 + 25ms×4 |
| App open #1 | 95.6 fps, 8ms×40 | 87.9 fps, 8ms×34 + 17ms×20 | 90.3 fps, 8ms×34 + 17ms×17 |
| App open #2 | 88.1 fps, 8ms×31 | 91.6 fps, 8ms×37 + 17ms×18 | 89.5 fps, 8ms×34 + 17ms×18 |

Each app open shows one 0.77–0.9 s gap: the transition's scene change, not pacing.

## GPU submission (gpu-host.log, the motion's own seconds)

| Section | buffers/s | longest buffer |
| --- | --- | --- |
| Settings fling | 31.8–44.8 | 7.3–8.1 ms |
| Home page swipe | 18.7–36.3 | 1.9–7.6 ms |
| App open | 15.2 (post-animation window) | 1.9 ms |

## Host-side call cost (IPC)

- Idle: backboardd makes ~30–32 calls/s; the host spends 0.4–2.3 ms/s on them
  (`4/0x0` context resync ~10/s, `4/0x9` ~10/s, `4/0x10c` ~10/s), the rest of each
  second asleep in the completion wait (`4/0x107`), which is not load.
- The per-second verbose line carries every selector's count and total time; nothing
  there scales with frame rate at idle.

## Findings the phases aim at

1. **The Settings fling's GPU submission is a third of what this device produced
   earlier** (31–45 buffers/s now against 114–127 measured on 2026-12-13 with the same
   build). Whether the display's dynamic refresh rate, DVFS, or the bundling of submits
   is behind it is phase 2's first question: the SF present cadence (8 ms bins) and the
   GPU submission rate disagree by 2–3×.
2. **The Home Screen page swipe is the worst section** (37–52 fps, 33 ms bins, up to 30
   intervals over 25 ms) — the wallpaper's `MercuryPosterEx` chain and the desktop's own
   passes, already profiled as the variable-blur chains.
3. **App open is healthy** once its scene change passes; the cold/warm difference is now
   the pipeline-cache blob's coverage, which the 0042 patch bounds at 20 s.
4. **IPC is not a bottleneck** at idle; phase 3 should re-measure under motion before
   spending effort there.
