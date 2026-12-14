#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline parser and native probe tests; no adb, firmware or device needed."""
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

import ikernel_phase3 as phase3


def sample(iteration=0, wall=100, cpu=30, backend="linux-native", case="native_futex_roundtrip"):
    return {"schema": phase3.SCHEMA, "kind": "sample", "backend": backend, "case": case,
            "iteration": iteration, "payload_bytes": 0, "wall_ns": wall, "caller_cpu_ns": cpu}


class ProbeParserTests(unittest.TestCase):
    def test_clock_statistics_and_residual_are_paired(self):
        rows = [sample(0, 100, 30), sample(1, 200, None), sample(2, 10, 20)]
        report = phase3.summarize_probe(phase3.parse_probe("\n".join(map(json.dumps, rows))))["rows"][0]
        self.assertEqual(report["wall"]["p50_ns"], 100)
        self.assertEqual(report["caller_cpu"]["count"], 2)
        self.assertEqual(report["off_cpu_estimate"]["p50_ns"], 70)
        self.assertEqual(report["cpu_unavailable_samples"], 1)
        self.assertEqual(report["cpu_exceeds_wall_samples"], 1)

    def test_guest_prefix_and_missing_cpu(self):
        text = "unrelated trap\n[123:4] stderr: IDROID_PHASE3 " + json.dumps(sample(cpu=None, backend="ikernel-guest", case="mach_msg_thread_roundtrip"))
        report = phase3.summarize([("guest.log", text)])
        self.assertTrue(report["mach_measured"])
        self.assertFalse(report["isolated_ikernel_cpu_measured"])
        self.assertFalse(report["android_runqueue_delay_measured"])
        row = report["probe_trials"][0]["rows"][0]
        self.assertEqual(row["off_cpu_estimate"]["count"], 0)
        self.assertIsNone(row["off_cpu_estimate"]["p50_ns"])

    def test_missing_cpu_is_unknown_not_zero(self):
        record = sample()
        del record["caller_cpu_ns"]
        row = phase3.summarize_probe(phase3.parse_probe(json.dumps(record)))["rows"][0]
        self.assertEqual(row["cpu_unavailable_samples"], 1)
        self.assertEqual(row["off_cpu_estimate"]["count"], 0)

    def test_native_never_reports_mach(self):
        report = phase3.summarize([("native", json.dumps(sample()))])
        self.assertFalse(report["mach_measured"])
        self.assertEqual(report["probe_trials"][0]["rows"][0]["attribution"], "host reference only")

    def test_duplicate_rejected_but_trials_remain_separate(self):
        text = json.dumps(sample())
        with self.assertRaisesRegex(ValueError, "duplicate sample"):
            phase3.parse_probe(text + "\n" + text)
        self.assertEqual(len(phase3.summarize([("a", text), ("b", text)])["probe_trials"]), 2)

    def test_invalid_sample_fields(self):
        for key, value in [("wall_ns", -1), ("wall_ns", 1.2), ("wall_ns", True),
                           ("caller_cpu_ns", "0"), ("iteration", None), ("backend", "mach-futex")]:
            with self.subTest(key=key, value=value):
                record = sample()
                record[key] = value
                with self.assertRaises(ValueError):
                    phase3.parse_probe(json.dumps(record))

    def test_malformed_json_has_source_and_line(self):
        with self.assertRaisesRegex(ValueError, "capture:2:"):
            phase3.parse_probe("other log\nIDROID_PHASE3 {bad", "capture")

    def test_truncated_trial_and_invalid_end(self):
        meta = {"schema": phase3.SCHEMA, "kind": "meta", "backend": "linux-native",
                "iterations": 2, "warmup": 0, "payload_bytes": 0}
        end = {"schema": phase3.SCHEMA, "kind": "end", "backend": "linux-native", "status": "complete"}
        text = "\n".join(map(json.dumps, [meta, sample(), end]))
        report = phase3.summarize_probe(phase3.parse_probe(text))
        self.assertFalse(report["trial_complete"])
        self.assertIn("expected 2 samples", report["warnings"][0])
        end["status"] = "failed"
        with self.assertRaisesRegex(ValueError, "status=complete"):
            phase3.parse_probe(json.dumps(end))

    def test_empty_and_nearest_rank(self):
        self.assertEqual(phase3.parse_probe("ordinary log only"), [])
        self.assertFalse(phase3.summarize_probe([])["trial_complete"])
        self.assertIsNone(phase3.percentile([], .95))
        self.assertEqual(phase3.percentile([1, 2, 3, 4], .5), 2)
        self.assertEqual(phase3.percentile([1, 2, 3, 4], .95), 4)


