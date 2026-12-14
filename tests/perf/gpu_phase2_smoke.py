#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Opt-in, independent Android GPU-host smoke and diagnostic overhead ABBA.

No APK replacement, production socket, Metal bundle, firmware/Data or CPU-policy
changes. Default only inventories the device. Native smoke is not Settings/guest
IPC, and an empty CB's absent GPU timer is not a zero GPU work measurement.
"""
import argparse
from datetime import datetime
import hashlib
import json
import math
import os
from pathlib import Path
import re
import secrets
import shlex
import statistics

from system_phase4 import Experiment, ROOT, guard_thermal, percentile
from android_state_phase4 import critical_identity
from gpu_phase2 import parse_lines, summarize as summarize_gpu

SCHEMA = "idroid.phase2.client.v1"


def client_summary(text, iterations, buffers):
    records, seen, samples = [], set(), []
    for number, line in enumerate(text.splitlines(), 1):
        if not line.strip():
            continue
        record = json.loads(line)
        if not isinstance(record, dict) or record.get("schema") != SCHEMA:
            raise ValueError(f"client line {number}: bad schema")
        if record.get("kind") not in ("meta", "sample", "end"):
            raise ValueError(f"client line {number}: unknown record")
        if record["kind"] == "sample":
            key = (record.get("case"), record.get("iteration"))
            if key in seen or key[0] not in ("heap_unique", "heap_cached", "empty_cb"):
                raise ValueError("duplicate/unknown client sample")
            seen.add(key)
            for field in ("iteration", "wall_ns", "caller_cpu_ns"):
                value = record.get(field)
                if isinstance(value, bool) or not isinstance(value, int) or value < 0:
                    raise ValueError("invalid client numeric field: " + field)
            if record["case"] == "heap_unique" and not record.get("reply_seq"):
                raise ValueError("unique query is not a verified runtime post")
            if record["case"] == "heap_cached" and record.get("reply_seq") != 0:
                raise ValueError("cached query was not a cache hit")
            if record["case"] == "empty_cb" and record.get("status") != 0:
                raise ValueError("CB completion failed")
            samples.append(record)
        records.append(record)
    metas = [r for r in records if r["kind"] == "meta"]
    ended = [r for r in records if r["kind"] == "end"]
    if len(metas) != 1 or len(ended) != 1 or ended[0].get("status") != "complete":
        raise ValueError("incomplete native client metadata/end marker")
    if metas[0].get("iterations") != iterations or metas[0].get("buffers") != buffers:
        raise ValueError("client protocol mismatch")
    result = {}
    for case, expected in (("heap_unique", iterations), ("heap_cached", iterations), ("empty_cb", buffers)):
        group = [r for r in samples if r["case"] == case]
        if {r["iteration"] for r in group} != set(range(expected)) or len(group) != expected:
            raise ValueError("incomplete client case: " + case)
        result[case] = {"count": len(group)}
        for field in ("wall_ns", "caller_cpu_ns", "wait_completions_call_wall_ns"):
            values = [r[field] / 1e6 for r in group if field in r]
            if values:
                result[case][field.removesuffix("_ns") + "_ms"] = {
                    "median": statistics.median(values), "p95": percentile(values, .95), "max": max(values)}
        if case == "empty_cb":
            timers = [r for r in group if r.get("gpu_start_ns", 0) > 0 and r.get("gpu_end_ns", 0) >= r["gpu_start_ns"]]
            result[case]["gpu_timer_available"] = len(timers)
            result[case]["gpu_timer_unavailable"] = len(group) - len(timers)
        result[case]["cpu_exceeds_wall"] = sum(r["caller_cpu_ns"] > r["wall_ns"] for r in group)
    return result


def trial_script(base, index, mode, socket, iterations, warmup, buffers):
    if not re.fullmatch(r"files/dev/phase2-smoke-[0-9a-f]{12}", base):
        raise ValueError("unsafe development base")
    if mode not in ("off", "on") or not 1 <= index <= 16:
        raise ValueError("invalid trial mode/index")
    if not socket.startswith("@idroid.perf.phase2.") or not re.fullmatch(r"@[a-zA-Z0-9_.-]+", socket):
        raise ValueError("unsafe/non-test socket")
    if not 1 <= iterations <= 512 or not 1 <= warmup <= 64 or not 1 <= buffers <= 64:
        raise ValueError("unbounded client counts")
    trial = base + f"/trial-{index:02d}-{mode}"
    flags = "-v --trace --surface-ram 0" + (" --phase2-timing" if mode == "on" else "")
    lines = [
        "set -eu",
        "base=" + shlex.quote(base),
        "trial=" + shlex.quote(trial),
        "test ! -e \"$trial\"; mkdir \"$trial\"; mkdir \"$trial/tmp\"",
        "target=$(pwd)/$base/bin/gpu-host",
        "client=$(pwd)/$base/bin/client",
        "socket=" + shlex.quote(socket),
        "H=",
        "cleanup() {",
        "  trap - EXIT HUP INT TERM",
        "  if test -n \"$H\" && test \"$(readlink /proc/$H/exe 2>/dev/null)\" = \"$target\"; then",
        "    kill -TERM \"$H\" 2>/dev/null || true",
        "    for n in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30; do",
        "      kill -0 \"$H\" 2>/dev/null || break; sleep .1",
        "    done",
        "    if test \"$(readlink /proc/$H/exe 2>/dev/null)\" = \"$target\"; then kill -KILL \"$H\" 2>/dev/null || true; fi",
        "  fi",
        "  test -z \"$H\" || wait \"$H\" 2>/dev/null || true",
        "}",
        "trap cleanup EXIT HUP INT TERM",
        "HOME=$(pwd)/$trial TMPDIR=$(pwd)/$trial/tmp \"$target\" " + flags + " \"$socket\" > \"$trial/gpu-host.log\" 2>&1 < /dev/null &",
        "H=$!; echo \"$H\" > \"$trial/host.pid\"",
        "ready=0",
        "for n in $(seq 1 100); do",
        "  if grep -q 'listening on' \"$trial/gpu-host.log\"; then ready=1; break; fi",
        "  kill -0 \"$H\" 2>/dev/null || break; sleep .1",
        "done",
        "test \"$ready\" = 1 || { echo 'isolated host failed to become ready'; exit 2; }",
        "\"$client\" \"$socket\" \"$H\" " + f"{iterations} {warmup} {buffers}" + " > \"$trial/client.jsonl\" 2> \"$trial/client-stderr.log\"",
        "echo isolated-trial-complete",
    ]
    return trial, "\n".join(lines)


class Smoke(Experiment):
    def text_file(self, path, required=True, timeout=20):
        return self.command(["exec-out", "run-as", "dev.idroid.panel", "dd", "if=" + path, "status=none"], required=required, timeout=timeout)

    def deploy(self, source, destination, token):
        source = Path(source)
        if not source.is_file():
            raise RuntimeError("Missing reviewed build artifact: " + str(source))
        digest = hashlib.sha256(source.read_bytes()).hexdigest()
        staging = "/data/local/tmp/idroid-phase2-" + token + "-" + Path(destination).name
        self.shell("test ! -e " + shlex.quote(staging))
        self.command(["push", str(source), staging])
        self.app("test ! -e " + shlex.quote(destination) + " && cp " + shlex.quote(staging) + " " + shlex.quote(destination) + " && chmod 700 " + shlex.quote(destination))
        observed = self.app("sha256sum " + shlex.quote(destination))["stdout"].split()[0]
        if observed != digest:
            raise RuntimeError("Deployed artifact hash mismatch")
        return {"source": str(source), "destination": destination, "sha256": digest}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", default=os.environ.get("ANDROID_SERIAL"))
    parser.add_argument("--adb", default="adb")
    parser.add_argument("--out", type=Path)
    parser.add_argument("--run", action="store_true")
    parser.add_argument("--host", type=Path, default=ROOT / "build/gpu/host/bin/gpu-host-phase2")
    parser.add_argument("--host-sha256", default="4754da794222c7cf903c2ab1daf12a355f46f4e1c0a8b03376d0f577f57d394e")
    parser.add_argument("--client", type=Path, default=ROOT / "build/perf/gpu_phase2_smoke/client-android")
    parser.add_argument("--runtime", type=Path, default=ROOT / "build/gpu/official-lib/lib/arm64-v8a/libreims_vgpu.so")
    parser.add_argument("--compiler", type=Path, default=ROOT / "build/gpu/official-lib/lib/arm64-v8a/libreims_vgpu_compile.so")
    parser.add_argument("--blocks", type=int, default=1)
    parser.add_argument("--iterations", type=int, default=128)
    parser.add_argument("--warmup", type=int, default=16)
    parser.add_argument("--buffers", type=int, default=16)
    args = parser.parse_args()
    if not args.serial:
        parser.error("Explicit --serial or ANDROID_SERIAL required")
    if not 1 <= args.blocks <= 4 or not 1 <= args.iterations <= 512 or not 1 <= args.warmup <= 64 or not 1 <= args.buffers <= 64:
        parser.error("blocks=1..4, iterations=1..512, warmup=1..64, buffers=1..64")
    out = args.out or ROOT / "build/perf" / ("phase2-smoke-" + datetime.now().strftime("%Y%m%d-%H%M%S"))
    exp = Smoke(args.adb, args.serial, out)
    rows, error, base = [], None, None
    try:
        exp.command(["get-state"])
        before = exp.snapshot()
        exp.save("before.json", before)
        if not args.run:
            return
        guard_thermal(before["thermal"]["parsed"])
        baseline = critical_identity(before) if before["critical_processes"] else {}
        if hashlib.sha256(args.host.read_bytes()).hexdigest() != args.host_sha256:
            raise RuntimeError("Candidate GPU host SHA differs from reviewed identity")
        token = secrets.token_hex(6)
        base = "files/dev/phase2-smoke-" + token
        exp.app("test ! -e " + shlex.quote(base) + " && mkdir -p files/dev && mkdir " + shlex.quote(base) + " && mkdir " + shlex.quote(base + "/bin") + " " + shlex.quote(base + "/lib"))
        deployed = [exp.deploy(source, base + suffix, token) for source, suffix in (
            (args.host, "/bin/gpu-host"), (args.client, "/bin/client"),
            (args.runtime, "/lib/libreims_vgpu.so"), (args.compiler, "/bin/reims-vgpu-compile"))]
        exp.save("identity.json", {"serial": args.serial, "artifacts": deployed,
                                  "production_was_running": bool(baseline), "device_base": base})
        exp.save("protocol.json", {"instrumentation_series": ["off", "on", "on", "off"] * args.blocks,
                                  "iterations": args.iterations, "warmup": args.warmup, "buffers": args.buffers,
                                  "workload": "native gpulink heap queries + empty CB; no display/guest/Mach"})
        for index, mode in enumerate(["off", "on", "on", "off"] * args.blocks, 1):
            guard_thermal(exp.thermal()["parsed"])
            socket = "@idroid.perf.phase2." + token + "." + str(index)
            trial, script = trial_script(base, index, mode, socket, args.iterations, args.warmup, args.buffers)
            remote = base + f"/trial-{index:02d}-{mode}.sh"
            # Script is small text in a new app-owned file; no uncertain binary exec-in transport.
            exp.app("test ! -e " + shlex.quote(remote) + " && printf %s " + shlex.quote(script) + " > " + shlex.quote(remote))
            executed = exp.command(["shell", "run-as dev.idroid.panel timeout -s TERM -k 5 70 sh " + shlex.quote(remote)], required=False, timeout=80)
            exp.save(f"{index:02d}-{mode}-execution.json", executed)
            log = exp.text_file(trial + "/gpu-host.log", required=False)["stdout"]
            client = exp.text_file(trial + "/client.jsonl", required=False)["stdout"]
            stderr = exp.text_file(trial + "/client-stderr.log", required=False)["stdout"]
            (exp.out / f"{index:02d}-{mode}-gpu.log").write_text(log, encoding="utf-8")
            (exp.out / f"{index:02d}-{mode}-client.jsonl").write_text(client, encoding="utf-8")
            (exp.out / f"{index:02d}-{mode}-client-stderr.log").write_text(stderr, encoding="utf-8")
            if executed["returncode"] != 0:
                raise RuntimeError("Isolated host/client trial failed: " + str(index))
            native = client_summary(client, args.iterations, args.buffers)
            parsed = parse_lines(log.splitlines(), f"trial-{index}")
            if parsed["errors"]:
                raise RuntimeError("Malformed diagnostic records")
            if mode == "off" and (parsed["lifecycle"] or parsed["cb_events"]):
                raise RuntimeError("Disabled instrument unexpectedly emitted diagnostic records")
            if mode == "on" and not parsed["lifecycle"]:
                raise RuntimeError("Enabled Lifecycle instrumentation missing")
            gpu, joined = summarize_gpu(parsed)
            row = {"trial": index, "instrumentation": mode, "native": native,
                   "gpu": gpu, "command_buffers": joined,
                   "diagnostic_lifecycle_records": len(parsed["lifecycle"]),
                   "diagnostic_cb_records": len(parsed["cb_events"]),
                   "gpu_semantics": "Empty CB success checked by native client; absent timer/optional events are not zero work or failure."}
            rows.append(row)
            exp.save(f"{index:02d}-{mode}.json", row)
            guard_thermal(exp.thermal()["parsed"])
        after = exp.snapshot()
        exp.save("after.json", after)
        if (critical_identity(after) if after["critical_processes"] else {}) != baseline:
            raise RuntimeError("Production app/GPU/relay generation changed during smoke")
        exp.save("comparison.json", {"rows": rows,
                 "limitations": ["Separate fresh host per trial; one block is not a significance test.",
                                  "Caller latency includes native transport/allocation/polling; not guest/ikernel latency.",
                                  "No Settings workload, display, shader, pass-level or driver encode timing.",
                                  "Empty CB optional/missed ring-observation events remain explicit."]})
    except (Exception, KeyboardInterrupt) as exc:
        error = f"{type(exc).__name__}: {exc}"
    finally:
        if base:
            # This is only an audit; remote traps own cleanup. Never kill a production process.
            audit = exp.app("target=$(pwd)/" + shlex.quote(base + "/bin/gpu-host") + "; for p in $(ps -o pid= -u $(id -u)); do test \"$(readlink /proc/$p/exe 2>/dev/null)\" != \"$target\" || echo $p; done", required=False)
            exp.save("cleanup-audit.json", audit)
            if audit["returncode"] != 0 or audit["stdout"].strip():
                error = (error + "; " if error else "") + "owned host cleanup unverified"
        exp.save("commands.json", exp.commands)
        exp.save("summary.json", {"complete": error is None, "active": args.run, "error": error,
                                  "trials_completed": len(rows), "device_base": base,
                                  "production_files_changed": False})
    print(json.dumps({"artifacts": str(exp.out), "complete": error is None, "error": error}), flush=True)
    if error:
        raise SystemExit(error)


if __name__ == "__main__":
    main()
