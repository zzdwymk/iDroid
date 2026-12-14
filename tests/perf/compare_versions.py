#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Safe preparation for matched iDroid APK-version tests on one authorized phone.

Default is read-only. --prepare-data copies complete app-owned files and prefs to
TWO independent new directories; the original stays in place and is never erased.
APK activation/installation is deliberately a separate reviewed step.
"""
import argparse
from datetime import datetime
import json
import os
from pathlib import Path, PurePosixPath
import re
import secrets
import shlex

from system_phase4 import Experiment, PACKAGE, ROOT, guard_thermal

APP_HOME = "/data/user/0/" + PACKAGE
RESERVE_KB = 50 * 1024 * 1024


def device_path(home, relative):
    if home != APP_HOME:
        raise ValueError("Unverified application home")
    path = PurePosixPath(relative)
    if path.is_absolute() or not path.parts or any(p in (".", "..") for p in path.parts):
        raise ValueError("Unsafe app-relative path")
    if not re.fullmatch(r"perf-version-compare-[0-9a-f]{12}(?:/(?:current|v07|original)(?:/(?:files|shared_prefs))?)?", relative):
        raise ValueError("Path is outside new comparison scope")
    return str(PurePosixPath(home) / path)


def parse_df(text):
    for line in text.splitlines():
        cols = line.split()
        if len(cols) >= 6 and all(c.isdigit() for c in cols[1:4]):
            return {"total_kb": int(cols[1]), "used_kb": int(cols[2]), "available_kb": int(cols[3])}
    raise ValueError("Cannot verify /data free space")


def parse_du(text):
    result = {}
    for line in text.splitlines():
        cols = line.split()
        if len(cols) == 2 and cols[0].isdigit():
            result[cols[1]] = int(cols[0])
    return result


def capacity_guard(available, files_kb, prefs_kb):
    if any(type(v) is not int or v < 0 for v in (available, files_kb, prefs_kb)) or files_kb == 0:
        raise ValueError("Invalid data size/free-space evidence")
    needed = 2 * (files_kb + prefs_kb) + RESERVE_KB
    if available < needed:
        raise RuntimeError(f"Insufficient space: need >= {needed} KiB, got {available}")
    return needed


def copy_command(home, base, variant, component):
    if variant not in ("current", "v07") or component not in ("files", "shared_prefs"):
        raise ValueError("Unknown version/component")
    destination = device_path(home, base + "/" + variant + "/" + component)
    source = home + "/" + component
    parent = device_path(home, base + "/" + variant)
    # Verify absolute scope, source ownership boundary and absent destination before copy.
    # -a creates independent regular files (NOT -al/hardlinks to the original).
    script = " && ".join([
        "test \"$(pwd)\" = " + shlex.quote(home),
        "test -d " + shlex.quote(source), "test ! -L " + shlex.quote(source),
        "test -d " + shlex.quote(parent), "test ! -L " + shlex.quote(parent),
        "test ! -e " + shlex.quote(destination),
        "cp -a --preserve=x " + shlex.quote(source) + " " + shlex.quote(destination),
    ])
    return source, destination, script


class Comparison(Experiment):
    def controls(self, prefix=""):
        # Hash small control/preferences files; no guest/user plist content is published.
        names = [prefix + p for p in ("files/gpu-host.args", "files/ikernel.args",
                 "files/root/System/Library/xpc/launchd.plist",
                 "files/root/private/var/mobile/Library/Preferences/.GlobalPreferences.plist")]
        script = "for f in " + " ".join(shlex.quote(p) for p in names) + "; do if test -f \"$f\"; then stat -c '%i %s %Y %n' \"$f\"; sha256sum \"$f\"; else echo ABSENT:\"$f\"; fi; done"
        return self.app(script)

    def prepare(self):
        home = self.app("pwd")["stdout"].strip()
        if home != APP_HOME:
            raise RuntimeError("Unexpected app home; refuse copying")
        size = self.app("du -sk files shared_prefs", required=True,)
        sizes = parse_du(size["stdout"])
        if set(sizes) != {"files", "shared_prefs"}:
            raise RuntimeError("Incomplete original size inventory")
        disk = self.shell("df -k /data")
        space = parse_df(disk["stdout"])
        required = capacity_guard(space["available_kb"], sizes["files"], sizes["shared_prefs"])
        self.save("capacity.json", {"source_sizes_kb": sizes, "space": space, "required_kb": required})
        # Stop ONLY the explicitly selected app before freezing mutable data. No clear-data.
        self.shell("am force-stop " + PACKAGE)
        procs = self.app("ps -o PID,PPID,NAME -u $(id -u)")
        names = {c[2] for line in procs["stdout"].splitlines() if len(c := line.split()) >= 3 and c[0].isdigit()}
        if names - {"sh", "ps", "run-as"}:
            raise RuntimeError("App/guest/GPU still running; refuse non-quiescent copy")
        before = self.controls(); self.save("original-controls.json", before)
        base = "perf-version-compare-" + secrets.token_hex(6)
        absolute = device_path(home, base)
        self.app("test ! -e " + shlex.quote(absolute) + " && mkdir " + shlex.quote(absolute) + " && mkdir " +
                 " ".join(shlex.quote(device_path(home, base + "/" + v)) for v in ("current", "v07", "original")))
        plan = {"schema": "idroid.version-data.v1", "serial": self.adb[-1], "package": PACKAGE,
                "home": home, "base": base, "absolute_base": absolute, "active": "original",
                "copies_complete": False, "original_moved": False,
                "original_files": home + "/files", "original_preferences": home + "/shared_prefs",
                "preserved_original_files": device_path(home, base + "/original/files"),
                "preserved_original_preferences": device_path(home, base + "/original/shared_prefs"),
                "note": "Original remains untouched/in place at preparation; activation requires verified stopped app and separate journaled moves."}
        self.save("data-plan.json", plan)
        for variant in ("current", "v07"):
            for component in ("shared_prefs", "files"):
                source, destination, script = copy_command(home, base, variant, component)
                print("copy", variant, component, flush=True)
                result = self.command(["shell", "run-as " + PACKAGE + " sh -c " + shlex.quote(script)], required=False, timeout=1200)
                self.save(variant + "-" + component + "-copy.json", result)
                if result["returncode"] != 0:
                    raise RuntimeError("Copy failed; original retained: " + variant + "/" + component)
                newer = self.app("du -sk " + shlex.quote(destination))
                parsed = parse_du(newer["stdout"])
                if destination not in parsed or abs(parsed[destination] - sizes[component]) > max(1024, sizes[component] // 100):
                    raise RuntimeError("Copy size discrepancy; original retained")
            self.save(variant + "-controls.json", self.controls(base + "/" + variant + "/"))
            guard_thermal(self.thermal()["parsed"])
        after = self.controls(); self.save("original-controls-after.json", after)
        if before["stdout"] != after["stdout"]:
            raise RuntimeError("Original control metadata changed during copying")
        procs = self.app("ps -o PID,PPID,NAME -u $(id -u)")
        names = {c[2] for line in procs["stdout"].splitlines() if len(c := line.split()) >= 3 and c[0].isdigit()}
        if names - {"sh", "ps", "run-as"}:
            raise RuntimeError("App relaunched during copy; reject consistency")
        plan["copies_complete"] = True
        self.save("data-plan.json", plan)
        return plan


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", default=os.environ.get("ANDROID_SERIAL"))
    parser.add_argument("--adb", default="adb")
    parser.add_argument("--out", type=Path)
    parser.add_argument("--prepare-data", action="store_true", help="Stop only iDroid and create TWO new independent data copies; never erase/move original")
    args = parser.parse_args()
    if not args.serial: parser.error("Explicit --serial/ANDROID_SERIAL required")
    out = args.out or ROOT / "build/perf" / ("compare-data-" + datetime.now().strftime("%Y%m%d-%H%M%S"))
    exp = Comparison(args.adb, args.serial, out)
    error, plan = None, None
    try:
        exp.command(["get-state"])
        inventory = exp.snapshot(); exp.save("inventory.json", inventory)
        if args.prepare_data:
            guard_thermal(inventory["thermal"]["parsed"])
            plan = exp.prepare()
    except (Exception, KeyboardInterrupt) as exc:
        error = f"{type(exc).__name__}: {exc}"
    finally:
        exp.save("commands.json", exp.commands)
        exp.save("summary.json", {"complete": error is None, "error": error,
                                 "prepared": bool(plan), "original_moved_or_erased": False})
    print(json.dumps({"artifacts": str(exp.out), "complete": error is None, "error": error}), flush=True)
    if error: raise SystemExit(error)


if __name__ == "__main__":
    main()
