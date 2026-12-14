#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline bounded trap parser and native mock-clock integration tests."""
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
import trap_phase3 as trap


def sample(sequence=1, wall=200, cpu=40, tid=7, trap_id=-31, limit=2):
    return {"schema": trap.SCHEMA, "kind": "sample", "scope": "mach_handler", "trap_id": trap_id,
            "tid": tid, "sequence": sequence, "record_limit": limit, "limit_scope": "host_thread_lifetime",
            "host_start_ns": 1000, "wall_ns": wall, "cpu_ns": cpu, "wall_valid": wall is not None,
            "cpu_valid": cpu is not None, "start_valid": True, "wall_clock": "CLOCK_MONOTONIC",
            "cpu_clock": "CLOCK_THREAD_CPUTIME_ID", "truncated": False}


def capture(*rows):
    return "\n".join(trap.MARKER + json.dumps(row) for row in rows)


class ParserTests(unittest.TestCase):
    def test_paired_residual_and_unknown_cpu(self):
        rows = trap.parse(capture(sample(), sample(2, 300, None)))
        report = trap.summarize(rows)
        row = report["rows"][0]
        self.assertEqual(row["current_thread_handler_cpu"]["count"], 1)
        self.assertEqual(row["cpu_unavailable_samples"], 1)
        self.assertEqual(row["wall_minus_thread_cpu_unattributed"]["total_ns"], 160)
        self.assertFalse(report["android_runqueue_delay_measured"])
        self.assertFalse(report["guest_total_cpu_measured"])
        self.assertIsNone(report["capture_complete"])
        self.assertIn("cap reached", report["warnings"][0])

    def test_cpu_greater_than_wall_and_genuine_zero(self):
        row = trap.summarize(trap.parse(capture(sample(cpu=300), sample(2, wall=0, cpu=0))))["rows"][0]
        self.assertEqual(row["cpu_exceeds_wall_samples"], 1)
        self.assertEqual(row["wall_minus_thread_cpu_unattributed"]["count"], 1)
        self.assertEqual(row["wall_minus_thread_cpu_unattributed"]["total_ns"], 0)

    def test_limit_and_shared_sequence_across_traps(self):
        notice = sample(3)
        notice.update(kind="limit", truncated=True, wall_ns=None, cpu_ns=None, host_start_ns=None,
                      wall_valid=False, cpu_valid=False, start_valid=False)
        report = trap.summarize(trap.parse(capture(sample(), sample(2, trap_id=-33), notice)))
        self.assertTrue(report["truncated"])
        self.assertEqual(len(report["rows"]), 2)
        self.assertEqual(report["warnings"], [])

    def test_log_prefix_and_capture_gap(self):
        text = "ordinary log\n[other] " + capture(sample(2, cpu=None))
        report = trap.summarize(trap.parse(text))
        self.assertIn("missing records", report["warnings"][0])
        self.assertIsNone(report["rows"][0]["current_thread_handler_cpu"]["total_ns"])
        self.assertIsNone(report["rows"][0]["wall_minus_thread_cpu_unattributed"]["total_ns"])
        self.assertEqual(trap.parse("ordinary log"), [])

    def test_reject_invalid_fields(self):
        for field, value in [("schema", "v0"), ("kind", "end"), ("scope", "guest_cpu"), ("trap_id", 31),
                             ("sequence", True), ("record_limit", 4097), ("cpu_valid", True),
                             ("wall_ns", -1), ("wall_clock", "guest_clock"), ("truncated", True),
                             ("tid", 0), ("cpu_ns", 1.2), ("limit_scope", "per_trap")]:
            with self.subTest(field=field):
                row = sample(cpu=None)
                row[field] = value
                with self.assertRaises(ValueError):
                    trap.parse(capture(row))
        row = sample()
        row["start_valid"] = False
        row["host_start_ns"] = None
        with self.assertRaisesRegex(ValueError, "without start"):
            trap.parse(capture(row))

    def test_duplicate_and_malformed_source(self):
        with self.assertRaisesRegex(ValueError, "duplicate"):
            trap.parse(capture(sample(), sample()))
        with self.assertRaisesRegex(ValueError, "input:2:"):
            trap.parse("other\n" + trap.MARKER + "{bad", "input")

    def test_stats_nearest_rank(self):
        self.assertEqual(trap.stats([4, 1, 3, 2])["p50_ns"], 2)
        self.assertEqual(trap.stats([4, 1, 3, 2])["p95_ns"], 4)
        self.assertIsNone(trap.stats([])["total_ns"])


@unittest.skipUnless(shutil.which("c++"), "native compiler unavailable")
class MockClockIntegration(unittest.TestCase):
    def test_helper_and_formatter(self):
        with tempfile.TemporaryDirectory(prefix="idroid-trap-clock-") as temp:
            binary = Path(temp) / "mock-clock"
            source = Path(__file__).with_name("test_perf_trap.cpp")
            subprocess.run(["c++", "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
                            str(source), "-o", str(binary)], check=True, capture_output=True, text=True, timeout=30)
            result = subprocess.run([str(binary)], check=True, capture_output=True, text=True, timeout=10)
            rows = trap.parse(result.stdout)
            self.assertEqual(len(rows), 1)
            self.assertEqual(rows[0]["cpu_ns"], 2**64-1)
            self.assertIn("mock-clock tests passed", result.stdout)


if __name__ == "__main__":
    unittest.main()
