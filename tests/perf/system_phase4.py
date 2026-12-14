#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Bounded, reversible phase-4 power-policy experiments on a booted iDroid.

Run on the host that owns the authorized adb server and its localhost forwards.
Only changes Android battery-saver mode; never changes thermal limits, VM knobs,
CPU affinity, or other applications. Every command result and raw sample is kept.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
from collections import Counter
from datetime import datetime, timezone
import json
import math
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[2]
PACKAGE = "dev.idroid.panel"


def percentile(values, fraction):
    if not values:
        return None
    values = sorted(values)
    return values[max(0, math.ceil(len(values) * fraction) - 1)]


def parse_latency(text):
    """Keep actual-present timestamps; reject pending/zero sentinel rows."""
    lines = text.splitlines()
    period = int(lines[0]) if lines and lines[0].isdigit() else None
    stamps = set()
    for line in lines[1:]:
        parts = line.split()
        if len(parts) == 3 and all(p.isdigit() for p in parts):
            stamp = int(parts[1])
            if 0 < stamp < (1 << 62):
                stamps.add(stamp)
    return period, stamps


def frame_summary(stamps):
    stamps = sorted(set(stamps))
    gaps = [(b - a) / 1e6 for a, b in zip(stamps, stamps[1:])]
    return {
        "frames": len(stamps), "intervals": len(gaps),
        "span_s": (stamps[-1] - stamps[0]) / 1e9 if gaps else None,
        "present_rate_over_span": 1000 * len(gaps) / sum(gaps) if gaps else None,
        "p50_ms": percentile(gaps, .5), "p95_ms": percentile(gaps, .95),
        "max_ms": max(gaps) if gaps else None,
        "over_25ms": sum(g > 25 for g in gaps),
        "over_100ms": sum(g >= 100 for g in gaps),
        "histogram_ms": dict(sorted(Counter(round(g) for g in gaps).items())),
        "note": "All intervals retained, including pauses/stalls. Present rate is not GPU throughput.",
    }


def parse_thermal(text):
    # Cached temperatures can be minutes stale: use only the current HAL section.
    current = text.split("Current temperatures from HAL:", 1)
    temps = {}
    if len(current) == 2:
        section = current[1].split("Current cooling devices from HAL:", 1)[0]
        for value, name, status in re.findall(
                r"Temperature\{mValue=([\d.]+), mType=\d+, mName=([^,]+), mStatus=(\d+)\}", section):
            temps[name] = {"celsius": float(value), "status": int(status)}
    status = re.search(r"Thermal Status: (\d+)", text)
    return {"status": int(status.group(1)) if status else None, "current": temps}


def guard_thermal(thermal):
    if thermal["status"] is None or not thermal["current"]:
        raise RuntimeError("Current thermal telemetry unavailable; refuse active experiment")
    if thermal["status"] >= 2:
        raise RuntimeError("Stop: Android thermal status >= MODERATE")
    for name, item in thermal["current"].items():
        value = item["celsius"]
        if not math.isfinite(value):
            raise RuntimeError(f"Invalid current temperature for {name}: {value}")
        limit = 42 if name == "battery" else 43 if name == "skin" else 80 if name.startswith(("CPU", "GPU")) else None
        if item["status"] >= 2 or (limit is not None and value >= limit):
            raise RuntimeError(f"Stop: temperature/status guard for {name}: {item}")


def parse_gpu(text):
    display = []
    for n, seconds in re.findall(r"the display: (\d+) frames to the app in ([\d.]+) s", text):
        n, seconds = int(n), float(seconds)
        if seconds > 0:
            display.append({"frames": n, "seconds": seconds, "fps": n / seconds})
    gpu = []
    for client, n, seconds, total, longest in re.findall(
            r"the GPU: (.+?): (\d+) command buffers in ([\d.]+) s, ([\d.]+) ms of the GPU's time \(longest ([\d.]+)\)", text):
        n, seconds = int(n), float(seconds)
        if seconds > 0:
            gpu.append({"client": client, "buffers": n, "seconds": seconds,
                        "buffers_per_s": n / seconds, "gpu_ms": float(total), "longest_ms": float(longest)})
    calls = [{"client": c, "count": int(n), "seconds": float(s), "host_ms": float(ms)}
             for c, n, s, ms in re.findall(r"calls: (.+?): (\d+) in ([\d.]+) s, ([\d.]+) ms here", text)]
    return {"display_windows": display, "gpu_windows": gpu, "call_windows": calls,
            "note": "Whole log windows emitted during motion; boundary windows can straddle setup/idle."}