class GpuParserTests(unittest.TestCase):
    def test_completion_is_separate_with_intervening_clauses(self):
        text = "gpu-host: calls: backboardd: 12 in 1.01 s, 3.1 ms here; 4/0x105:10x2.1ms 4/0x106:2x1.0ms; submits by type 1:10; refusal cache hits 3; asleep for completions: 4/0x107:60x1005.1ms"
        report = phase3.parse_gpu_log(text)
        row = report["host_calls"][0]
        self.assertEqual(len(row["entries"]), 2)
        self.assertEqual(row["completion_wait"][0]["wall_ms_total"], 1005.1)
        self.assertEqual(row["wall_ms_here"], 3.1)
        self.assertTrue(row["selector_count_matches"])
        self.assertIsNone(row["caller_cpu_ms"])
        self.assertIsNone(row["off_cpu_ms"])
        self.assertFalse(report["clock_join_available"])

    def test_only_completion_window_not_stall(self):
        row = phase3.parse_gpu_log("calls: WebKit.GPU: 0 in 1.00 s, 0.0 ms here; asleep for completions: 4/0x107:1x1000.0ms")["host_calls"][0]
        self.assertEqual(row["entries"], [])
        self.assertTrue(row["selector_count_matches"])
        self.assertIsNone(row["wall_ms_per_call"])

    def test_completion_selector_classified_even_without_label(self):
        row = phase3.parse_gpu_log("calls: client: 1 in 1.00 s, 0.5 ms here; 4/0x105:1x0.5ms 4/0x107:1x999.0ms")["host_calls"][0]
        self.assertEqual(len(row["completion_wait"]), 1)
        self.assertEqual(len(row["entries"]), 1)

    def test_guest_window_kept_apart_and_no_cpu_invention(self):
        text = "[1:2] gpu calls: 123 in 1042 ms took 24.5 ms (longest 3.1); of them 6 creates and destroys, 2.0 ms\n" \
               "gpu-host: calls: backboardd: 20 in 1.01 s, 8.0 ms here; 4/0x105:20x8.0ms\n" \
               "gpu-host: the GPU: backboardd: 80 command buffers in 1.04 s, 400.0 ms of the GPU's time (longest 9.0); posted 80"
        report = phase3.parse_gpu_log(text)
        self.assertEqual(len(report["ikernel_calls"]), 1)
        self.assertEqual(len(report["host_calls"]), 1)
        self.assertEqual(len(report["gpu_windows"]), 1)
        self.assertEqual(report["ikernel_calls"][0]["wall_ms_total"], 24.5)
        self.assertIsNone(report["ikernel_calls"][0]["caller_cpu_ms"])
        self.assertFalse(report["cpu_attribution_available"])

    def test_counts_and_zero_windows(self):
        report = phase3.parse_gpu_log("calls: a: 2 in 0.00 s, 1.0 ms here; 4/0x105:1x1.0ms")
        self.assertIsNone(report["host_calls"][0]["calls_per_s"])
        self.assertEqual(len(report["warnings"]), 1)

    def test_slow_call_is_wall(self):
        row = phase3.parse_gpu_log("gpu-host: slow call: WebKit.GPU 4/0x105 took 7.5 ms")["slow_calls"][0]
        self.assertEqual(row["wall_ms"], 7.5)
        self.assertFalse(row["completion_wait"])


@unittest.skipUnless(shutil.which("cc"), "native C compiler unavailable")
class NativeProbeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix="idroid-phase3-test-")
        cls.binary = Path(cls.temp.name) / "probe"
        source = Path(__file__).with_name("ikernel_phase3_probe.c")
        subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread", str(source), "-o", str(cls.binary)],
                       check=True, capture_output=True, text=True, timeout=30)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def test_all_native_modes_output_checked_records(self):
        result = subprocess.run([str(self.binary), "--mode", "all", "--iterations", "8", "--warmup", "2", "--payload", "64"],
                                check=True, capture_output=True, text=True, timeout=15)
        records = phase3.parse_probe(result.stdout)
        report = phase3.summarize_probe(records)
        self.assertEqual(len(report["rows"]), 6)
        self.assertTrue(all(row["wall"]["count"] == 8 for row in report["rows"]))
        self.assertTrue(all(row["cpu_unavailable_samples"] == 0 for row in report["rows"]))
        self.assertEqual(len(report["skips"]), 2)
        self.assertTrue(report["trial_complete"])
        self.assertIn("requires Apple guest SDK", report["skips"][0]["reason"])

    def test_payload_boundaries(self):
        for payload in (0, 4096):
            with self.subTest(payload=payload):
                result = subprocess.run([str(self.binary), "--mode", "socket", "--iterations", "3", "--warmup", "0", "--payload", str(payload)],
                                        check=True, capture_output=True, text=True, timeout=10)
                row = phase3.summarize_probe(phase3.parse_probe(result.stdout))["rows"][0]
                self.assertEqual(row["payload_bytes"], payload)
                self.assertEqual(row["wall"]["count"], 3)

    def test_invalid_arguments_fail_before_probe(self):
        for args in (["--iterations", "0"], ["--warmup", "-1"], ["--payload", "4097"], ["--mode", "bogus"], ["--payload"]):
            with self.subTest(args=args):
                result = subprocess.run([str(self.binary), *args], capture_output=True, text=True, timeout=5)
                self.assertEqual(result.returncode, 2)
                self.assertEqual(result.stdout, "")


if __name__ == "__main__":
    unittest.main()
