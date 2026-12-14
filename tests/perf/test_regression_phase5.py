# SPDX-License-Identifier: GPL-3.0-or-later
"""Fail-closed offline regression tests, no device/subprocess access."""
import copy
import json
from pathlib import Path
import tempfile
import unittest
from unittest import mock

import regression_phase5 as phase5
from system_phase4 import abba_series, guard_processes


def run_fixture(sha="a" * 64):
    return {"identity": {"serial": "offline", "model": {"returncode": 0, "stdout": "phone\n"},
                         "android": {"returncode": 0, "stdout": "17\n"}},
            "apk_hashes": [sha], "protocol": {key: "matched" for key in phase5.PROTOCOL_KEYS},
            "trials": [str(i) for i in range(8)], "issues": [], "mode": "normal",
            "ipc_strata": {"mach_msg_thread_roundtrip/payload=64": 10.0},
            "metrics": {key: 10.0 for key in phase5.METRICS}}


class CompareTests(unittest.TestCase):
    def setUp(self):
        self.before = run_fixture()
        self.after = run_fixture("b" * 64)

    def test_full_matched_evidence_passes(self):
        self.assertEqual(phase5.compare(self.before, self.after)["status"], "PASS")

    def test_same_binary_is_not_an_optimization_pass(self):
        self.after["apk_hashes"] = self.before["apk_hashes"]
        result = phase5.compare(self.before, self.after)
        self.assertEqual(result["status"], "INCOMPLETE")
        self.assertTrue(any("same installed build" in s for s in result["issues"]))

    def test_missing_build_hash_is_not_a_pass(self):
        self.before["apk_hashes"] = None
        self.assertEqual(phase5.compare(self.before, self.after)["status"], "INCOMPLETE")

    def test_missing_metric_remains_null_not_zero(self):
        self.before["metrics"]["mach_wall_p95_ms"] = None
        result = phase5.compare(self.before, self.after)
        self.assertEqual(result["status"], "INCOMPLETE")
        self.assertIsNone(result["metrics"]["mach_wall_p95_ms"]["before"])

    def test_regression_over_budget_fails(self):
        self.after["metrics"]["slide_p95_ms"] = 10.51
        result = phase5.compare(self.before, self.after, .05)
        self.assertEqual(result["status"], "FAIL")
        self.assertEqual(result["regressions"], ["slide_p95_ms"])

    def test_exact_budget_is_not_regressed(self):
        self.after["metrics"]["slide_p95_ms"] = 10.5
        self.assertEqual(phase5.compare(self.before, self.after, .05)["status"], "PASS")

    def test_zero_baseline_does_not_divide_by_zero(self):
        self.before["metrics"]["slide_p95_ms"] = 0
        result = phase5.compare(self.before, self.after)
        self.assertIsNone(result["metrics"]["slide_p95_ms"]["fraction"])
        self.assertEqual(result["status"], "FAIL")

    def test_failed_telemetry_or_restoration_prevents_pass(self):
        self.after["issues"] = ["restore unverified"]
        self.assertEqual(phase5.compare(self.before, self.after)["status"], "INCOMPLETE")

    def test_mismatched_device_and_protocol_prevent_pass(self):
        self.after["identity"]["serial"] = "other"
        self.after["protocol"]["instrumentation"] = "different"
        result = phase5.compare(self.before, self.after)
        self.assertEqual(result["status"], "INCOMPLETE")
        self.assertTrue(any("serial" in s for s in result["issues"]))
        self.assertTrue(any("instrumentation" in s for s in result["issues"]))

    def test_invalid_numbers_fail_closed(self):
        for value in (float("nan"), float("inf"), -1, True, "10"):
            with self.subTest(value=value):
                self.after["metrics"]["slide_p95_ms"] = value
                self.assertEqual(phase5.compare(self.before, self.after)["status"], "INCOMPLETE")

    def test_invalid_budget_is_rejected(self):
        for value in (float("nan"), float("inf"), -1, 1.01, True):
            with self.subTest(value=value), self.assertRaises(ValueError):
                phase5.compare(self.before, self.after, value)


