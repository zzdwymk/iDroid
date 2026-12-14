#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Parse bounded handler records, never infer total guest CPU or runqueue delay."""
import argparse
import json
from pathlib import Path

SCHEMA = "idroid.trap-perf.v1"
MARKER = "IDROID_TRAP_PERF "
MAX_RECORDS = 4096


def integer(value, name, minimum=0, maximum=None):
    if type(value) is not int or value < minimum or (maximum is not None and value > maximum):
        raise ValueError(f"invalid {name}: {value!r}")
    return value


def parse(text, source="capture"):
    rows = []
    seen = set()
    for number, line in enumerate(text.splitlines(), 1):
        if MARKER not in line:
            continue
        try:
            row = json.loads(line.split(MARKER, 1)[1])
            if not isinstance(row, dict) or row.get("schema") != SCHEMA:
                raise ValueError("unsupported schema")
            if row.get("kind") not in ("sample", "limit") or row.get("scope") != "mach_handler":
                raise ValueError("unsupported kind or scope")
            integer(row.get("trap_id"), "trap_id", -(2**31-1), -1)
            if row.get("tid") is not None:
                integer(row["tid"], "tid", 1, 2**31-1)
            limit = integer(row.get("record_limit"), "record_limit", 1, MAX_RECORDS)
            sequence = integer(row.get("sequence"), "sequence", 1, limit+1)
            notice = row["kind"] == "limit"
            if row.get("limit_scope") != "host_thread_lifetime" or type(row.get("truncated")) is not bool:
                raise ValueError("invalid limit scope or truncation flag")
            if row["truncated"] != notice or (sequence == limit+1) != notice:
                raise ValueError("inconsistent record limit")
            if row.get("wall_clock") != "CLOCK_MONOTONIC" or row.get("cpu_clock") != "CLOCK_THREAD_CPUTIME_ID":
                raise ValueError("unsupported clock")
            for value, validity in (("host_start_ns", "start_valid"), ("wall_ns", "wall_valid"), ("cpu_ns", "cpu_valid")):
                valid = row.get(validity)
                if type(valid) is not bool or valid != (row.get(value) is not None):
                    raise ValueError(f"inconsistent {validity}")
                if valid:
                    integer(row[value], value, 0, 2**64-1)
                if notice and valid:
                    raise ValueError("limit notice cannot contain clock values")
            if row["wall_valid"] and not row["start_valid"]:
                raise ValueError("wall duration without start")
            key = (row["tid"], sequence)
            if key in seen:
                raise ValueError("duplicate thread sequence; split captures/process lifetimes")
            seen.add(key)
            rows.append(row)
        except (ValueError, TypeError, KeyError) as error:
            raise ValueError(f"{source}:{number}: {error}") from error
    return rows


def stats(values):
    ordered = sorted(values)
    def rank(percent):
        if not ordered:
            return None
        return ordered[max(0, (len(ordered)*percent+99)//100-1)]
    return {"count": len(values), "total_ns": sum(values) if values else None,
            "p50_ns": rank(50), "p95_ns": rank(95), "max_ns": max(values) if values else None}


def summarize(rows):
    groups = {}
    notices = [row for row in rows if row["kind"] == "limit"]
    for row in rows:
        if row["kind"] == "sample":
            groups.setdefault((row["tid"], row["trap_id"]), []).append(row)
    output = []
    for (tid, trap), samples in sorted(groups.items(), key=lambda item: (item[0][0] or 0, item[0][1])):
        paired = [r for r in samples if r["wall_valid"] and r["cpu_valid"]]
        residual = [r["wall_ns"]-r["cpu_ns"] for r in paired if r["wall_ns"] >= r["cpu_ns"]]
        output.append({"tid": tid, "trap_id": trap, "samples": len(samples),
                       "handler_wall": stats([r["wall_ns"] for r in samples if r["wall_valid"]]),
                       "current_thread_handler_cpu": stats([r["cpu_ns"] for r in samples if r["cpu_valid"]]),
                       "wall_minus_thread_cpu_unattributed": stats(residual),
                       "cpu_unavailable_samples": sum(not r["cpu_valid"] for r in samples),
                       "cpu_exceeds_wall_samples": sum(r["cpu_ns"] > r["wall_ns"] for r in paired)})
    by_tid = {}
    for row in rows:
        by_tid.setdefault(row["tid"], []).append(row)
    warnings = []
    for tid, thread_rows in by_tid.items():
        sequences = sorted(r["sequence"] for r in thread_rows)
        if sequences != list(range(1, max(sequences)+1)):
            warnings.append(f"tid {tid}: missing records (partial writes/capture or prior lifetime)")
        samples = sum(r["kind"] == "sample" for r in thread_rows)
        if samples == thread_rows[0]["record_limit"] and not any(r["kind"] == "limit" for r in thread_rows):
            warnings.append(f"tid {tid}: cap reached; later truncation is unknown without limit notice")
    return {"schema": SCHEMA, "scope": "mach_handler", "rows": output,
            "limit_notices": notices, "truncated": bool(notices), "warnings": warnings,
            "capture_complete": None, "guest_total_cpu_measured": False,
            "android_runqueue_delay_measured": False,
            "attribution": "current host thread during handler interval only; residual cause unknown"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path)
    args = parser.parse_args()
    print(json.dumps(summarize(parse(args.capture.read_text(), str(args.capture))), indent=2))


if __name__ == "__main__":
    main()
