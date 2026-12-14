#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline GPU Phase2 log review. Never contacts adb or changes its input files."""
from __future__ import annotations

import argparse
from collections import Counter, defaultdict
import hashlib
import json
import math
from pathlib import Path
import re
import statistics

STAGES = ("post_lock", "ring_room", "publish", "reply_wait")
KEY = ("client", "context", "queue", "seq")
PASS = re.compile(r"R(\d+)x(\d+)/([LC-])([Sr-])(?:\+ds)?:(\d+)d")
CB = re.compile(r"gpu-host: cb (.+?): seq (\d+) from ([\d.]+) ms ran ([\d.]+) ms:(.*)")
GPU = re.compile(r"gpu-host: the GPU: (.+?): (\d+) command buffers in ([\d.]+) s, ([\d.]+) ms of the GPU's time \(longest ([\d.]+)\); posted (\d+) \((\d+) KiB\): (\d+) render passes, (\d+) draws, (\d+) blit and (\d+) compute encoders, (\d+) dispatches")
CALLS = re.compile(r"gpu-host: calls: (.+?): (\d+) in ([\d.]+) s, ([\d.]+) ms here;(.*)")
SELECTOR = re.compile(r"(\d+)/((?:0x)?[\da-f]+):(\d+)x([\d.]+)ms")


def distribution(values):
    values = sorted(float(x) for x in values if x is not None and x >= 0 and math.isfinite(x))
    if not values:
        return {"count": 0}
    def quantile(q):
        return values[max(0, math.ceil(len(values) * q) - 1)]
    return {"count": len(values), "sum": sum(values), "mean": statistics.mean(values),
            "median": statistics.median(values), "p95": quantile(.95), "p99": quantile(.99), "max": values[-1]}


def fields(text):
    result = {}
    for token in text.split():
        if "=" not in token:
            raise ValueError(f"not a key=value token: {token!r}")
        name, value = token.split("=", 1)
        if name in result:
            raise ValueError(f"duplicate field: {name}")
        result[name] = value if name in ("event", "route") else int(value, 10)
    if result.get("v") != 1:
        raise ValueError("unsupported or missing version")
    return result


def require(record, names):
    for name in names:
        if name not in record:
            raise ValueError(f"missing field: {name}")
    for name in ("client", "context", "queue", "seq", "type", "object", "reply_type", "bytes", "passes", "draws", "computes", "blits"):
        if name in record and record[name] < 0:
            raise ValueError(f"negative field: {name}")


