<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Phase 2 round 1: GPU-chain hotspots (OnePlus 13)

Continues `baseline.md`. Method notes: measure with the panel link's touches
(`tools/panel.py`), not Android `input` — the latter intermittently stops reaching
PanelView after the app has been backgrounded (InputTrace stays in for the next
occurrence). Install with `adb install --no-incremental`: an incremental install
reported Success while the running process kept the old dex, which once cost an hour
of phantom bugs.

## IPC during a fling (the 978-calls/s second, decomposed)

| call | count/s | host ms/s | what |
| --- | --- | --- | --- |
| `4/0x105` Submit | 271 | 109.0 | of which **536 = HEAP_TEXTURE_SIZE_AND_ALIGN ×232** |
| `4/0x5` SubmitBatch | 496 | 13.9 | small messages (destroys, buffer ops) |
| `4/0x9` SurfaceRetire, `4/0x10c` | 93+ | ~0 | |
| `4/0x107` wait completions | (269) | asleep | not load |

The 536 query is a pure shape→(size, align) lookup; the host already caches it by
the whole `RgfxTextureDescriptor`, and the misses are real: scrolling creates new
textures whose shapes differ each frame. The 0.4 ms per call is the guest→host→rt
round trip, not the lookup. Cutting it means batching the query's answer into the
same round trip (a protocol change) — parked until the render-side work below is
done, since IPC costs ~11% of one core while the next item costs frames.

## The slow command buffers (trace over one fling: 429 buffers, top 12.5–19.1 ms)

Every slow buffer is a Settings frame with the same shape, ~32–35 passes:

```
R1170x2532/LS:9d          full screen, 9 draws
R244x244/-S:1d            one small square (widget/icon content)
R1170x2532/LS:72-83d      full screen composite, 72-83 draws
R832x384/CS:1d  ×7        row card: 7 back-to-back single-draw passes
R832x320/CS:1d  ×7        (the visible rows; 384 when tall rows show)
R586x92-152/CS:1d         side strip
R224x224/CS:1d  ×7        widget cards
R128x138/LS:2d
```

Seven 832×384 one-draw passes back to back: one render pass per list row. On
Metal each pass is tile memory; on Vulkan each carries begin/end, barriers and
(per this device's attachment-read path) subpass structure, and that per-pass
overhead dominates a 1-draw pass. This is the direct source of the 12.5–19.1 ms
buffers (the 8.3 ms budget's 1.5–2.3×).

## Phase-2 candidate work, in the order the data suggests

1. **Pass coalescing in the runtime** (m2v): consecutive passes that write the
   same target with no intervening read can render with differing scissors inside
   one Vulkan rendering — turns 7 row passes + 7 widget passes into 2. Needs the
   m2v tree (work/src) and a full rebuild; the pass census patch (0038) should be
   applied first to measure encode-side savings.
2. **The full-screen composite** (72–83 draws, part of every slow buffer) — phase
   2's "Adreno shader execution" item; needs pass-level GPU timing first.
3. **IPC 536 batching** — parked (see above).
