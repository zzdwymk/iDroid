#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

import gpu_phase2 as gpu


def life(**changes):
    data = {"v": 1, "client": 3, "context": 1, "type": 536, "object": 11, "seq": 7,
            "route": "posted", "reply_type": 9, "status": 0, "host_ns": 1000000000,
            "wall_ns": 400000, "cpu_ns": 70000,
            "post_lock_wall_ns": 30000, "post_lock_cpu_ns": 5000,
            "ring_room_wall_ns": 50000, "ring_room_cpu_ns": 5000,
            "publish_wall_ns": 20000, "publish_cpu_ns": 10000,
            "reply_wait_wall_ns": 250000, "reply_wait_cpu_ns": 10000}
    data.update(changes)
    return "gpu-host: perf-life " + " ".join(f"{k}={v}" for k, v in data.items())


def cb(event, host, **changes):
    data = {"v": 1, "client": 3, "context": 1, "queue": 20, "seq": 7, "event": event, "host_ns": host}
    if event == "posted":
        data.update(census_wall_ns=10000, census_cpu_ns=8000, bytes=4096, passes=3, draws=9, computes=0, blits=0)
    else:
        data.update(gpu_start_ns=0, gpu_end_ns=0, status=-1)
    if event == "complete":
        data.update(gpu_start_ns=900000000, gpu_end_ns=912000000, status=0)
    data.update(changes)
    return "gpu-host: perf-cb " + " ".join(f"{k}={v}" for k, v in data.items())