def parse_lines(lines, source="<memory>"):
    result = {"lifecycle": [], "cb_events": [], "legacy_cb": [], "legacy_gpu": [], "legacy_calls": [], "errors": []}
    for number, raw in enumerate(lines, 1):
        raw = raw.rstrip("\r\n")
        origin = {"source": source, "line": number, "raw": raw}
        try:
            kind = next((name for name in ("perf-life", "perf-cb") if f"gpu-host: {name} " in raw), None)
            if kind:
                record = fields(raw.split(f"gpu-host: {kind} ", 1)[1])
                if kind == "perf-life":
                    require(record, ("client", "context", "type", "object", "seq", "route", "reply_type", "status", "host_ns", "wall_ns", "cpu_ns") + tuple(f"{s}_{c}_ns" for s in STAGES for c in ("wall", "cpu")))
                    if record["route"] not in ("posted", "size_cache", "refusal_cache", "queue_destroy", "rejected"):
                        raise ValueError("unknown lifecycle route")
                    for clock in ("wall", "cpu"):
                        total = record[f"{clock}_ns"]
                        stages = [record[f"{s}_{clock}_ns"] for s in STAGES]
                        remainder = total - sum(stages) if total >= 0 and all(x >= 0 for x in stages) else None
                        record[f"other_{clock}_ns"] = remainder if remainder is not None and remainder >= 0 else None
                        if remainder is not None and remainder < 0:
                            raise ValueError(f"{clock} stages exceed dispatch total")
                    record["wall_minus_thread_cpu_ns"] = record["wall_ns"] - record["cpu_ns"] if record["wall_ns"] >= record["cpu_ns"] >= 0 else None
                    record["clock_notes"] = ["thread CPU exceeds wall; sequential samples are not an exact off-CPU clock"] if record["cpu_ns"] > record["wall_ns"] >= 0 else []
                    result["lifecycle"].append(origin | record)
                else:
                    require(record, KEY + ("event", "host_ns"))
                    if record["event"] not in ("posted", "submitted", "scheduled", "complete"):
                        raise ValueError("unknown command-buffer event")
                    if record["event"] == "posted":
                        require(record, ("census_wall_ns", "census_cpu_ns", "bytes", "passes", "draws", "computes", "blits"))
                    else:
                        require(record, ("gpu_start_ns", "gpu_end_ns", "status"))
                    result["cb_events"].append(origin | record)
                continue
            match = CB.search(raw)
            if match:
                client, seq, start, ran, shape = match.groups()
                passes = [{"width": int(w), "height": int(h), "load": load, "store": store, "draws": int(draws)} for w, h, load, store, draws in PASS.findall(shape)]
                result["legacy_cb"].append(origin | {"client_name": client, "seq": int(seq), "relative_gpu_from_ms": float(start), "gpu_duration_ms": float(ran), "passes": passes, "shape": shape})
                continue
            match = GPU.search(raw)
            if match:
                client, count, seconds, gpu_ms, longest, posted, kib, passes, draws, blits, computes, dispatches = match.groups()
                result["legacy_gpu"].append(origin | {"client_name": client, "buffers": int(count), "gpu_window_s": float(seconds), "gpu_ms": float(gpu_ms), "longest_ms": float(longest), "posted": int(posted), "kib": int(kib), "passes": int(passes), "draws": int(draws), "blits": int(blits), "computes": int(computes), "dispatches": int(dispatches)})
                continue
            match = CALLS.search(raw)
            if match:
                client, count, seconds, wall, tail = match.groups()
                selectors = []
                for op, selector, n, ms in SELECTOR.findall(tail):
                    selector = int(selector, 16) if selector.startswith("0x") else int(selector)
                    selectors.append({"op": int(op), "selector": selector, "count": int(n), "wall_ms": float(ms), "completion_sleep": int(op) == 4 and selector == 0x107})
                result["legacy_calls"].append(origin | {"client_name": client, "calls": int(count), "host_window_s": float(seconds), "dispatch_wall_ms": float(wall), "selectors": selectors})
        except (ValueError, TypeError) as error:
            result["errors"].append(origin | {"error": str(error)})
    return result


def join_command_buffers(events):
    groups = defaultdict(list)
    for event in events:
        groups[(event["source"],) + tuple(event[k] for k in KEY)].append(event)
    result = []
    for key, records in groups.items():
        row = {"source": key[0]} | dict(zip(KEY, key[1:]))
        by_event = defaultdict(list)
        for record in records:
            by_event[record["event"]].append(record)
        row["event_lines"] = {name: [r["line"] for r in values] for name, values in by_event.items()}
        row["issues"] = [f"duplicate {name}" for name, values in by_event.items() if len(values) != 1]
        unique = {name: values[0] for name, values in by_event.items() if len(values) == 1}
        for first, last in (("posted", "submitted"), ("submitted", "scheduled"), ("scheduled", "complete"), ("posted", "complete")):
            value = None
            if first in unique and last in unique:
                a, b = unique[first]["host_ns"], unique[last]["host_ns"]
                if a >= 0 and b >= a:
                    value = b - a
                else:
                    row["issues"].append(f"invalid observation order {first}->{last}")
            row[f"observed_{first}_to_{last}_ns"] = value
        row["missing_events"] = [name for name in ("posted", "submitted", "scheduled", "complete") if name not in unique]
        complete = unique.get("complete")
        row["gpu_duration_ns"] = None
        if complete:
            start, end = complete["gpu_start_ns"], complete["gpu_end_ns"]
            row["status"] = complete["status"]
            row["gpu_start_ns"], row["gpu_end_ns"] = start, end
            if complete["status"] == 0 and start > 0 and end >= start:
                row["gpu_duration_ns"] = end - start
            else:
                row["issues"].append("failed completion or unavailable GPU timer")
        posted = unique.get("posted")
        if posted:
            row.update({name: posted[name] for name in ("census_wall_ns", "census_cpu_ns", "bytes", "passes", "draws", "computes", "blits")})
        result.append(row)
    return result


