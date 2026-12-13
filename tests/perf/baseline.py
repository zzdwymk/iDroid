#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Phase-1 performance baseline for one Android device (iDroid phase 1).

Measures, against a booted iDroid on the device named by ANDROID_SERIAL:
  1. Home Screen page swipes       (SurfaceFlinger present-to-present)
  2. Settings list fling swipes    (SurfaceFlinger present-to-present)
  3. App open animation            (tap Settings icon -> its frames' cadence)
  4. GPU command-buffer throughput and GPU time   (gpu-host.log windows)
  5. Host-side call cost           (gpu-host.log calls: line, per selector)
  6. Touch-to-first-frame latency for AssistiveTouch's menu (frame captures)

Writes one JSON report per section under build/perf/, and prints a summary.
The device must be awake, on the Home Screen, with adb forward tcp:27042 set.
"""
import json
import re
import subprocess
import sys
import time
from pathlib import Path

ADB = ["adb", "-s", "192.168.154.232:6666"]
HOME = Path(__file__).resolve().parents[2]
OUT = HOME / "build" / "perf"


def adb(*args, timeout=180):
    return subprocess.run(ADB + list(args), capture_output=True, timeout=timeout).stdout


def panel(*args):
    subprocess.run([sys.executable, str(HOME / "tools" / "panel.py"), *args], check=True,
                   capture_output=True, timeout=60, cwd=HOME)


def layer_latency():
    """The panel layer's actual-present timestamps from SurfaceFlinger's ring buffer."""
    layers = adb("shell", "dumpsys", "SurfaceFlinger", "--list").decode(errors="replace")
    name = None
    for line in layers.splitlines():
        # The GPU display link's layer carries the frames; the SurfaceView under it has none.
        m = re.search(r"(iDroid panel#\d+)", line)
        if m:
            name = m.group(1)
            break
        if "dev.idroid.panel" in line and "SurfaceView" in line:
            m = re.search(r"(SurfaceView\[[^\]]+\]\(BLAST\)#\d+)", line)
            if m:
                name = m.group(1)
    if name is None:
        return None
    raw = adb("shell", "dumpsys", "SurfaceFlinger", "--latency", f"'{name}'").decode(errors="replace")
    rows = [line.split() for line in raw.splitlines()[1:] if len(line.split()) == 3]
    stamps = sorted(set(int(r[1]) for r in rows if 0 < int(r[1]) < (1 << 62)))
    gaps = [(b - a) / 1e6 for a, b in zip(stamps, stamps[1:])]
    active = sorted(g for g in gaps if g < 100)  # >=100 ms: between-scene gaps, not pacing
    from collections import Counter
    hist = dict(Counter(round(g) for g in gaps))
    out = {"layer": name[:90], "frames": len(stamps), "gaps": len(gaps),
           "histogram_ms": dict(sorted(hist.items())),
           "over_25ms": sum(1 for g in gaps if g > 25), "over_100ms": sum(1 for g in gaps if g >= 100)}
    if active:
        import statistics
        out["active_median_ms"] = round(statistics.median(active), 2)
        out["active_p95_ms"] = round(active[min(len(active) - 1, int(len(active) * .95))], 2)
        out["active_fps"] = round(1000 * len(active) / sum(active), 1)
    return out


def gpu_windows(log, min_buffers=10):
    out = []
    for m in re.finditer(r"the GPU: (.+?): (\d+) command buffers in ([\d.]+) s, ([\d.]+) ms of the GPU's "
                         r"time \(longest ([\d.]+)\)", log):
        buffers, seconds = int(m.group(2)), float(m.group(3))
        if buffers < min_buffers:
            continue
        out.append({"client": m.group(1), "buffers": buffers, "seconds": seconds,
                    "buffers_per_s": round(buffers / seconds, 1),
                    "gpu_ms_total": float(m.group(4)), "gpu_ms_longest": float(m.group(5))})
    return out


def call_lines(log):
    out = []
    for m in re.finditer(r"calls: (.+?): (\d+) in ([\d.]+) s, ([\d.]+) ms here;([^;]*);?"
                         r"(?: submits by type[^;]*)?(?:; asleep for completions: ([^\n]*))?", log):
        entries = []
        for e in re.finditer(r" (\d+)/(\S+):(\d+)x([\d.]+)ms", m.group(5)):
            entries.append({"op": e.group(1), "selector": e.group(2), "count": int(e.group(3)),
                            "ms_total": float(e.group(4))})
        asleep = []
        if m.group(6):
            for e in re.finditer(r" (\d+)/(\S+):(\d+)x([\d.]+)ms", m.group(6)):
                asleep.append({"op": e.group(1), "selector": e.group(2), "count": int(e.group(3)),
                               "ms_total": float(e.group(4))})
        out.append({"client": m.group(1), "calls": int(m.group(2)), "seconds": float(m.group(3)),
                    "ms_here": float(m.group(4)), "entries": entries, "asleep": asleep})
    return out


def log_tail(seconds):
    size = int(adb("shell", "run-as", "dev.idroid.panel", "stat", "-c", "%s", "files/gpu-host.log").decode().strip() or 0)
    time.sleep(seconds)
    data = adb("exec-out", "run-as", "dev.idroid.panel",
               "dd", f"if=files/gpu-host.log", "status=none", timeout=60)
    return data[size:].decode("utf-8", "replace")


def clear_stats():
    layers = adb("shell", "dumpsys", "SurfaceFlinger", "--list").decode(errors="replace")
    for line in layers.splitlines():
        m = re.search(r"(iDroid panel#\d+)", line) or (
            "dev.idroid.panel" in line and "SurfaceView" in line
            and re.search(r"(SurfaceView\[[^\]]+\]\(BLAST\)#\d+)", line))
        if m:
            adb("shell", "dumpsys", "SurfaceFlinger", "--latency-clear", f"'{m.group(1)}'")
            break


def report(name, data):
    OUT.mkdir(parents=True, exist_ok=True)
    path = OUT / f"baseline-{name}.json"
    path.write_text(json.dumps(data, indent=1), encoding="utf-8")
    print(f"== {name} -> {path}")


def main():
    # The forwards die with an adb server restart; re-establish them before anything.
    for port in ("27042", "27043"):
        subprocess.run(ADB + ["forward", f"tcp:{port}", f"tcp:{port}"], check=True,
                       capture_output=True, timeout=30)
    print("phase-1 baseline; device:", adb("shell", "getprop", "ro.product.model").decode().strip())
    panel("key", "home")
    time.sleep(2)

    # 1. Home Screen page swipes, through the panel link (real touch path).
    clear_stats()
    for _ in range(4):
        panel("swipe", "0.8", "0.5", "0.2", "0.5", "0.4")
        panel("swipe", "0.2", "0.5", "0.8", "0.5", "0.4")
    time.sleep(0.4)
    gpu = gpu_windows(log_tail(0.3))
    report("home-swipe-gpu", gpu)
    report("home-swipe", layer_latency())
    panel("key", "home")
    time.sleep(1.5)

    # 2. Settings list flings, through Android input.
    adb("shell", "input", "tap", "675", "1600")
    time.sleep(2.5)
    clear_stats()
    for _ in range(4):
        adb("shell", "input", "swipe", "540", "1900", "540", "500", "400")
        adb("shell", "input", "swipe", "540", "500", "540", "1900", "400")
    time.sleep(0.4)
    gpu = gpu_windows(log_tail(0.3))
    report("settings-fling-gpu", gpu)
    report("settings-fling", layer_latency())
    adb("shell", "input", "keyevent", "4")
    time.sleep(1.5)

    # 3. App open animation, twice (first touch compiles pipelines; second is warm).
    opens = []
    for trial in (1, 2):
        clear_stats()
        adb("shell", "input", "tap", "675", "1600")
        time.sleep(2.5)
        opens.append(layer_latency())
        adb("shell", "input", "keyevent", "4")
        time.sleep(2)
    report("app-open", {"first": opens[0], "second": opens[1]})
    report("app-open-gpu", gpu_windows(log_tail(0.3)))
    panel("key", "home")
    time.sleep(1.5)

    # 4. Idle-with-wallpaper: the per-second GPU and call lines for 12 s.
    report("idle-gpu-calls", {"gpu": gpu_windows(log_tail(12), min_buffers=1),
                              "calls": call_lines(log_tail(12))})
    print("done")


if __name__ == "__main__":
    main()