class Phase2Tests(unittest.TestCase):
    def parse(self, lines):
        return gpu.parse_lines(lines, "run-a")

    def test_lifecycle_stage_sum_and_cpu_semantics(self):
        parsed = self.parse([life()])
        self.assertEqual(parsed["errors"], [])
        row = parsed["lifecycle"][0]
        self.assertEqual(row["other_wall_ns"], 50000)
        self.assertEqual(row["other_cpu_ns"], 40000)
        self.assertEqual(row["wall_minus_thread_cpu_ns"], 330000)
        summary, _ = gpu.summarize(parsed)
        self.assertEqual(summary["lifecycle"][0]["duration_ms"]["reply_wait_wall"]["mean"], .25)
        self.assertEqual(row["raw"], life())
        self.assertEqual(row["line"], 1)

    def test_cached_submit_has_no_post_stages(self):
        parsed = self.parse([life(route="size_cache", seq=0, reply_type=0, wall_ns=10000, cpu_ns=9000,
                                  **{f"{s}_{c}_ns": 0 for s in gpu.STAGES for c in ("wall", "cpu")})])
        row = parsed["lifecycle"][0]
        self.assertEqual(row["other_wall_ns"], 10000)
        self.assertEqual(row["route"], "size_cache")

    def test_unavailable_cpu_never_becomes_zero_measurement(self):
        parsed = self.parse([life(cpu_ns=-1, reply_wait_cpu_ns=-1)])
        row = parsed["lifecycle"][0]
        self.assertIsNone(row["other_cpu_ns"])
        self.assertIsNone(row["wall_minus_thread_cpu_ns"])
        summary, _ = gpu.summarize(parsed)
        self.assertEqual(summary["lifecycle"][0]["duration_ms"]["cpu"], {"count": 0})

    def test_transport_failure_keeps_reply_wait_and_total(self):
        parsed = self.parse([life(status=-536870165, reply_wait_wall_ns=250000)])
        self.assertEqual(parsed["errors"], [])
        self.assertEqual(parsed["lifecycle"][0]["reply_wait_wall_ns"], 250000)
        summary, _ = gpu.summarize(parsed)
        self.assertEqual(summary["lifecycle"][0]["failed"], 1)
        self.assertEqual(summary["lifecycle"][0]["duration_ms"]["wall"]["count"], 1)

    def test_sequential_clock_sampling_does_not_fabricate_zero_offcpu(self):
        parsed = self.parse([life(cpu_ns=400001)])
        self.assertIsNone(parsed["lifecycle"][0]["wall_minus_thread_cpu_ns"])
        self.assertTrue(parsed["lifecycle"][0]["clock_notes"])
        summary, _ = gpu.summarize(parsed)
        self.assertEqual(summary["lifecycle"][0]["clock_warnings"], 1)

    def test_no_reply_post_does_not_impute_reply_wait(self):
        parsed = self.parse([life(reply_type=0, reply_wait_wall_ns=0, reply_wait_cpu_ns=0)])
        self.assertEqual(parsed["lifecycle"][0]["reply_wait_wall_ns"], 0)
        self.assertEqual(parsed["lifecycle"][0]["other_wall_ns"], 300000)

    def test_malformed_version_missing_duplicate_and_negative_sum(self):
        for text in (life(v=2), life().replace("cpu_ns=70000 ", ""), life() + " v=1", life(wall_ns=1)):
            with self.subTest(text=text):
                parsed = self.parse([text])
                self.assertEqual(len(parsed["errors"]), 1)
                self.assertEqual(len(parsed["lifecycle"]), 0)

    def test_cb_join_is_per_source_client_context_queue_seq(self):
        lines = [cb("posted", 1000000000), cb("submitted", 1001000000), cb("scheduled", 1002000000), cb("complete", 1015000000)]
        rows = gpu.join_command_buffers(self.parse(lines)["cb_events"])
        self.assertEqual(len(rows), 1)
        row = rows[0]
        self.assertEqual(row["gpu_duration_ns"], 12000000)
        self.assertEqual(row["observed_posted_to_complete_ns"], 15000000)
        self.assertEqual(row["observed_submitted_to_scheduled_ns"], 1000000)
        self.assertNotIn("queue_latency_ns", row)
        self.assertNotIn("host_to_gpu_start_ns", row)
        self.assertEqual(row["issues"], [])
        other = gpu.parse_lines([cb("complete", 2000000000, queue=21)], "run-a")["cb_events"]
        other += gpu.parse_lines([cb("complete", 2000000000)], "run-b")["cb_events"]
        self.assertEqual(len(gpu.join_command_buffers(self.parse(lines)["cb_events"] + other)), 3)

    def test_cb_missing_submitted_is_not_imputed(self):
        row = gpu.join_command_buffers(self.parse([cb("complete", 2000)])["cb_events"])[0]
        self.assertIn("submitted", row["missing_events"])
        self.assertIsNone(row["observed_posted_to_complete_ns"])

    def test_duplicate_events_and_reversed_times_flagged(self):
        lines = [cb("posted", 1000), cb("submitted", 900), cb("complete", 5000), cb("complete", 5100)]
        row = gpu.join_command_buffers(self.parse(lines)["cb_events"])[0]
        self.assertIn("duplicate complete", row["issues"])
        self.assertTrue(any("observation order" in issue for issue in row["issues"]))
        self.assertIsNone(row["gpu_duration_ns"])
        self.assertIsNone(row["observed_posted_to_complete_ns"])

    def test_failed_zero_and_reversed_gpu_timers_are_unknown(self):
        for changes in ({"status": 3}, {"gpu_start_ns": 0}, {"gpu_end_ns": 5}):
            with self.subTest(changes=changes):
                row = gpu.join_command_buffers(self.parse([cb("complete", 9999, **changes)])["cb_events"])[0]
                self.assertIsNone(row["gpu_duration_ns"])
                self.assertTrue(row["issues"])

    def test_zero_gpu_duration_is_valid_if_start_known(self):
        row = gpu.join_command_buffers(self.parse([cb("complete", 9999, gpu_start_ns=100, gpu_end_ns=100)])["cb_events"])[0]
        self.assertEqual(row["gpu_duration_ns"], 0)

    def test_legacy_trace_is_gpu_duration_not_host_encode(self):
        text = "gpu-host: cb 2749 backboardd: seq 9 from 3.0 ms ran 19.1 ms: R1170x2532/LS:83d R832x384/CS:1d (4000 bytes)"
        parsed = self.parse([text])
        row = parsed["legacy_cb"][0]
        self.assertEqual(row["gpu_duration_ms"], 19.1)
        self.assertEqual(len(row["passes"]), 2)
        summary, joined = gpu.summarize(parsed)
        self.assertEqual(joined, [])
        self.assertEqual(summary["command_buffers"], [])
        self.assertEqual(summary["legacy_cb"][0]["gpu_duration_ms"]["max"], 19.1)
        self.assertNotIn("encode_ms", row)

    def test_legacy_pass_census_includes_no_store_and_resolve(self):
        text = "gpu-host: cb client: seq 9 from 1.0 ms ran 2.0 ms: R32x32/L-:2d R64x64/-r:1d R64x64/LS:3d"
        row = self.parse([text])["legacy_cb"][0]
        self.assertEqual([p["store"] for p in row["passes"]], ["-", "r", "S"])
        self.assertEqual(len(row["passes"]), 3)

    def test_legacy_calls_keep_completion_sleep_separate(self):
        text = "gpu-host: calls: 2749 backboardd: 271 in 1.00 s, 109.0 ms here; 4/0x105:271x109.0ms; submits by type 536:232; asleep for completions: 4/0x107:269x999.0ms"
        row = self.parse([text])["legacy_calls"][0]
        self.assertEqual(row["dispatch_wall_ms"], 109.0)
        self.assertEqual(row["selectors"][0]["selector"], 0x105)
        self.assertFalse(row["selectors"][0]["completion_sleep"])
        self.assertTrue(row["selectors"][1]["completion_sleep"])

    def test_legacy_gpu_summary_keeps_its_actual_window(self):
        text = "gpu-host: the GPU: 2749 backboardd: 21 command buffers in 8.86 s, 134.7 ms of the GPU's time (longest 10.0); posted 22 (489 KiB): 453 render passes, 1596 draws, 0 blit and 4 compute encoders, 16 dispatches"
        row = self.parse([text])["legacy_gpu"][0]
        self.assertEqual(row["gpu_window_s"], 8.86)
        self.assertEqual(row["buffers"], 21)
        self.assertNotIn("fps", row)

    def test_distribution_nearest_rank_and_empty(self):
        self.assertEqual(gpu.distribution([None, -1]), {"count": 0})
        self.assertEqual(gpu.distribution([1, 3])["p95"], 3)
        self.assertEqual(gpu.distribution([2])["median"], 2)

    def test_file_hash_raw_preservation_and_no_clobber(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "host.log"
            data = (life() + "\n").encode()
            path.write_bytes(data)
            report = gpu.analyze([path])
            self.assertEqual(report["sources"][0]["sha256"], hashlib.sha256(data).hexdigest())
            self.assertEqual(path.read_bytes(), data)
            script = Path(gpu.__file__)
            output = Path(directory) / "report.json"
            run = subprocess.run([sys.executable, str(script), str(path), "--output", str(output)], capture_output=True)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertEqual(json.loads(output.read_text())["schema_version"], 1)
            previous = output.read_bytes()
            run = subprocess.run([sys.executable, str(script), str(path), "--output", str(output)], capture_output=True)
            self.assertNotEqual(run.returncode, 0)
            self.assertEqual(previous, output.read_bytes())
            self.assertEqual(path.read_bytes(), data)


if __name__ == "__main__":
    unittest.main()