def abba_series(blocks):
    """ABBA blocks, not individual frames, are experimental replicates."""
    if not 1 <= blocks <= 16:
        raise ValueError("ABBA blocks must be 1..16")
    return ["normal", "powersave", "powersave", "normal"] * blocks


def guard_processes(snapshot):
    records = snapshot.get("critical_processes", {})
    if not records:
        raise RuntimeError("Critical process inventory is empty; iDroid is not verified running")
    if any(record.get("returncode", 0) != 0 for record in records.values()):
        raise RuntimeError("Critical process status unavailable")
    if "app_processes" in snapshot:
        names = {parts[2] for line in snapshot["app_processes"]["stdout"].splitlines()
                 if len(parts := line.split()) >= 3 and parts[0].isdigit()}
        required = {PACKAGE, "libgpuhost.so", "libidroidrelay.so"}
        if not required <= names:
            raise RuntimeError("Critical app/GPU/relay process missing: " + ", ".join(sorted(required - names)))


class Experiment:
    def __init__(self, adb_path, serial, out):
        self.adb = [adb_path, "-s", serial]
        self.out = Path(out)
        self.out.mkdir(parents=True, exist_ok=False)
        self.commands = []
        self.clock_path = "/data/local/tmp/idroid-phase4-clock"

    def save(self, name, data):
        (self.out / name).write_text(json.dumps(data, indent=2, ensure_ascii=False), encoding="utf-8")

    def command(self, args, required=True, timeout=20):
        started = time.monotonic()
        try:
            result = subprocess.run(self.adb + args, capture_output=True, timeout=timeout)
            record = {"args": args, "returncode": result.returncode,
                      "stdout": result.stdout.decode("utf-8", "replace"),
                      "stderr": result.stderr.decode("utf-8", "replace")}
        except subprocess.TimeoutExpired as exc:
            record = {"args": args, "returncode": None, "stdout": (exc.stdout or b"").decode("utf-8", "replace"),
                      "stderr": "timeout"}
        except OSError as exc:
            record = {"args": args, "returncode": None, "stdout": "", "stderr": str(exc)}
        record["elapsed_s"] = time.monotonic() - started
        self.commands.append(record)
        if required and record["returncode"] != 0:
            self.save("commands.json", self.commands)
            raise RuntimeError(f"ADB failed: {args}: {record['stderr']}")
        return record

    def shell(self, script, required=True):
        return self.command(["shell", script], required=required)

    def app(self, script, required=True):
        return self.shell("run-as " + PACKAGE + " sh -c " + shlex.quote(script), required=required)

    def device_clock(self):
        value = int(self.shell(shlex.quote(self.clock_path))["stdout"].strip())
        if value <= 0:
            raise RuntimeError("Invalid device monotonic clock")
        return value

    def thermal(self):
        record = self.shell("dumpsys thermalservice")
        return {"raw": record, "parsed": parse_thermal(record["stdout"])}

    def snapshot(self):
        scripts = {
            "memory": "cat /proc/meminfo",
            "vmstat": "cat /proc/vmstat",
            "cpu_stat": "cat /proc/stat",
            "processes": "ps -A -o USER,PID,PPID,NAME,PCY",
            "battery": "dumpsys battery",
            "brightness": "settings get system screen_brightness; settings get system screen_brightness_mode",
            "render_args": "run-as dev.idroid.panel sh -c 'for f in files/gpu-host.args files/gpu-host.args.run files/ikernel.args files/ikernel.args.run; do echo $f; if test -f $f; then cat $f; fi; done'",
            "policies": "for p in /sys/devices/system/cpu/cpufreq/policy*; do echo $p; for n in affected_cpus scaling_governor scaling_cur_freq scaling_min_freq scaling_max_freq; do echo $n; cat $p/$n; done; done",
            "display": "dumpsys display",
            "settings": "settings get global low_power; settings get system peak_refresh_rate; settings get system min_refresh_rate; settings get global cached_apps_freezer; settings get global activity_manager_constants",
        }
        data = {name: self.shell(script, required=False) for name, script in scripts.items()}
        data["thermal"] = self.thermal()
        procs = self.app("ps -o PID,PPID,NAME,PCY -u $(id -u)")
        data["app_processes"] = procs
        pids = []
        for line in procs["stdout"].splitlines():
            cols = line.split()
            if len(cols) >= 3 and cols[0].isdigit() and cols[2] in (PACKAGE, "libgpuhost.so", "libidroidrelay.so"):
                pids.append(int(cols[0]))
        data["critical_processes"] = {str(pid): self.app(f"cat /proc/{pid}/status /proc/{pid}/cgroup /proc/{pid}/stat /proc/{pid}/cmdline", required=False) for pid in pids}
        return data

    def panel(self, args, timeout=15):
        if args[:1] == ["shot"]:
            # The kernel panel socket can expose an old CPU frame during GPU rendering.
            # Verify the Android compositor picture, not that cached screenshot.
            result = subprocess.run(self.adb + ["exec-out", "screencap", "-p"],
                                    capture_output=True, timeout=timeout, check=True)
            if not result.stdout.startswith(b"\x89PNG\r\n\x1a\n"):
                raise RuntimeError("Android screenshot is not a PNG")
            Path(args[1]).write_bytes(result.stdout)
            return result
        return subprocess.run([sys.executable, str(ROOT / "tools" / "panel.py"), *args],
                              capture_output=True, timeout=timeout, check=True)

    def layer(self):
        raw = self.shell("dumpsys SurfaceFlinger --list")["stdout"]
        match = re.search(r"^.*?(iDroid panel#\d+).*$", raw, re.M)
        if not match:
            raise RuntimeError("iDroid GPU display layer absent")
        return match.group(1)

    def log_size(self):
        return int(self.app("stat -c %s files/gpu-host.log")["stdout"].strip())

    def log_segment(self, start, end):
        if end < start:
            raise RuntimeError("GPU log rotated/truncated during trial")
        if end - start > 16 * 1024 * 1024:
            raise RuntimeError("GPU segment exceeds 16 MiB bound")
        block = 65536
        skip, prefix = divmod(start, block)
        count = math.ceil((end - start + prefix) / block)
        if not count:
            return ""
        cmd = [*self.adb, "exec-out", "run-as", PACKAGE, "dd", "if=files/gpu-host.log",
               f"bs={block}", f"skip={skip}", f"count={count}", "status=none"]
        result = subprocess.run(cmd, capture_output=True, timeout=30, check=True)
        data = result.stdout[prefix:prefix + end - start]
        if len(data) != end - start:
            raise RuntimeError("Incomplete GPU log segment")
        # Offset can fall inside an unfinished line: don't parse the first/last line.
        text = data.decode("utf-8", "replace")
        return text.partition("\n")[2].rsplit("\n", 1)[0] + "\n"

    def set_mode(self, mode):
        expected = "1" if mode == "powersave" else "0"
        self.shell("cmd power set-mode " + expected)
        observed = self.shell("settings get global low_power")["stdout"].strip()
        if observed != expected:
            raise RuntimeError(f"Battery-saver state mismatch: expected {expected}, got {observed}")

    def motion_command(self, actions):
        return [sys.executable, str(ROOT / "tools" / "panel.py"), *actions]

    def motion_budget(self, rounds):
        return min(rounds * .8 + 20, 90)

    def trial(self, index, mode, scene, rounds):
        name = f"{index:02d}-{mode}-{scene}"
        print("trial", name, flush=True)
        guard_thermal(self.thermal()["parsed"])
        self.set_mode(mode)
        time.sleep(2)
        if scene != "current":
            self.panel(["swipe", "0.5", "0.985", "0.5", "0.35", "0.35"])
            time.sleep(1)
        if scene == "settings":
            self.panel(["tap", "0.625", "0.673"])
            time.sleep(2)
            self.panel(["tap", "0.5", "0.04"])
            self.panel(["swipe", "0.5", "0.28", "0.5", "0.82", "0.4"] * 3)
            time.sleep(1)
        if scene == "current":
            # Operator verifies the current Settings list once; no taps or navigation
            # that could silently select a different pane between power-policy trials.
            self.panel(["swipe", "0.5", "0.28", "0.5", "0.82", "0.4"] * 3)
            time.sleep(1)
        # A screenshot demonstrates scene selection instead of assuming touches arrived.
        self.panel(["shot", str(self.out / (name + "-before.png"))])
        before = self.snapshot()
        guard_thermal(before["thermal"]["parsed"])
        guard_processes(before)
        layer = self.layer()
        pre_motion = self.shell("dumpsys SurfaceFlinger --latency " + shlex.quote(layer))
        _, old_stamps = parse_latency(pre_motion["stdout"])
        watermark = max(old_stamps, default=0)
        self.shell("dumpsys SurfaceFlinger --latency-clear " + shlex.quote(layer))
        offset = self.log_size()
        actions = []
        for _ in range(rounds):
            if scene in ("settings", "current"):
                actions += ["swipe", "0.5", "0.82", "0.5", "0.28", "0.4", "swipe", "0.5", "0.28", "0.5", "0.82", "0.4"]
            else:
                actions += ["swipe", "0.8", "0.5", "0.2", "0.5", "0.4", "swipe", "0.2", "0.5", "0.8", "0.5", "0.4"]
        samples, stamps, thermals = [], set(), []
        device_start_ns = self.device_clock()
        started = time.monotonic()
        thermal_capture = getattr(self, "thermal_async", None)
        thermal_executor = ThreadPoolExecutor(max_workers=1) if thermal_capture else None
        thermal_future = None
        with (self.out / (name + "-injector.txt")).open("wb") as stream:
            proc = subprocess.Popen(self.motion_command(actions), stdout=stream, stderr=stream)
            try:
                next_thermal = started + 5
                deadline = started + self.motion_budget(rounds)
                while proc.poll() is None:
                    if time.monotonic() > deadline:
                        raise RuntimeError("Input injector exceeded bounded duration")
                    record = self.shell("dumpsys SurfaceFlinger --latency " + shlex.quote(layer))
                    period, current = parse_latency(record["stdout"])
                    samples.append({"elapsed_s": time.monotonic() - started, "period_ns": period, "raw": record})
                    stamps.update(stamp for stamp in current if stamp >= device_start_ns)
                    if thermal_future is not None and thermal_future.done():
                        sample = thermal_future.result()
                        self.commands.append(sample["raw"])
                        thermals.append(sample)
                        guard_thermal(sample["parsed"])
                        thermal_future = None
                    if time.monotonic() >= next_thermal and thermal_future is None:
                        if thermal_executor:
                            thermal_future = thermal_executor.submit(thermal_capture)
                        else:
                            sample = self.thermal()
                            thermals.append(sample)
                            guard_thermal(sample["parsed"])
                        next_thermal = time.monotonic() + 5
                    time.sleep(getattr(self, "sf_poll_sleep", .2))
                if proc.returncode:
                    raise RuntimeError(f"Input injector failed: {proc.returncode}")
            finally:
                if proc.poll() is None:
                    proc.kill()
                proc.wait(timeout=5)
                if thermal_executor:
                    try:
                        if thermal_future is not None:
                            sample = thermal_future.result(timeout=20)
                            self.commands.append(sample["raw"])
                            thermals.append(sample)
                            guard_thermal(sample["parsed"])
                    finally:
                        thermal_executor.shutdown(wait=True)
        elapsed = time.monotonic() - started
        device_end_ns = self.device_clock()
        if device_end_ns <= device_start_ns:
            raise RuntimeError("Device monotonic clock did not advance")
        final = self.shell("dumpsys SurfaceFlinger --latency " + shlex.quote(layer))
        _, current = parse_latency(final["stdout"])
        stamps.update(stamp for stamp in current if stamp >= device_start_ns)
        samples.append({"elapsed_s": elapsed, "raw": final})
        stamps = {stamp for stamp in stamps if stamp <= device_end_ns}
        end = self.log_size()
        log = self.log_segment(offset, end)
        (self.out / (name + "-gpu.log")).write_text(log, encoding="utf-8")
        after = self.snapshot()
        self.panel(["shot", str(self.out / (name + "-after.png"))])
        result = {"name": name, "mode": mode, "scene": scene, "rounds": rounds,
                  "motion_wall_s": elapsed, "layer": layer, "before": before, "after": after,
                  "pre_motion_latency": pre_motion, "pre_motion_watermark_ns": watermark,
                  "device_motion_start_ns": device_start_ns, "device_motion_end_ns": device_end_ns,
                  "thermal_during": thermals, "latency_samples": samples,
                  "present_timestamps_ns": sorted(stamps), "frames": frame_summary(stamps), "gpu": parse_gpu(log),
                  "gpu_offset_start": offset, "gpu_offset_end": end}
        self.save(name + ".json", result)
        guard_processes(after)
        if set(before["critical_processes"]) != set(after["critical_processes"]):
            raise RuntimeError("Critical app/GPU/relay process set changed during trial")
        if len(stamps) < 20:
            raise RuntimeError("Too few fresh presents; refuse an unverified motion sample")
        guard_thermal(after["thermal"]["parsed"])
        print(json.dumps({"name": name, "frames": result["frames"]}), flush=True)
        return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", default=os.environ.get("ANDROID_SERIAL"))
    parser.add_argument("--adb", default="adb")
    parser.add_argument("--clock-device-path", default="/data/local/tmp/idroid-phase4-clock", help="NDK-built system_phase4_clock.c deployed as an executable")
    parser.add_argument("--out", type=Path)
    parser.add_argument("--run", action="store_true", help="Without this flag, collect read-only inventory only")
    parser.add_argument("--scene", choices=["home", "settings", "current"], default="current")
    parser.add_argument("--series", default="normal,powersave,powersave,normal,normal,powersave,powersave,normal")
    parser.add_argument("--blocks", type=int, help="Generate 1..16 complete independent ABBA blocks; overrides --series")
    parser.add_argument("--build-id", help="Optional externally verified build identity; never inferred from source HEAD")
    parser.add_argument("--rounds", type=int, default=8)
    parser.add_argument("--cooldown", type=float, default=15)
    args = parser.parse_args()
    if not args.serial:
        parser.error("Specify --serial or ANDROID_SERIAL (no hardcoded phone)")
    if args.blocks is not None and not 1 <= args.blocks <= 16:
        parser.error("--blocks must be 1..16")
    modes = abba_series(args.blocks) if args.blocks is not None else args.series.split(",")
    if any(m not in ("normal", "powersave") for m in modes) or not 1 <= len(modes) <= 64:
        parser.error("--series must contain 1..64 normal/powersave modes")
    if not 1 <= args.rounds <= 100 or not 0 <= args.cooldown <= 120:
        parser.error("--rounds must be 1..100 and --cooldown 0..120 seconds")
    out = args.out or ROOT / "build" / "perf" / ("phase4-" + datetime.now().strftime("%Y%m%d-%H%M%S"))
    exp = Experiment(args.adb, args.serial, out)
    exp.clock_path = args.clock_device_path
    original = None
    results = []
    error = None
    restore_error = None
    try:
        exp.command(["get-state"])
        exp.save("identity.json", {"utc": datetime.now(timezone.utc).isoformat(), "serial": args.serial,
                                  "model": exp.shell("getprop ro.product.model"),
                                  "android": exp.shell("getprop ro.build.version.release"),
                                   "build_id": args.build_id,
                                   "package": exp.shell("dumpsys package " + PACKAGE),
                                   "apk_sha256": exp.shell("for p in $(pm path " + PACKAGE + "); do p=${p#package:}; sha256sum \"$p\"; done", required=False)})
        exp.save("protocol.json", {"version": 2, "modes": modes, "blocks": args.blocks,
                                  "scene": args.scene, "rounds": args.rounds, "cooldown_s": args.cooldown,
                                  "clock_path": args.clock_device_path,
                                  "instrumentation": "SF polling 0.2s; thermal 5s; verbose GPU log; native screenshots outside motion"})
        exp.save("inventory.json", exp.snapshot())
        if args.run:
            candidate = exp.shell("settings get global low_power")["stdout"].strip()
            if candidate not in ("0", "1"):
                raise RuntimeError("Cannot determine initial battery-saver mode")
            original = candidate
            exp.save("restore-plan.json", {"low_power": original, "command": "cmd power set-mode " + original})
            exp.device_clock()  # Fail before any active inputs/settings if the probe is absent.
            exp.command(["forward", "tcp:27042", "tcp:27042"])
            # One identical unmeasured warm-up minimizes pipeline/cache cold-start bias.
            if args.scene != "current":
                exp.panel(["swipe", "0.5", "0.985", "0.5", "0.35", "0.35"])
            if args.scene == "settings":
                exp.panel(["tap", "0.625", "0.673"])
                time.sleep(2)
                exp.panel(["swipe", "0.5", "0.82", "0.5", "0.28", "0.4", "swipe", "0.5", "0.28", "0.5", "0.82", "0.4"])
            for index, mode in enumerate(modes, 1):
                results.append(exp.trial(index, mode, args.scene, args.rounds))
                exp.save("summary.json", {"complete": False, "results": [{"name": r["name"], "frames": r["frames"]} for r in results]})
                if index < len(modes):
                    time.sleep(args.cooldown)
    except (Exception, KeyboardInterrupt) as exc:
        error = f"{type(exc).__name__}: {exc}"
    finally:
        if original is not None:
            try:
                exp.set_mode("powersave" if original == "1" else "normal")
                exp.save("restored.json", {"low_power": original, "verified": True})
            except Exception as exc:
                restore_error = str(exc)
                exp.save("restored.json", {"low_power": original, "verified": False, "error": restore_error})
        exp.save("commands.json", exp.commands)
        exp.save("summary.json", {"complete": error is None and restore_error is None, "error": error,
                                 "restore_error": restore_error,
                                 "results": [{"name": r["name"], "frames": r["frames"]} for r in results]})
    print("artifacts:", exp.out, flush=True)
    if error or restore_error:
        sys.exit(error or ("RESTORE FAILED: " + restore_error))


if __name__ == "__main__":
    main()