def summarize(parsed):
    lifecycle = defaultdict(list)
    for record in parsed["lifecycle"]:
        lifecycle[(record["source"], record["client"], record["context"], record["type"], record["route"])].append(record)
    life_summary = []
    duration_fields = ("wall_ns", "cpu_ns", "other_wall_ns", "other_cpu_ns", "wall_minus_thread_cpu_ns") + tuple(f"{s}_{c}_ns" for s in STAGES for c in ("wall", "cpu"))
    for key, records in lifecycle.items():
        life_summary.append(dict(zip(("source", "client", "context", "type", "route"), key)) | {"records": len(records), "failed": sum(r["status"] != 0 for r in records), "clock_warnings": sum(bool(r["clock_notes"]) for r in records), "duration_ms": {name.removesuffix("_ns"): distribution(r[name] / 1e6 if r[name] is not None else None for r in records) for name in duration_fields}})
    joined = join_command_buffers(parsed["cb_events"])
    cb_groups = defaultdict(list)
    for row in joined:
        cb_groups[(row["source"], row["client"], row["context"], row["queue"])].append(row)
    cb_summary = []
    for key, rows in cb_groups.items():
        names = ("gpu_duration_ns", "census_wall_ns", "census_cpu_ns", "observed_posted_to_submitted_ns", "observed_submitted_to_scheduled_ns", "observed_scheduled_to_complete_ns", "observed_posted_to_complete_ns")
        cb_summary.append(dict(zip(("source", "client", "context", "queue"), key)) | {"records": len(rows), "incomplete": sum(bool(r["missing_events"]) for r in rows), "with_issues": sum(bool(r["issues"]) for r in rows), "duration_ms": {name.removesuffix("_ns"): distribution(r.get(name) / 1e6 if r.get(name) is not None else None for r in rows) for name in names}})
    legacy = defaultdict(list)
    for row in parsed["legacy_cb"]:
        legacy[(row["source"], row["client_name"])].append(row)
    legacy_summary = []
    for (source, client), rows in legacy.items():
        shapes = Counter((p["width"], p["height"], p["load"], p["store"], p["draws"]) for r in rows for p in r["passes"])
        legacy_summary.append({"source": source, "client_name": client, "gpu_duration_ms": distribution(r["gpu_duration_ms"] for r in rows), "pass_count": distribution(len(r["passes"]) for r in rows), "pass_shapes": [{"width": k[0], "height": k[1], "load": k[2], "store": k[3], "draws": k[4], "count": n} for k, n in shapes.most_common()]})
    return {"lifecycle": life_summary, "command_buffers": cb_summary, "legacy_cb": legacy_summary}, joined


def analyze(paths):
    combined = parse_lines([])
    sources = []
    for path in paths:
        path = Path(path).resolve()
        data = path.read_bytes()
        sources.append({"path": str(path), "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()})
        parsed = parse_lines(data.decode("utf-8", errors="replace").splitlines(), str(path))
        for key in combined:
            combined[key].extend(parsed[key])
    summary, joined = summarize(combined)
    return {"schema_version": 1, "quantile_method": "p95/p99 nearest-rank; median arithmetic", "sources": sources, "summary": summary, "command_buffers": joined, "raw_records": combined,
            "limitations": ["Lifecycle wall is host dispatch only, not guest round trip; CPU is the dispatch thread only.", "wall minus thread CPU includes scheduling, lock/sleep/driver waits; it is not a GPU timer or an identified cause.", "Command-buffer event intervals are service-thread ring observations, not publish/encode/queue-submit instants. Batched observations may collapse real intervals.", "Do not subtract GPU clock timestamps from host observations: clock calibration and split-buffer end semantics are unverified.", "GPU duration is the completion record's GPU work time; split buffers may sum parts. It cannot assign cost to a pass, draw, shader, or barrier.", "Legacy GPU and call summaries keep their own windows; counts/sums across clients are not utilization or present cadence.", "Legacy cb lines lack queue IDs and raw GPU timestamps; no stage correlation is attempted.", "Per-record diagnostic output and census work perturb the run; compare an uninstrumented matched control."]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", nargs="+", type=Path)
    parser.add_argument("--output", type=Path, help="New JSON report; existing files are never overwritten")
    args = parser.parse_args()
    if len({p.resolve() for p in args.logs}) != len(args.logs):
        parser.error("duplicate input path")
    report = analyze(args.logs)
    text = json.dumps(report, indent=2, ensure_ascii=False, allow_nan=False) + "\n"
    if args.output:
        with args.output.open("x", encoding="utf-8") as output:
            output.write(text)
        print(f"Wrote {args.output}: {len(report['raw_records']['errors'])} malformed diagnostic records")
    else:
        print(text, end="")


if __name__ == "__main__":
    main()
