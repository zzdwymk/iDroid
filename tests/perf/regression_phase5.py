#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline Phase-5 evidence gate. No adb, installation, or input side effects.

A same-build rerun is repeatability evidence, never an optimization regression.
Missing metrics or mismatched instrumentation fail closed as INCOMPLETE.
"""
import argparse
import json
import math
from pathlib import Path
import re
import statistics

from gpu_phase2 import parse_lines, join_command_buffers
from ikernel_phase3 import parse_gpu_log
from system_phase4 import frame_summary, guard_processes, guard_thermal, percentile
from system_phase4_summary import summarize_trial

METRICS = (
    "slide_p95_ms", "gpu_span_p95_ms", "cb_observed_latency_p95_ms",
    "lifecycle_submit_p95_ms", "gpu_host_wall_ms_per_call",
    "mach_wall_p95_ms", "sync_wall_p95_ms",
)
PROTOCOL_KEYS = ("version", "scene", "rounds", "cooldown_s", "instrumentation")


def read_json(path, default=None):
    return json.loads(path.read_text(encoding="utf-8")) if path.is_file() else default


def finite(value):
    return isinstance(value, (int, float)) and not isinstance(value, bool) and math.isfinite(value) and value >= 0


def median(values):
    values = [v for v in values if finite(v)]
    return statistics.median(values) if values else None


def apk_hashes(identity):
    record = identity.get("apk_sha256", {})
    if record.get("returncode") != 0:
        return None
    hashes = re.findall(r"^([0-9a-fA-F]{64})\s+", record.get("stdout", ""), re.M)
    return sorted(h.lower() for h in hashes) or None


def starttimes(snapshot):
    """/proc/stat field 22, parsed after the final ')' in comm; never sum RSS."""
    result = {}
    for pid, record in snapshot.get("critical_processes", {}).items():
        for line in record.get("stdout", "").splitlines():
            match = re.match(r"^(\d+) \(.*\) ([A-Za-z]) (.*)$", line)
            if match and match[1] == str(pid):
                fields = [match[2], *match[3].split()]
                if len(fields) >= 20 and fields[19].isdigit():
                    result[str(pid)] = int(fields[19])
    return result


def ipc_probe_metrics(report):
    mach, sync, strata = [], [], {}
    for trial in (report or {}).get("probe_trials", []):
        if trial.get("trial_complete") is not True:
            continue
        for row in trial.get("rows", []):
            if row.get("backend") != "ikernel-guest":
                continue  # Android sockets/futex are controls, not ikernel IPC evidence.
            value = row.get("wall", {}).get("p95_ns")
            if finite(value):
                key = row["case"] + "/payload=" + str(row.get("payload_bytes", "unknown"))
                strata.setdefault(key, []).append(value / 1e6)
                if row.get("case", "").startswith("mach_msg"):
                    mach.append(value / 1e6)
                if row.get("case", "").startswith(("mach_semaphore", "pthread_", "semaphore_")):
                    sync.append(value / 1e6)
    return {"mach_wall_p95_ms": median(mach), "sync_wall_p95_ms": median(sync),
            "strata": {key: median(group) for key, group in strata.items()}}


def _load_run(directory, mode="normal", ipc_report=None):
    directory = Path(directory)
    identity = read_json(directory / "identity.json", {})
    protocol = read_json(directory / "protocol.json", {})
    summary = read_json(directory / "summary.json", {})
    restored = read_json(directory / "restored.json", {})
    issues, selected = [], []
    values = {k: [] for k in METRICS}
    if summary.get("complete") is not True or summary.get("error") or summary.get("restore_error"):
        issues.append("collector did not complete cleanly")
    if restored.get("verified") is not True:
        issues.append("original Android policy restoration is unverified")
    paths = sorted(directory.glob("[0-9][0-9]-*.json"))
    if len(paths) != len(summary.get("results", [])):
        issues.append("trial files differ from collector summary")
    raw_trials = [read_json(path) for path in paths]
    names = [trial["name"] for trial in raw_trials]
    summary_names = [r.get("name") for r in summary.get("results", [])]
    if len(set(names)) != len(names) or names != summary_names:
        issues.append("trial names/order differ from collector summary")
    if protocol.get("modes") != [trial.get("mode") for trial in raw_trials]:
        issues.append("trial policy order differs from recorded protocol")
    for path, raw in zip(paths, raw_trials):
        if raw.get("mode") != mode:
            continue
        selected.append(raw["name"])
        row = summarize_trial(path)
        for snapshot in (raw["before"], raw["after"]):
            try:
                guard_processes(snapshot)
                guard_thermal(snapshot["thermal"]["parsed"])
            except RuntimeError as error:
                issues.append(f"{raw['name']}: {error}")
        before, after = starttimes(raw["before"]), starttimes(raw["after"])
        if not before or len(before) != len(raw["before"].get("critical_processes", {})) or before != after:
            issues.append(f"{raw['name']}: critical process generation unverified/changed")
        if not row["device_clock_bounded"] or row["possible_ring_overruns"] or not row["critical_process_ids_unchanged"]:
            issues.append(f"{raw['name']}: frame clock/ring/process validity failed")
        if any(status is None or status >= 2 for status in row["thermal_statuses"]):
            issues.append(f"{raw['name']}: thermal guard status invalid")
        for thermal in raw.get("thermal_during", []):
            try:
                guard_thermal(thermal["parsed"])
            except RuntimeError as error:
                issues.append(f"{raw['name']}: {error}")
        start, end = raw.get("device_motion_start_ns"), raw.get("device_motion_end_ns")
        stamps = raw.get("present_timestamps_ns", [])
        if not finite(start) or not finite(end) or end <= start or not stamps or any(not isinstance(t, int) or isinstance(t, bool) or not start <= t <= end for t in stamps):
            issues.append(f"{raw['name']}: invalid raw device-clock frame boundaries")
        elif len(set(stamps)) != len(stamps) or frame_summary(stamps) != raw["frames"]:
            issues.append(f"{raw['name']}: raw frame timestamps disagree with summary")
        for suffix in ("before", "after"):
            if not path.with_name(path.stem + "-" + suffix + ".png").is_file():
                issues.append(f"{raw['name']}: scene screenshot missing")
        # An image's existence is not scene validation; operator review is separately required.
        log = path.with_name(path.stem + "-gpu.log").read_text(encoding="utf-8")
        parsed = parse_lines(log.splitlines(), str(path))
        if parsed["errors"]:
            issues.append(f"{raw['name']}: malformed GPU diagnostic records")
        if re.search(r"pipeline refused:|refusal cache hits [1-9]", log) or any(r["route"] == "refusal_cache" for r in parsed["lifecycle"]):
            issues.append(f"{raw['name']}: pipeline semantic/refusal evidence requires separate correctness review")
        values["slide_p95_ms"].append(row["frames"].get("p95_ms"))
        values["gpu_span_p95_ms"].append(percentile([r["gpu_duration_ms"] for r in parsed["legacy_cb"]], .95))
        if any(r["status"] != 0 for r in parsed["lifecycle"]):
            issues.append(f"{raw['name']}: failed Lifecycle Submit observed")
        life = [r["wall_ns"] / 1e6 for r in parsed["lifecycle"]
                if r["type"] == 536 and r["route"] == "posted" and r["status"] == 0 and r["wall_ns"] >= 0]
        values["lifecycle_submit_p95_ms"].append(percentile(life, .95))
        joined = join_command_buffers(parsed["cb_events"])
        if any(r["missing_events"] or r["issues"] or r.get("status") != 0 for r in joined):
            issues.append(f"{raw['name']}: incomplete/failed command-buffer events observed")
        latencies = [r["observed_posted_to_complete_ns"] / 1e6 for r in joined
                     if not r["missing_events"] and not r["issues"] and r.get("status") == 0
                     and r["observed_posted_to_complete_ns"] is not None]
        values["cb_observed_latency_p95_ms"].append(percentile(latencies, .95))
        ipc_log = parse_gpu_log(log)
        if ipc_log["warnings"]:
            issues.append(f"{raw['name']}: GPU host selector counters disagree")
        host = ipc_log["host_calls"]
        groups = {}
        for window in host:
            groups.setdefault(window["client"], []).append(window)
        interior = [w for group in groups.values() for w in group[1:-1] if .8 <= w["seconds"] <= 1.3]
        calls = sum(w["calls"] for w in interior)
        values["gpu_host_wall_ms_per_call"].append(sum(w["wall_ms_here"] for w in interior) / calls if calls else None)
    if not selected:
        issues.append("no selected-mode trials")
    scene_review = read_json(directory / "scene-review.json", {})
    if scene_review.get("verified") is not True or set(scene_review.get("trials", [])) != set(selected):
        issues.append("operator scene review is missing or does not cover selected trials")
    metrics = {k: median(v) for k, v in values.items()}
    for key, group in values.items():
        if key not in ("mach_wall_p95_ms", "sync_wall_p95_ms") and sum(finite(v) for v in group) != len(selected):
            issues.append("incomplete per-trial metric coverage: " + key)
    probe_metrics = ipc_probe_metrics(ipc_report)
    ipc_strata = probe_metrics.pop("strata")
    metrics.update(probe_metrics)
    return {"directory": str(directory), "identity": identity, "apk_hashes": apk_hashes(identity),
            "protocol": protocol, "mode": mode, "trials": selected, "metrics": metrics, "ipc_strata": ipc_strata, "issues": issues,
            "stability": "verified bounded trials" if not issues else "unverified",
            "note": "Metrics are medians of per-trial summaries. No frame-level significance claim."}


def load_run(directory, mode="normal", ipc_report=None):
    try:
        return _load_run(directory, mode, ipc_report)
    except (OSError, ValueError, KeyError, TypeError) as error:
        return {"directory": str(directory), "identity": {}, "apk_hashes": None, "protocol": {},
                "mode": mode, "trials": [], "metrics": {k: None for k in METRICS}, "ipc_strata": {},
                "issues": ["invalid/incomplete artifact: " + str(error)], "stability": "unverified"}


def compare(before, after, tolerance=.05):
    if not finite(tolerance) or tolerance > 1:
        raise ValueError("tolerance must be finite and in [0, 1]")
    issues = [f"before: {x}" for x in before["issues"]] + [f"after: {x}" for x in after["issues"]]
    for key in ("serial", "model", "android"):
        def value(run):
            item = run["identity"].get(key)
            return item.get("stdout", "").strip() if isinstance(item, dict) and item.get("returncode") == 0 else item if isinstance(item, str) else None
        if not value(before) or value(before) != value(after):
            issues.append("device identity missing/mismatched: " + key)
    for key in PROTOCOL_KEYS:
        if key not in before["protocol"] or before["protocol"].get(key) != after["protocol"].get(key):
            issues.append("protocol missing/mismatched: " + key)
    if not before["apk_hashes"] or not after["apk_hashes"]:
        issues.append("installed APK hashes unavailable")
    elif before["apk_hashes"] == after["apk_hashes"]:
        issues.append("same installed build: repeatability only, not optimization regression")
    if len(before["trials"]) != len(after["trials"]) or len(before["trials"]) < 4:
        issues.append("selected trial counts mismatch or fewer than four per build")
    if before.get("mode") != after.get("mode"):
        issues.append("selected power policy mismatch")
    changes = {}
    regressions = []
    b_strata, a_strata = before.get("ipc_strata", {}), after.get("ipc_strata", {})
    if not b_strata or set(b_strata) != set(a_strata):
        issues.append("guest IPC/sync case-payload coverage missing/mismatched")
    for key in sorted(set(b_strata) & set(a_strata)):
        b, a = b_strata[key], a_strata[key]
        if finite(b) and finite(a):
            regressed = a > b * (1 + tolerance)
            if regressed:
                regressions.append("ipc/" + key)
            changes["ipc/" + key] = {"before": b, "after": a, "delta": a - b,
                                     "status": "regressed" if regressed else "within_budget"}
        else:
            issues.append("invalid guest IPC/sync stratum: " + key)
    for key in METRICS:
        b, a = before["metrics"].get(key), after["metrics"].get(key)
        if not finite(b) or not finite(a):
            issues.append("required metric unavailable: " + key)
            changes[key] = {"before": b, "after": a, "status": "unmeasured"}
            continue
        delta = a - b
        regressed = a > b * (1 + tolerance)
        if regressed:
            regressions.append(key)
        changes[key] = {"before": b, "after": a, "delta": delta,
                        "fraction": delta / b if b else None, "status": "regressed" if regressed else "within_budget"}
    return {"schema": "idroid.phase5.v1", "status": "INCOMPLETE" if issues else "FAIL" if regressions else "PASS",
            "issues": issues, "regressions": regressions, "relative_regression_budget": tolerance,
            "metrics": changes, "before": before, "after": after,
            "limitations": ["PASS means bounded matched regression evidence, not long-run stability or a significance test.",
                            "GPU span is not host encode latency; observed CB callbacks are not exact driver queue instants.",
                            "GPU-host wall/call is not CPU utilization; native Android probes are not Mach IPC."]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path)
    parser.add_argument("--before-ipc", type=Path)
    parser.add_argument("--after-ipc", type=Path)
    parser.add_argument("--mode", choices=["normal", "powersave"], default="normal")
    parser.add_argument("--tolerance", type=float, default=.05)
    parser.add_argument("--output", type=Path, required=True, help="New report path (never overwrite)")
    args = parser.parse_args()
    result = compare(load_run(args.before, args.mode, read_json(args.before_ipc, {}) if args.before_ipc else None),
                     load_run(args.after, args.mode, read_json(args.after_ipc, {}) if args.after_ipc else None), args.tolerance)
    with args.output.open("x", encoding="utf-8") as stream:
        stream.write(json.dumps(result, indent=2, ensure_ascii=False, allow_nan=False) + "\n")
    print(result["status"], args.output)
    raise SystemExit(0 if result["status"] == "PASS" else 1 if result["status"] == "FAIL" else 2)


if __name__ == "__main__":
    main()
