#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Summarize phase-4 artifacts offline; never communicates with a device."""
import argparse
import json
from pathlib import Path
import re
import statistics

from system_phase4 import percentile


def counters(record):
    if record.get("returncode") != 0:
        return {}
    return {name: int(value) for name, value in re.findall(r"^([A-Za-z0-9_()]+):?\s+(\d+)(?: kB)?\s*$", record["stdout"], re.M)}


def summarize_trial(path):
    trial = json.loads(path.read_text(encoding="utf-8"))
    before, after = trial["before"], trial["after"]
    vm_before, vm_after = counters(before["vmstat"]), counters(after["vmstat"])
    mem_before, mem_after = counters(before["memory"]), counters(after["memory"])
    log = path.with_name(path.stem + "-gpu.log").read_text(encoding="utf-8")
    buffers = [float(value) for value in re.findall(r"gpu-host: cb .+?: seq \d+ from [\d.]+ ms ran ([\d.]+) ms:", log)]
    windows = trial["gpu"]["gpu_windows"]
    # Keep the raw boundary windows in the trial; use only near-one-second windows here.
    by_client = {}
    for window in windows:
        by_client.setdefault(window["client"], []).append(window)
    # Each client has its own window clock: exclude boundaries per client.
    interior = [w for group in by_client.values() for w in group[1:-1]
                if .8 <= w["seconds"] <= 1.3 and w["buffers"] > 0]
    gpu_rate = sum(w["buffers"] for w in interior) / sum(w["seconds"] for w in interior) if interior else None
    periods = sorted(set(s["period_ns"] for s in trial["latency_samples"] if s.get("period_ns")))
    samples = [before["thermal"], *trial["thermal_during"], after["thermal"]]
    temperatures = {}
    for sample in samples:
        for name, item in sample["parsed"]["current"].items():
            temperatures.setdefault(name, []).append(item["celsius"])
    process_before = before["critical_processes"]
    process_after = after["critical_processes"]
    # RSS isn't summed across processes: fork/shared arenas would be counted repeatedly.
    processes = {}
    for pid, record in process_before.items():
        newer = process_after.get(pid)
        b, a = counters(record), counters(newer) if newer else {}
        processes[pid] = {"present_after": newer is not None, "rss_before_kb": b.get("VmRSS"),
                          "rss_after_kb": a.get("VmRSS"), "swap_before_kb": b.get("VmSwap"),
                          "swap_after_kb": a.get("VmSwap")}
    frame = trial["frames"]
    # Ring-overrun risk is explicit rather than silently assuming a complete timeline.
    previous = set()
    overrun = 0
    watermark = trial.get("device_motion_start_ns", trial.get("pre_motion_watermark_ns", 0))
    from system_phase4 import parse_latency
    for sample in trial["latency_samples"]:
        _, current = parse_latency(sample["raw"]["stdout"])
        fresh = {t for t in current if t > watermark}
        if previous and fresh and not (previous & fresh) and len(current) >= 127:
            overrun += 1
        if fresh:
            previous = fresh
    return {
        "name": trial["name"], "mode": trial["mode"], "scene": trial["scene"],
        "motion_wall_s": trial["motion_wall_s"], "frames": frame,
        "sf_reported_period_ns": periods, "possible_ring_overruns": overrun,
        "device_clock_bounded": "device_motion_start_ns" in trial,
        "critical_process_ids_unchanged": set(process_before) == set(process_after),
        "memory_available_before_kb": mem_before.get("MemAvailable"),
        "memory_available_after_kb": mem_after.get("MemAvailable"),
        "swap_used_before_kb": mem_before.get("SwapTotal", 0) - mem_before.get("SwapFree", 0) if mem_before else None,
        "swap_used_after_kb": mem_after.get("SwapTotal", 0) - mem_after.get("SwapFree", 0) if mem_after else None,
        "vmstat_deltas": {k: vm_after[k] - value for k, value in vm_before.items() if k in vm_after and
                          (k.startswith(("pgscan", "pgsteal", "pswp", "allocstall", "oom", "workingset_refault")) or k == "pgmajfault")},
        "thermal_statuses": [s["parsed"]["status"] for s in samples],
        "temperature_ranges_celsius": {k: [min(v), max(v)] for k, v in temperatures.items()},
        "processes": processes, "gpu_interior_windows": len(interior), "gpu_interior_buffers_per_s": gpu_rate,
        "traced_gpu_buffers": len(buffers), "traced_gpu_ms_p50": percentile(buffers, .5),
        "traced_gpu_ms_p95": percentile(buffers, .95), "traced_gpu_ms_max": max(buffers) if buffers else None,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    args = parser.parse_args()
    directory = args.directory
    paths = sorted(directory.glob("[0-9][0-9]-*.json"))
    rows = [summarize_trial(p) for p in paths]
    aggregate = {}
    for mode in sorted(set(row["mode"] for row in rows)):
        group = [r for r in rows if r["mode"] == mode]
        aggregate[mode] = {"trials": len(group)}
        for key in ("present_rate_over_span", "p50_ms", "p95_ms", "max_ms"):
            values = [r["frames"][key] for r in group if r["frames"][key] is not None]
            aggregate[mode][key] = {"median": statistics.median(values), "min": min(values), "max": max(values)} if values else None
    blocks = []
    for start in range(0, len(rows), 4):
        block = rows[start:start + 4]
        if len(block) == 4 and [r["mode"] for r in block] == ["normal", "powersave", "powersave", "normal"]:
            data = {"trials": [r["name"] for r in block]}
            for key in ("present_rate_over_span", "p95_ms"):
                values = [r["frames"][key] for r in block]
                if all(v is not None for v in values):
                    off = statistics.mean((values[0], values[3]))
                    on = statistics.mean((values[1], values[2]))
                    data[key] = {"normal_mean": off, "powersave_mean": on, "powersave_minus_normal": on - off}
                else:
                    data[key] = None
            blocks.append(data)
    summary = {"rows": rows, "by_mode": aggregate, "abba_blocks": blocks,
               "limitations": ["Exploratory trials, not independent frames or a significance test.",
                               "Battery saver changes multiple policies; not CPU-only causality.",
                               "VM counters are whole-system, sampled before/after (including observational overhead).",
                               "GPU buffer rates are not frames/s; boundary windows excluded only from rate summary.",
                               "SF period is an API report, not proof of physical display Hz."]}
    path = directory / "comparison.json"
    path.write_text(json.dumps(summary, indent=2), encoding="utf-8")
    for row in rows:
        f = row["frames"]
        print(f"{row['name']}: {f['frames']} frames, span-rate={f['present_rate_over_span']}/s, p95={f['p95_ms']}ms, max={f['max_ms']}ms; ring-risk={row['possible_ring_overruns']}")
    print(json.dumps({"by_mode": aggregate, "abba_blocks": blocks}, indent=2))
    print("summary:", path)


if __name__ == "__main__":
    main()