class ProbeEvidenceTests(unittest.TestCase):
    def report(self, backend="ikernel-guest", complete=True):
        return {"probe_trials": [{"trial_complete": complete, "rows": [
            {"backend": backend, "case": "mach_msg_roundtrip", "wall": {"p95_ns": 1000000}},
            {"backend": backend, "case": "mach_semaphore_roundtrip", "wall": {"p95_ns": 2000000}},
        ]}]}

    def test_native_sockets_cannot_satisfy_mach_gate(self):
        self.assertIsNone(phase5.ipc_probe_metrics(self.report("android-native"))["mach_wall_p95_ms"])

    def test_incomplete_probe_cannot_satisfy_mach_gate(self):
        self.assertIsNone(phase5.ipc_probe_metrics(self.report(complete=False))["mach_wall_p95_ms"])

    def test_actual_guest_mach_and_sync_metrics(self):
        result = phase5.ipc_probe_metrics(self.report())
        self.assertEqual(result, {"mach_wall_p95_ms": 1, "sync_wall_p95_ms": 2, "strata": {"mach_msg_roundtrip/payload=unknown": 1, "mach_semaphore_roundtrip/payload=unknown": 2}})

    def test_absent_probe_does_not_become_zero(self):
        self.assertEqual(phase5.ipc_probe_metrics(None), {"mach_wall_p95_ms": None, "sync_wall_p95_ms": None, "strata": {}})


class ProtocolTests(unittest.TestCase):
    def test_abba_blocks_are_complete_and_bounded(self):
        self.assertEqual(abba_series(2), ["normal", "powersave", "powersave", "normal"] * 2)
        for invalid in (0, 17, -1):
            with self.subTest(value=invalid), self.assertRaises(ValueError):
                abba_series(invalid)

    def test_empty_critical_processes_are_not_stability(self):
        with self.assertRaisesRegex(RuntimeError, "empty"):
            guard_processes({"critical_processes": {}})

    def test_missing_critical_process_role_is_rejected(self):
        with self.assertRaisesRegex(RuntimeError, "relay"):
            guard_processes({"critical_processes": {"1": {"returncode": 0}},
                             "app_processes": {"stdout": "1 0 dev.idroid.panel ta\n2 0 libgpuhost.so ta"}})

    def test_unreadable_process_state_is_rejected(self):
        with self.assertRaisesRegex(RuntimeError, "unavailable"):
            guard_processes({"critical_processes": {"1": {"returncode": 1}}})

    def test_starttime_survives_spaces_and_parentheses_in_comm(self):
        fields = ["S", *[str(i) for i in range(4, 23)]]
        record = {"critical_processes": {"123": {"stdout": "Name:\tapp\n123 (some (name) with spaces) " + " ".join(fields) + "\n"}}}
        self.assertEqual(phase5.starttimes(record), {"123": 22})

    def test_apk_hash_command_failure_is_unknown(self):
        self.assertIsNone(phase5.apk_hashes({"apk_sha256": {"returncode": 1, "stdout": "a" * 64 + "  base.apk"}}))

    def test_apk_hashes_retain_split_apks(self):
        self.assertEqual(phase5.apk_hashes({"apk_sha256": {"returncode": 0, "stdout": "b" * 64 + "  split.apk\n" + "a" * 64 + "  base.apk\n"}}), ["a" * 64, "b" * 64])

    def test_empty_directory_cannot_pass(self):
        with tempfile.TemporaryDirectory() as directory:
            result = phase5.load_run(directory)
        self.assertTrue(result["issues"])
        self.assertIsNone(result["metrics"]["slide_p95_ms"])
        self.assertEqual(result["trials"], [])


class EvidenceHardeningTests(unittest.TestCase):
    def test_stratum_regression_cannot_hide_behind_equal_aggregate(self):
        before, after = run_fixture(), run_fixture("b" * 64)
        before["ipc_strata"] = {"mach_msg_queued/payload=64": 1, "mach_msg_thread/payload=64": 9}
        after["ipc_strata"] = {"mach_msg_queued/payload=64": 2, "mach_msg_thread/payload=64": 8}
        result = phase5.compare(before, after)
        self.assertEqual(result["status"], "FAIL")
        self.assertIn("ipc/mach_msg_queued/payload=64", result["regressions"])

    def test_payload_coverage_mismatch_is_incomplete(self):
        before, after = run_fixture(), run_fixture("b" * 64)
        after["ipc_strata"] = {"mach_msg_thread_roundtrip/payload=256": 10}
        self.assertEqual(phase5.compare(before, after)["status"], "INCOMPLETE")

    def test_selected_trial_count_mismatch_is_incomplete(self):
        before, after = run_fixture(), run_fixture("b" * 64)
        after["trials"] = ["one"]
        self.assertEqual(phase5.compare(before, after)["status"], "INCOMPLETE")

    def test_corrupt_json_produces_structured_unverified_evidence(self):
        with tempfile.TemporaryDirectory() as directory:
            Path(directory, "identity.json").write_text("{bad", encoding="utf-8")
            run = phase5.load_run(directory)
        self.assertEqual(run["stability"], "unverified")
        self.assertTrue(any("invalid/incomplete artifact" in x for x in run["issues"]))


if __name__ == "__main__":
    unittest.main()
