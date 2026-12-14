# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline Java logger test: no Android device or Android SDK required."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

JAVAC = os.environ.get("JAVAC_BIN") or shutil.which("javac")
JAVA = os.environ.get("JAVA_BIN") or shutil.which("java")

@unittest.skipUnless(JAVAC and JAVA, "JDK unavailable; run this test on a JDK host")
class InputTraceTest(unittest.TestCase):
    def test_disabled_enabled_and_marker_removal(self):
        root = Path(__file__).resolve().parents[2]
        with tempfile.TemporaryDirectory(prefix="idroid-input-trace-") as tmp:
            out = Path(tmp)
            stub = out / "android/util/Log.java"
            stub.parent.mkdir(parents=True)
            stub.write_text("\n".join([
                "package android.util;",
                "public final class Log {",
                "  public static final java.util.List<String> events = new java.util.ArrayList<>();",
                "  public static int i(String tag, String message) { events.add(tag + \":\" + message); return 0; }",
                "}",
            ]), encoding="utf-8")
            source = out / "dev/idroid/panel/InputTrace.java"
            source.parent.mkdir(parents=True)
            shutil.copyfile(root / "app/src/dev/idroid/panel/InputTrace.java", source)
            harness = source.with_name("InputTraceCheck.java")
            harness.write_text("\n".join([
                "package dev.idroid.panel;",
                "import android.util.Log;",
                "public final class InputTraceCheck {",
                "  public static void main(String[] args) {",
                "    InputTrace.touch(1); InputTrace.focus(true); InputTrace.paused();",
                "    InputTrace.resumed(false); InputTrace.touch(2);",
                "    if (!Log.events.isEmpty()) throw new AssertionError(\"default must not log\");",
                "    InputTrace.resumed(true); InputTrace.touch(2); InputTrace.focus(false); InputTrace.paused();",
                "    if (Log.events.size() != 4) throw new AssertionError(Log.events);",
                "    if (!Log.events.get(1).equals(\"iDroidInput:touch DOWN 2p\")) throw new AssertionError(Log.events);",
                "    InputTrace.resumed(false); InputTrace.touch(3); InputTrace.focus(true); InputTrace.paused();",
                "    if (Log.events.size() != 4) throw new AssertionError(\"disabled marker must stop logging\");",
                "    System.out.println(\"InputTrace default-off/enable/disable checks passed\");",
                "  }",
                "}",
            ]), encoding="utf-8")
            subprocess.run([JAVAC, "--release", "8", "-encoding", "UTF-8", "-d", str(out),
                            str(stub), str(source), str(harness)], check=True, timeout=30)
            subprocess.run([JAVA, "-cp", str(out), "dev.idroid.panel.InputTraceCheck"],
                           check=True, timeout=15)

if __name__ == "__main__":
    unittest.main()
