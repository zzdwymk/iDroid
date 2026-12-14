#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Bounded live iOS performance collection, no install/reboot/data/power writes.

Start with operator-verified Home Screen or Settings main list. Native screenshots
and device-clock frame bounds are kept; GPU buffers/s is never called display FPS.
"""
import argparse
from datetime import datetime
import json
import math
import struct
import os
from pathlib import Path
import re
import subprocess
import time

from system_phase4 import Experiment, PACKAGE, ROOT, guard_processes, guard_thermal, parse_latency, parse_thermal
from android_state_phase4 import critical_identity
from ikernel_phase3 import parse_gpu_log


def kernel_main(snapshot):
    rows = [line.split() for line in snapshot["app_processes"]["stdout"].splitlines()]
    app = [r[0] for r in rows if len(r) >= 3 and r[0].isdigit() and r[2] == PACKAGE]
    if len(app) != 1:
        raise RuntimeError("Expected one existing app process")
    main = [r[0] for r in rows if len(r) >= 3 and r[0].isdigit() and r[1] == app[0] and r[2] == "libikernel.so"]
    if len(main) != 1:
        raise RuntimeError("Expected one running main ikernel child")
    return main[0]


def process_generation(text, pid):
    match = re.search(r"^" + re.escape(str(pid)) + r" \(.*\) (.+)$", text, re.M)
    fields = match[1].split() if match else []
    if len(fields) < 20 or not fields[19].isdigit():
        raise RuntimeError("Kernel process generation unavailable")
    return (str(pid), int(fields[19]))


def call_overview(text):
    parsed = parse_gpu_log(text)
    clients = {}
    for window in parsed["host_calls"]:
        clients.setdefault(window["client"], []).append(window)
    out = []
    for client, windows in clients.items():
        interior = [w for w in windows[1:-1] if .8 <= w["seconds"] <= 1.3]
        calls = sum(w["calls"] for w in interior)
        wall = sum(w["wall_ms_here"] for w in interior)
        out.append({"client": client, "interior_windows": len(interior), "calls": calls,
                    "host_dispatch_wall_ms": wall, "wall_ms_per_call": wall / calls if calls else None,
                    "completion_sleep_excluded": True, "cpu_ms": None})
    return {"clients": out, "parser_warnings": parsed["warnings"],
            "note": "Per-client interior host windows; no CPU/runqueue attribution or exact cross-clock join."}


def android_actions(actions, width, height):
    if not 1 <= width <= 8192 or not 1 <= height <= 8192:
        raise ValueError("Invalid observed screen dimensions")
    commands, i = [], 0
    def coordinate(value, size):
        f = float(value)
        if not math.isfinite(f) or not 0 <= f <= 1:
            raise ValueError("Invalid normalized coordinate")
        return min(size - 1, round(f * size))
    while i < len(actions):
        kind = actions[i]
        if kind == "tap" and i + 3 <= len(actions):
            x, y = coordinate(actions[i + 1], width), coordinate(actions[i + 2], height)
            commands.append(f"input tap {x} {y}"); i += 3
        elif kind == "swipe" and i + 6 <= len(actions):
            xy = [coordinate(actions[i + 1], width), coordinate(actions[i + 2], height),
                  coordinate(actions[i + 3], width), coordinate(actions[i + 4], height)]
            duration = float(actions[i + 5])
            if not math.isfinite(duration) or not 0 < duration <= 5:
                raise ValueError("Invalid bounded swipe duration")
            commands.append("input swipe " + " ".join(map(str, xy)) + " " + str(round(duration * 1000)))
            i += 6
        else:
            raise ValueError("Unknown/truncated touch action")
    if not commands:
        raise ValueError("Empty touch workload")
    return "; ".join(commands)


def coverage(trial):
    witnessed, counts, disjoint = set(), [], 0
    previous = set()
    start, end = trial["device_motion_start_ns"], trial["device_motion_end_ns"]
    for sample in trial["latency_samples"]:
        _, raw = parse_latency(sample["raw"]["stdout"])
        current = {t for t in raw if start <= t <= end}
        counts.append(len(raw))
        if previous and current and not (previous & current):
            disjoint += 1
        ordered = sorted(current)
        witnessed.update(zip(ordered, ordered[1:]))
        if current:
            previous = current
    stamps = trial["present_timestamps_ns"]
    unknown = [{"start_ns": a, "end_ns": b, "gap_ms": (b - a) / 1e6}
               for a, b in zip(stamps, stamps[1:]) if (a, b) not in witnessed]
    seen_gaps = [(b - a) / 1e6 for a, b in witnessed]
    return {"disjoint_snapshot_pairs": disjoint,
            "max_valid_unique_timestamps_per_snapshot": max(counts, default=0),
            "unwitnessed_merged_intervals": unknown,
            "max_same_snapshot_interval_ms": max(seen_gaps, default=None),
            "overlap_risk_detected": bool(disjoint or unknown),
            "note": "No interval removed. Overlap checks do not prove SF exposes every physical frame."}


class Live(Experiment):
    def read_thermal_async(self):
        args = ["shell", "dumpsys thermalservice"]
        started = time.monotonic()
        try:
            r = subprocess.run(self.adb + args, capture_output=True, timeout=10)
            record = {"args": args, "returncode": r.returncode,
                      "stdout": r.stdout.decode("utf-8", "replace"), "stderr": r.stderr.decode("utf-8", "replace")}
        except (OSError, subprocess.TimeoutExpired) as exc:
            record = {"args": args, "returncode": None, "stdout": "", "stderr": str(exc)}
        record["elapsed_s"] = time.monotonic() - started
        # Worker performs no shared file/list writes; caller records after completion.
        return {"raw": record, "parsed": parse_thermal(record["stdout"]) if record["returncode"] == 0 else {"status": None, "current": {}}}

    def focus(self):
        raw = self.shell("dumpsys window displays")["stdout"]
        matches = re.findall(r"mCurrentFocus=(.+)", raw)
        target = re.escape(PACKAGE) + r"/(?:\.MainActivity|dev\.idroid\.panel\.MainActivity)(?:[\s}])"
        if not matches or not re.search(target, matches[0]):
            raise RuntimeError("iDroid not foreground; reject hidden-window timing")
        return matches[0]

    def dimensions(self):
        if not getattr(self, "screen_size", None):
            self.panel(["shot", str(self.out / "android-screen-size.png")])
        return self.screen_size

    def panel(self, args, timeout=15):
        if args[:1] == ["shot"]:
            result = super().panel(args, timeout)
            self.screen_size = struct.unpack(">II", Path(args[1]).read_bytes()[16:24])
            return result
        if getattr(self, "injector", "panel") != "android":
            return super().panel(args, timeout)
        if args == ["swipe", "0.5", "0.985", "0.5", "0.35", "0.35"]:
            # Already verified Home Screen: this bottom-edge Android gesture could
            # trigger Android HOME. Do not send it; never navigate blindly.
            self.commands.append({"args": args, "omitted": "verified Home; avoid Android navigation gesture"})
            return None
        self.focus()
        return self.shell(android_actions(args, *self.dimensions()))

    def motion_command(self, actions):
        if getattr(self, "injector", "panel") == "android":
            return [*self.adb, "shell", android_actions(actions, *self.dimensions())]
        return super().motion_command(actions)

    def motion_budget(self, rounds):
        return min(rounds * 1.2 + 20, 180) if getattr(self, "injector", "panel") == "android" else super().motion_budget(rounds)

    # Override the old experiment intervention: this collector never changes power mode.
    def set_mode(self, mode):
        expected = "0" if mode == "normal" else "1" if mode == "powersave" else None
        if expected is None or self.shell("settings get global low_power")["stdout"].strip() != expected:
            raise RuntimeError("Observed power mode changed; refuse mixed-policy live sample")

    def generation(self, snapshot):
        pid = kernel_main(snapshot)
        record = self.app("cat /proc/" + pid + "/stat")
        return process_generation(record["stdout"], pid)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", default=os.environ.get("ANDROID_SERIAL"))
    parser.add_argument("--adb", default="adb")
    parser.add_argument("--adb-port", type=int, default=5037)
    parser.add_argument("--panel-port", type=int, default=37042)
    parser.add_argument("--scene", choices=("home", "current"), required=True)
    parser.add_argument("--injector", choices=("panel", "android"), default="panel")
    parser.add_argument("--fast-sf", action="store_true", help="0.02s polling sleep and concurrent read-only thermal checks")
    parser.add_argument("--trials", type=int, default=2)
    parser.add_argument("--rounds", type=int, default=8)
    parser.add_argument("--clock-device-path", default="/data/local/tmp/idroid-phase4-clock")
    parser.add_argument("--out", type=Path)
    parser.add_argument("--run", action="store_true", help="Without this flag, read-only inventory")
    args = parser.parse_args()
    if not args.serial:
        parser.error("Explicit serial required")
    if not 1 <= args.trials <= 8 or not 1 <= args.rounds <= 100 or not 1 <= args.adb_port <= 65535 or not 1 <= args.panel_port <= 65535:
        parser.error("Invalid bounded trial/count/port")
    out = args.out or ROOT / "build/perf" / ("v071-live-" + datetime.now().strftime("%Y%m%d-%H%M%S"))
    exp = Live(args.adb, args.serial, out)
    exp.adb = [args.adb, "-P", str(args.adb_port), "-s", args.serial]
    exp.clock_path = args.clock_device_path
    exp.injector = args.injector
    exp.sf_poll_sleep = .02 if args.fast_sf else .2
    exp.thermal_async = exp.read_thermal_async if args.fast_sf else None
    results, error = [], None
    try:
        exp.command(["get-state"])
        before = exp.snapshot(); exp.save("inventory.json", before)
        package = exp.shell("dumpsys package " + PACKAGE)
        version = re.findall(r"versionName=([^\r\n]+)", package["stdout"])
        exp.save("identity.json", {"serial": args.serial, "package": package, "version_names": version,
                                  "scene": args.scene, "live_only": True})
        if args.run:
            if version != ["0.7.1"]:
                raise RuntimeError("Wrong live version; do not auto-install")
            guard_processes(before); guard_thermal(before["thermal"]["parsed"])
            initial = critical_identity(before); initial_kernel = exp.generation(before)
            mode_value = exp.shell("settings get global low_power")["stdout"].strip()
            if mode_value not in ("0", "1"):
                raise RuntimeError("Power policy unavailable")
            mode = "normal" if mode_value == "0" else "powersave"
            exp.device_clock()
            if args.injector == "panel":
                exp.command(["forward", f"tcp:{args.panel_port}", "tcp:27042"])
            os.environ["IDROID_PANEL_PORT"] = str(args.panel_port)
            exp.save("protocol.json", {"trials": args.trials, "rounds": args.rounds, "scene": args.scene,
                                      "power_mode_observed": mode, "power_intervention": False,
                                      "instrumentation": {"sf_poll_sleep_s": exp.sf_poll_sleep, "thermal_interval_s": 5, "concurrent_thermal": args.fast_sf, "gpu_log": "existing -v", "screenshots": "native outside motion"},
                                      "injector": args.injector, "extra_panel_connection": args.injector == "panel", "fast_sf": args.fast_sf,
                                      "operator_declared_scene": args.scene, "scene_review_required": True, "not_long_run_stability": True})
            for i in range(1, args.trials + 1):
                exp.focus()
                result = exp.trial(i, mode, args.scene, args.rounds)
                exp.focus(); exp.set_mode(mode)
                if exp.layer() != result["layer"]:
                    raise RuntimeError("Display layer changed during motion")
                stamps = result["present_timestamps_ns"]
                start, end = result["device_motion_start_ns"], result["device_motion_end_ns"]
                result["edge_silence_ms"] = {"head": (stamps[0] - start) / 1e6 if stamps else None, "tail": (end - stamps[-1]) / 1e6 if stamps else None}
                result["present_count_per_motion_s"] = len(stamps) / ((end - start) / 1e9)
                result["coverage"] = coverage(result)
                exp.save(result["name"] + ".json", result)
                if critical_identity(result["after"]) != initial or exp.generation(result["after"]) != initial_kernel:
                    raise RuntimeError("App/GPU/relay/main kernel PID/starttime changed")
                log = (exp.out / (result["name"] + "-gpu.log")).read_text(encoding="utf-8")
                exp.save(result["name"] + "-calls.json", call_overview(log))
                results.append(result)
            after = exp.snapshot(); exp.save("after.json", after)
            if critical_identity(after) != initial or exp.generation(after) != initial_kernel:
                raise RuntimeError("Live process generation changed at run boundary")
    except (Exception, KeyboardInterrupt) as exc:
        error = f"{type(exc).__name__}: {exc}"
    finally:
        exp.save("commands.json", exp.commands)
        exp.save("summary.json", {"complete": error is None, "error": error, "live_only": True,
                                  "install_reboot_data_clear": False, "power_intervention": False,
                                  "results": [{"name": r["name"], "frames": r["frames"]} for r in results]})
    print(json.dumps({"artifacts": str(exp.out), "complete": error is None, "error": error}), flush=True)
    if error:
        raise SystemExit(error)


if __name__ == "__main__":
    main()
