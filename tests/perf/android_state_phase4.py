#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Independent, opt-in Android foreground/background/PiP recovery experiment.

Default: read-only inventory. --run: bounded Settings-cover or HOME transitions,
then restore only iDroid in finally. No CPU/VM/cache writes, kills, installation,
data clearing, or guest input. Use separately AFTER the power-policy ABBA series.
"""
import argparse
from datetime import datetime, timezone
import json
import math
import os
from pathlib import Path
import re
import shlex
import time

from system_phase4 import (Experiment, PACKAGE, ROOT, guard_processes,
                           guard_thermal, parse_latency)

COMPONENT = PACKAGE + "/.MainActivity"
RESUME_COMMAND = ("am start -W --user current -n " + COMPONENT
                  + " --activity-reorder-to-front --activity-single-top")
COVER_COMMAND = ("am start -W --user current -a android.settings.SETTINGS"
                 + " --activity-no-user-action")
HOME_COMMAND = "input keyevent KEYCODE_HOME"


def parse_lifecycle(activity, windows, displays=""):
    """Conservative classification from a *target* ActivityRecord/task and focus.

    Same-ID token summaries do not create a second activity. Missing/null or
    conflicting focus never proves foreground/background; all raw dumps stay.
    """
    target = re.compile(re.escape(PACKAGE) + r"/(?:\.MainActivity|dev\.idroid\.panel\.MainActivity)(?:\s|\})")
    lines = activity.splitlines()
    tasks, records = [], []
    for index, line in enumerate(lines):
        if not line.strip():
            continue
        indent = len(line) - len(line.lstrip())
        while tasks and tasks[-1][0] >= indent:
            tasks.pop()
        if re.search(r"(?:\bTask\{|\bRootTask\s+#)", line):
            tasks.append((indent, line))
        if not (target.search(line) and re.match(
                r"^\s*(?:\*\s*)?(?:Hist\s+#\d+:\s*)?ActivityRecord\{", line)):
            continue
        block = [line]
        for following in lines[index + 1:]:
            if following.strip() and len(following) - len(following.lstrip()) <= indent:
                break
            block.append(following)
        body = "\n".join(block)
        states = set(re.findall(r"\b(?:mState|state)=([A-Z_]+)\b", body))
        flags = re.findall(r"\b(?:mVisibleRequested|mVisible|visible|mClientVisible)=(true|false)\b", body)
        # Only ancestor task/root-task modes count, not an unrelated pinned task.
        ancestry = "\n".join(item[1] for item in tasks)
        pinned = bool(re.search(r"\b(?:mode|windowingMode|mWindowingMode)=(?:pinned|2)\b", ancestry + "\n" + body))
        task_visible = re.findall(r"\b(?:visible|visibleRequested)=(true|false)\b", ancestry)
        record_id = re.search(r"ActivityRecord\{([^\s{}]+)", line).group(1)
        detailed = bool(states or flags or re.search(r"Hist\s+#\d+:", line))
        records.append({"record_id": record_id, "detailed": detailed,
                        "state": next(iter(states)) if len(states) == 1 else None,
                        "visible": True if "true" in flags else False if flags else None,
                        "pinned": pinned, "task_visible": "true" in task_visible,
                        "record": body, "task_context": ancestry})
    # Android repeats one object as an application-token summary. Its missing
    # state/visibility is not a second activity, but a different ID still is.
    groups = {}
    for record in records:
        groups.setdefault(record["record_id"], []).append(record)
    records = []
    for group in groups.values():
        details = [record for record in group if record["detailed"]]
        merged = dict(details[0] if details else group[0])
        merged["summaries"] = [record for record in group if not record["detailed"]]
        merged["occurrences"] = len(group)
        merged["ambiguous_details"] = len(details) > 1
        records.append(merged)
    # New Android/OEM versions expose focus in 'window displays', not 'windows'.
    # Null/missing/conflicting explicit evidence must fail closed.
    focus_candidates = []
    for source, text in (("windows", windows), ("displays", displays)):
        for field, value in re.findall(r"^\s*(mCurrentFocus|mFocusedWindow)\s*=([^\r\n]*)", text, re.M):
            focus_candidates.append({"source": source, "field": field, "value": value.strip()})
    focus_values = {item["value"] for item in focus_candidates}
    focused_window = next(iter(focus_values)) if len(focus_values) == 1 else None
    focus_known = bool(focused_window and re.match(r"^Window\{[^}]+\}", focused_window))
    target_focus = bool(focus_known and re.search(r"(?:^|\s)" + re.escape(PACKAGE) + r"(?:/|\s|\})", focused_window))
    result = {"classification": "unknown", "records": records,
              "focused_window": focused_window, "focus_candidates": focus_candidates,
              "target_focus": target_focus if focus_known else None}
    if len(records) != 1 or any(record["ambiguous_details"] for record in records):
        result["reason"] = "Expected one ActivityRecord ID with one detailed MainActivity record"
        return result
    record = records[0]
    if not record["detailed"]:
        result["reason"] = "Summary-only ActivityRecord cannot prove lifecycle"
        return result
    if record["pinned"] and (record["visible"] is True or record["task_visible"]):
        result["classification"] = "pip"
    elif not record["pinned"] and record["state"] == "RESUMED" and record["visible"] is True and target_focus:
        result["classification"] = "foreground"
    elif not record["pinned"] and record["state"] == "STOPPED" and record["visible"] is False and focus_known and not target_focus:
        result["classification"] = "full-background"
    elif record["visible"] is True:
        result["classification"] = "visible-not-foreground"
    return result


def critical_identity(snapshot):
    """Require PID + /proc/stat starttime, not just names or reusable PID numbers."""
    guard_processes(snapshot)
    identities = {}
    for pid, record in snapshot["critical_processes"].items():
        match = re.search(r"^" + re.escape(pid) + r" \(.*\) (.+)$", record.get("stdout", ""), re.M)
        fields = match.group(1).split() if match else []
        if len(fields) < 20 or not fields[19].isdigit():
            raise RuntimeError("Critical process starttime unavailable: " + pid)
        identities[pid] = int(fields[19])  # field 22; state is field 3.
    return identities


class StateExperiment(Experiment):
    def __init__(self, adb_path, serial, out, command_timeout=8):
        super().__init__(adb_path, serial, out)
        self.command_timeout = command_timeout
        self.deadline = None

    def budget(self, timeout):
        remaining = self.deadline - time.monotonic() if self.deadline is not None else timeout
        if remaining <= 0:
            raise RuntimeError("Bounded group deadline exceeded")
        return min(timeout, self.command_timeout, remaining)

    def command(self, args, required=True, timeout=20):
        return super().command(args, required=required, timeout=self.budget(timeout))

    def observe(self):
        activity = self.shell("dumpsys activity activities")
        windows = self.shell("dumpsys window windows")
        displays = self.shell("dumpsys window displays")
        return {"activity": activity, "windows": windows, "displays": displays,
                "parsed": parse_lifecycle(activity["stdout"], windows["stdout"], displays["stdout"])}

    def screenshot(self, name):
        # Reuse Experiment's native Android screenshot, not the stale panel socket.
        path = self.out / (name + ".png")
        started = time.monotonic()
        record = {"args": ["exec-out", "screencap", "-p"], "artifact": path.name}
        try:
            super().panel(["shot", str(path)], timeout=self.budget(15))
            record.update(returncode=0, stdout="PNG saved", stderr="")
        except (Exception, KeyboardInterrupt) as exc:
            record.update(returncode=None, stdout="", stderr=f"{type(exc).__name__}: {exc}")
            raise
        finally:
            record["elapsed_s"] = time.monotonic() - started
            self.commands.append(record)

    def start_activity(self, script):
        record = self.shell(script)
        if re.search(r"(?:^|\n)(?:Error:|Exception|SecurityException)", record["stdout"]):
            raise RuntimeError("Activity manager rejected transition: " + record["stdout"])
        return record

    def restore(self, baseline, verify_seconds, restore_timeout, name="restored"):
        """One best-effort restore attempt, verified by lifecycle, processes and SF."""
        self.deadline = time.monotonic() + restore_timeout
        result = {"verified": False, "command": RESUME_COMMAND, "samples": []}
        try:
            start = self.device_clock()  # Same device CLOCK_MONOTONIC as SF, before resume.
            result["device_resume_start_ns"] = start
        except (Exception, KeyboardInterrupt) as exc:
            # A missing clock must NOT prevent the finally restore command itself.
            result["clock_error"] = f"{type(exc).__name__}: {exc}"
            start = None
        try:
            result["action"] = self.start_activity(RESUME_COMMAND)
            until = min(self.deadline, time.monotonic() + verify_seconds)
            while time.monotonic() < until:
                sample = {"lifecycle": self.observe()}
                layers = self.shell("dumpsys SurfaceFlinger --list")
                sample["layers"] = layers
                match = re.search(r"^.*?(iDroid panel#\d+).*$", layers["stdout"], re.M)
                fresh = set()
                if match:
                    layer = match.group(1)  # Reacquire; onStop can destroy the old layer.
                    latency = self.shell("dumpsys SurfaceFlinger --latency " + shlex.quote(layer))
                    end = self.device_clock()
                    _, stamps = parse_latency(latency["stdout"])
                    fresh = {stamp for stamp in stamps if start is not None and start < stamp <= end}
                    sample.update(layer=layer, latency=latency, device_sample_end_ns=end,
                                  fresh_present_timestamps_ns=sorted(fresh))
                result["samples"].append(sample)
                if sample["lifecycle"]["parsed"]["classification"] == "foreground" and fresh:
                    snapshot = self.snapshot()
                    result["snapshot"] = snapshot
                    guard_thermal(snapshot["thermal"]["parsed"])
                    if critical_identity(snapshot) != baseline:
                        raise RuntimeError("Critical app/GPU/relay PID/starttime changed; not a same-boot recovery")
                    result["first_fresh_present_after_resume_request_ms"] = (min(fresh) - start) / 1e6
                    self.screenshot(name)
                    result["verified"] = True
                    break
                time.sleep(min(.5, max(0, until - time.monotonic())))
            if not result["verified"]:
                raise RuntimeError("Resume lacked foreground + fresh SF + same critical processes within bound")
        except (Exception, KeyboardInterrupt) as exc:
            result["error"] = f"{type(exc).__name__}: {exc}"
        finally:
            self.save("restored.json", result)
        return result

    def trial(self, index, transition, baseline, dwell, settle, verify_seconds,
              group_timeout, restore_timeout):
        name = f"{index:02d}-{transition}"
        result = {"name": name, "transition": transition, "complete": False,
                  "error": None, "restore_error": None}
        self.deadline = time.monotonic() + group_timeout
        try:
            before = self.snapshot()
            result["before"] = before
            guard_thermal(before["thermal"]["parsed"])
            if critical_identity(before) != baseline:
                raise RuntimeError("Critical processes changed before transition")
            result["before_lifecycle"] = self.observe()
            if result["before_lifecycle"]["parsed"]["classification"] != "foreground":
                raise RuntimeError("Verified initial foreground required")
            self.screenshot(name + "-before")
            result["device_leave_start_ns"] = self.device_clock()
            # Arm finally before dispatch: timeouts can leave uncertain activity state.
            action = COVER_COMMAND if transition == "cover" else HOME_COMMAND
            result["action"] = self.start_activity(action) if transition == "cover" else self.shell(action)
            time.sleep(settle)
            result["away_lifecycle"] = self.observe()
            away = result["away_lifecycle"]["parsed"]["classification"]
            result["observed_state"] = away
            if transition == "cover" and away != "full-background":
                raise RuntimeError("Settings cover did not establish full background: " + away)
            if transition == "home" and away not in ("pip", "full-background"):
                raise RuntimeError("HOME state unverified: " + away)
            self.screenshot(name + "-away")
            until = time.monotonic() + dwell
            samples = result["away_samples"] = []
            while time.monotonic() < until:
                thermal = self.thermal()
                guard_thermal(thermal["parsed"])
                lifecycle = self.observe()
                samples.append({"thermal": thermal, "lifecycle": lifecycle})
                if lifecycle["parsed"]["classification"] != away:
                    raise RuntimeError("Away lifecycle changed during bounded dwell")
                time.sleep(min(1, max(0, until - time.monotonic())))
            result["away_snapshot"] = self.snapshot()
            guard_thermal(result["away_snapshot"]["thermal"]["parsed"])
            if critical_identity(result["away_snapshot"]) != baseline:
                raise RuntimeError("Critical processes changed while away")
            result["after_away_lifecycle"] = self.observe()
            if result["after_away_lifecycle"]["parsed"]["classification"] != away:
                raise RuntimeError("Away lifecycle changed at group boundary")
            result["device_away_end_ns"] = self.device_clock()
        except (Exception, KeyboardInterrupt) as exc:
            result["error"] = f"{type(exc).__name__}: {exc}"
        finally:
            # Even pre-action errors during an armed --run group attempt restoration.
            try:
                result["restore"] = self.restore(baseline, verify_seconds, restore_timeout, name + "-restored")
                result["restore_error"] = result["restore"].get("error")
            except (Exception, KeyboardInterrupt) as exc:
                result["restore_error"] = f"{type(exc).__name__}: {exc}"
            result["complete"] = result["error"] is None and result["restore_error"] is None
            self.save(name + ".json", result)
            self.save("commands.json", self.commands)
            self.deadline = None
        return result


def argument_parser():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", default=os.environ.get("ANDROID_SERIAL"))
    parser.add_argument("--adb", default="adb")
    parser.add_argument("--out", type=Path)
    parser.add_argument("--run", action="store_true", help="Opt in to lifecycle actions; default only reads")
    parser.add_argument("--transition", choices=("cover", "home"), default="cover")
    parser.add_argument("--repeats", type=int, default=1)
    parser.add_argument("--dwell", type=float, default=5)
    parser.add_argument("--settle", type=float, default=2)
    parser.add_argument("--verify-seconds", type=float, default=12)
    parser.add_argument("--command-timeout", type=float, default=8)
    parser.add_argument("--group-timeout", type=float, default=120)
    parser.add_argument("--restore-timeout", type=float, default=45)
    parser.add_argument("--clock-device-path", default="/data/local/tmp/idroid-phase4-clock")
    parser.add_argument("--build-id", help="Externally verified installed build identity; not inferred from HEAD")
    return parser


def main(argv=None):
    parser = argument_parser()
    args = parser.parse_args(argv)
    if not args.serial:
        parser.error("Specify --serial or ANDROID_SERIAL; no implicit device")
    if not 1 <= args.repeats <= 8:
        parser.error("--repeats must be 1..8")
    for key, lo, hi in (("dwell", 1, 30), ("settle", 0, 5), ("verify_seconds", 2, 20),
                        ("command_timeout", 1, 15), ("group_timeout", 30, 180),
                        ("restore_timeout", 10, 60)):
        value = getattr(args, key)
        if not math.isfinite(value) or not lo <= value <= hi:
            parser.error(f"--{key.replace('_', '-')} must be finite and {lo}..{hi}")
    out = args.out or ROOT / "build" / "perf" / ("android-state-" + datetime.now().strftime("%Y%m%d-%H%M%S"))
    exp = StateExperiment(args.adb, args.serial, out, args.command_timeout)
    exp.clock_path = args.clock_device_path
    results, error = [], None
    try:
        exp.command(["get-state"])
        exp.save("protocol.json", {"version": 1, "utc": datetime.now(timezone.utc).isoformat(),
                                  "serial": args.serial, "build_id": args.build_id,
                                  "run": args.run, "transition": args.transition,
                                  "repeats": args.repeats, "dwell_s": args.dwell,
                                  "settle_s": args.settle, "verify_seconds": args.verify_seconds,
                                  "command_timeout_s": args.command_timeout,
                                  "group_timeout_s": args.group_timeout,
                                  "restore_timeout_s": args.restore_timeout,
                                  "clock_device_path": args.clock_device_path,
                                  "limitations": "No link instrumentation or CPU/cache intervention; not ABBA/GPU throughput"})
        inventory = exp.snapshot()
        exp.save("inventory.json", inventory)
        lifecycle = exp.observe()
        exp.save("inventory-lifecycle.json", lifecycle)
        if args.run:
            guard_thermal(inventory["thermal"]["parsed"])
            baseline = critical_identity(inventory)
            if lifecycle["parsed"]["classification"] != "foreground":
                raise RuntimeError("Start with the already booted iDroid verified foreground; do not auto-boot")
            exp.device_clock()  # Fail read-only before first group if native probe is missing.
            for index in range(1, args.repeats + 1):
                result = exp.trial(index, args.transition, baseline, args.dwell, args.settle,
                                   args.verify_seconds, args.group_timeout, args.restore_timeout)
                results.append(result)
                if not result["complete"]:
                    raise RuntimeError(result["error"] or result["restore_error"])
    except (Exception, KeyboardInterrupt) as exc:
        error = f"{type(exc).__name__}: {exc}"
    finally:
        exp.save("commands.json", exp.commands)
        exp.save("summary.json", {"complete": error is None, "active": args.run, "error": error,
                                  "results": [{k: result.get(k) for k in
                                               ("name", "observed_state", "complete", "error", "restore_error")}
                                              for result in results]})
    print(json.dumps({"artifacts": str(exp.out), "complete": error is None, "error": error}), flush=True)
    if error:
        raise SystemExit(error)


if __name__ == "__main__":
    main()
