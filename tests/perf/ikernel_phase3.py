#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline phase-3 probe and existing GPU IPC log analysis; never uses adb.

Thread CPU and elapsed wall time must cover the same caller and operation. Their
nonnegative difference is an off-CPU *estimate*, not scheduler/runqueue latency.
Existing GPU logs contain elapsed wall time only: leave CPU/off-CPU unknown.
"""
import argparse
from collections import defaultdict
import json
import math
from pathlib import Path
import re

SCHEMA = "idroid.phase3.v1"
BACKENDS = {"linux-native", "android-native", "ikernel-guest", "xnu-native"}
LIMITATIONS = [
    "Native socket/futex/pthread results are host references, not Mach IPC or ikernel measurements.",
    "Guest Mach results include guest libc, trap handling, IPC, and clocks; they do not isolate ikernel CPU work.",
    "caller_cpu_ns covers only the measured caller, not its peer or all process threads.",
    "wall minus caller CPU includes blocking, lock/peer/GPU waits and possible preemption; it is not Android scheduling delay.",
    "GPU 'ms here' and ikernel 'gpu calls' are summed wall durations, not thread CPU or utilization.",
    "Completion wait 4/0x107 is reported separately and is not a stall or load by itself.",
    "GPU log windows have no common operation IDs; never subtract host time from guest time as transport overhead.",
    "GPU window boundaries and rounded counters are retained; overlapping clients/windows are not additive utilization.",
]


def percentile(values, fraction):
    """Nearest-rank percentile; no interpolated precision on small samples."""
    ordered = sorted(values)
    return ordered[max(0, math.ceil(len(ordered) * fraction) - 1)] if ordered else None


def distribution(values):
    return {"count": len(values), "min_ns": min(values) if values else None,
            "p50_ns": percentile(values, .5), "p95_ns": percentile(values, .95),
            "p99_ns": percentile(values, .99), "max_ns": max(values) if values else None}


def integer(value, name, nullable=False):
    if nullable and value is None:
        return None
    if isinstance(value, bool) or not isinstance(value, int) or value < 0:
        raise ValueError(f"{name} must be a nonnegative integer")
    return value


def parse_probe(text, source="probe"):
    records, seen = [], set()
    for lineno, line in enumerate(text.splitlines(), 1):
        if "IDROID_PHASE3 " in line:
            line = line.split("IDROID_PHASE3 ", 1)[1]
        elif not line.lstrip().startswith("{"):
            continue
        try:
            record = json.loads(line)
            if not isinstance(record, dict) or record.get("schema") != SCHEMA:
                raise ValueError("unrecognized phase-3 schema")
            if record.get("backend") not in BACKENDS:
                raise ValueError("unrecognized backend")
            if record.get("kind") not in {"meta", "sample", "skip", "end"}:
                raise ValueError("unrecognized record kind")
            if record["kind"] == "sample":
                for name in ("case",):
                    if not isinstance(record.get(name), str) or not record[name]:
                        raise ValueError(f"missing {name}")
                for name in ("iteration", "payload_bytes", "wall_ns"):
                    integer(record.get(name), name)
                record.setdefault("caller_cpu_ns", None)
                integer(record.get("caller_cpu_ns"), "caller_cpu_ns", nullable=True)
                key = (record["backend"], record["case"], record["payload_bytes"], record["iteration"])
                if key in seen:
                    raise ValueError("duplicate sample (use separate input files for separate trials)")
                seen.add(key)
            if record["kind"] == "meta":
                if integer(record.get("iterations"), "iterations") == 0:
                    raise ValueError("iterations must be positive")
                integer(record.get("warmup"), "warmup")
                integer(record.get("payload_bytes"), "payload_bytes")
            if record["kind"] == "end" and record.get("status") != "complete":
                raise ValueError("end marker must have status=complete")
            records.append(record)
        except (ValueError, TypeError) as exc:
            raise ValueError(f"{source}:{lineno}: {exc}") from exc
    return records


def summarize_probe(records, source="probe"):
    groups = defaultdict(list)
    for record in records:
        if record["kind"] == "sample":
            groups[(record["backend"], record["case"], record["payload_bytes"])].append(record)
    rows = []
    for (backend, case, payload), samples in sorted(groups.items()):
        paired = [s for s in samples if s["caller_cpu_ns"] is not None]
        # Keep negative residuals visible: clock bracketing/resolution can invalidate a pair.
        valid = [s for s in paired if s["caller_cpu_ns"] <= s["wall_ns"]]
        rows.append({"source": source, "backend": backend, "case": case,
                     "payload_bytes": payload, "wall": distribution([s["wall_ns"] for s in samples]),
                     "caller_cpu": distribution([s["caller_cpu_ns"] for s in paired]),
                     "off_cpu_estimate": distribution([s["wall_ns"] - s["caller_cpu_ns"] for s in valid]),
                     "cpu_unavailable_samples": len(samples) - len(paired),
                     "cpu_exceeds_wall_samples": len(paired) - len(valid),
                     "attribution": "host reference only" if backend.endswith("-native") and backend != "xnu-native"
                     else "guest/API end-to-end, not isolated ikernel CPU"})
    metadata = [r for r in records if r["kind"] == "meta"]
    ended = [r for r in records if r["kind"] == "end"]
    expected = metadata[0].get("iterations") if len(metadata) == 1 else None
    warnings = []
    if not records:
        warnings.append("no phase-3 records found")
    if len(metadata) != 1 or len(ended) != 1:
        warnings.append("missing/duplicate metadata or end marker: trial may be truncated")
    for row in rows:
        if expected is not None and row["wall"]["count"] != expected:
            warnings.append(f"{row['case']}: expected {expected} samples, got {row['wall']['count']}")
    return {"source": source, "rows": rows, "metadata": metadata,
            "skips": [r for r in records if r["kind"] == "skip"],
            "trial_complete": len(metadata) == len(ended) == 1 and not warnings,
            "warnings": warnings}


NUMBER = r"(?:\d+(?:\.\d+)?)"
HOST_CALL = re.compile(r"(?:^|\s)calls: (.+?): (\d+) in (" + NUMBER + r") s, (" + NUMBER + r") ms here;(.*)$")
ENTRY = re.compile(r"(?:^|\s)(\d+)/(0x[0-9a-fA-F]+|\d+):(\d+)x(" + NUMBER + r")ms(?=\s|;|$)")
GUEST_CALL = re.compile(r"gpu calls: (\d+) in (\d+) ms took (" + NUMBER + r") ms \(longest (" + NUMBER + r")\); of them (\d+) creates and destroys, (" + NUMBER + r") ms")
GPU_TIME = re.compile(r"the GPU: (.+?): (\d+) command buffers in (" + NUMBER + r") s, (" + NUMBER + r") ms of the GPU's time \(longest (" + NUMBER + r")\)")
SLOW_CALL = re.compile(r"slow call: (.+?) (\d+)/(0x[0-9a-fA-F]+|\d+) took (" + NUMBER + r") ms")


def entries(text):
    return [{"op": int(m[1]), "selector": f"0x{int(m[2], 0) if m[2].startswith('0x') else int(m[2]):x}",
             "count": int(m[3]), "wall_ms_total": float(m[4])} for m in ENTRY.finditer(text)]


def completion(entry):
    return entry["op"] == 4 and entry["selector"] == "0x107"


def parse_gpu_log(text, source="gpu-log"):
    """Reuse production --log frames / gpu-host -v formats, without changing them."""
    host, guest, gpu, slow = [], [], [], []
    warnings = []
    for lineno, line in enumerate(text.splitlines(), 1):
        match = GUEST_CALL.search(line)
        if match:
            calls, window, total, longest, creates, create_ms = match.groups()
            guest.append({"source": source, "line": lineno, "calls": int(calls), "window_ms": int(window),
                          "wall_ms_total": float(total), "wall_ms_longest": float(longest),
                          "creates_destroys": int(creates), "creates_destroys_wall_ms": float(create_ms),
                          "caller_cpu_ms": None, "off_cpu_ms": None,
                          "completion_wait_excluded": True})
            continue
        match = HOST_CALL.search(line)
        if match:
            client, count, seconds, here, detail = match.groups()
            active, asleep = [], []
            # Parse every selector even with submits/refusal-cache clauses interposed.
            for entry in entries(detail):
                (asleep if completion(entry) else active).append(entry)
            summary = {"source": source, "line": lineno, "client": client, "calls": int(count),
                       "seconds": float(seconds), "wall_ms_here": float(here),
                       "entries": active, "completion_wait": asleep, "caller_cpu_ms": None,
                       "off_cpu_ms": None, "detail": detail}
            summary["calls_per_s"] = int(count) / float(seconds) if float(seconds) > 0 else None
            summary["wall_ms_per_call"] = float(here) / int(count) if int(count) else None
            summary["selector_count_matches"] = sum(e["count"] for e in active) == int(count)
            if not summary["selector_count_matches"]:
                warnings.append(f"{source}:{lineno}: selector counts do not match active call count")
            host.append(summary)
            continue
        match = GPU_TIME.search(line)
        if match:
            client, count, seconds, total, longest = match.groups()
            gpu.append({"source": source, "line": lineno, "client": client,
                        "command_buffers": int(count), "seconds": float(seconds),
                        "gpu_ms_total": float(total), "gpu_ms_longest": float(longest),
                        "buffers_per_s": int(count) / float(seconds) if float(seconds) > 0 else None})
            continue
        match = SLOW_CALL.search(line)
        if match:
            client, op, selector, wall = match.groups()
            entry = {"client": client, "op": int(op), "selector": f"0x{int(selector, 0) if selector.startswith('0x') else int(selector):x}",
                     "wall_ms": float(wall), "source": source, "line": lineno}
            entry["completion_wait"] = completion(entry)
            slow.append(entry)
    if not any((host, guest, gpu, slow)):
        warnings.append(f"{source}: no recognized GPU IPC/timing records found")
    return {"source": source, "host_calls": host, "ikernel_calls": guest, "gpu_windows": gpu,
            "slow_calls": slow, "warnings": warnings,
            "clock_join_available": False, "cpu_attribution_available": False}


def summarize(probe_inputs=(), gpu_inputs=()):
    probes = [summarize_probe(parse_probe(text, name), name) for name, text in probe_inputs]
    logs = [parse_gpu_log(text, name) for name, text in gpu_inputs]
    return {"schema": SCHEMA, "probe_trials": probes, "gpu_logs": logs, "limitations": LIMITATIONS,
            "mach_measured": any(r["backend"] == "ikernel-guest" and r["case"].startswith("mach_")
                                 for p in probes for r in p["rows"]),
            "isolated_ikernel_cpu_measured": False, "android_runqueue_delay_measured": False}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--probe", type=Path, action="append", default=[], help="JSONL trial (repeatable)")
    parser.add_argument("--gpu-log", type=Path, action="append", default=[], help="existing host/ikernel log (repeatable)")
    parser.add_argument("--output", type=Path, help="write JSON report; default stdout")
    args = parser.parse_args(argv)
    if not args.probe and not args.gpu_log:
        parser.error("supply --probe and/or --gpu-log; no device is contacted")
    try:
        result = summarize([(str(p), p.read_text(encoding="utf-8", errors="replace")) for p in args.probe],
                           [(str(p), p.read_text(encoding="utf-8", errors="replace")) for p in args.gpu_log])
    except (OSError, ValueError) as exc:
        parser.exit(2, f"phase3: {exc}\n")
    rendered = json.dumps(result, indent=2, allow_nan=False) + "\n"
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(rendered, encoding="utf-8")
    else:
        print(rendered, end="")


if __name__ == "__main__":
    main()
