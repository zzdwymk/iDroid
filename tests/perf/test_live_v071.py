# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline live-run policy and parser tests; no device calls."""
import unittest
from unittest import mock
import live_v071 as live


class LivePolicyTests(unittest.TestCase):
    def setUp(self):
        self.exp = object.__new__(live.Live)
        self.exp.shell = mock.Mock(return_value={"stdout": "0\n"})

    def test_normal_policy_is_observed_never_changed(self):
        self.exp.set_mode("normal")
        self.exp.shell.assert_called_once_with("settings get global low_power")

    def test_saver_policy_is_observed_never_changed(self):
        self.exp.shell.return_value = {"stdout": "1\n"}
        self.exp.set_mode("powersave")
        self.exp.shell.assert_called_once_with("settings get global low_power")

    def test_changed_or_unknown_policy_fails_closed(self):
        for mode, observed in (("normal", "1"), ("powersave", "0"), ("normal", "null")):
            self.exp.shell.return_value = {"stdout": observed}
            with self.subTest(mode=mode), self.assertRaises(RuntimeError): self.exp.set_mode(mode)

    def test_unknown_mode_does_not_issue_a_command(self):
        with self.assertRaises(RuntimeError): self.exp.set_mode("other")
        self.exp.shell.assert_not_called()


class ProcessTests(unittest.TestCase):
    def snapshot(self, rows):
        return {"app_processes": {"stdout": "PID PPID NAME PCY\n" + rows}}

    def test_only_main_kernel_child_is_selected(self):
        s = self.snapshot("12 1 dev.idroid.panel ta\n20 12 libgpuhost.so ta\n21 20 libidroidrelay.so ta\n22 12 libikernel.so ta\n23 22 libikernel.so ta\n")
        self.assertEqual(live.kernel_main(s), "22")

    def test_missing_or_multiple_main_kernel_is_rejected(self):
        for rows in ("12 1 dev.idroid.panel ta", "12 1 dev.idroid.panel ta\n22 12 libikernel.so ta\n23 12 libikernel.so ta"):
            with self.subTest(rows=rows), self.assertRaises(RuntimeError): live.kernel_main(self.snapshot(rows))

    def test_missing_or_multiple_app_is_rejected(self):
        for rows in ("", "12 1 dev.idroid.panel ta\n13 1 dev.idroid.panel ta"):
            with self.subTest(rows=rows), self.assertRaises(RuntimeError): live.kernel_main(self.snapshot(rows))

    def test_starttime_parsing_handles_parentheses_and_spaces(self):
        fields = ["S", *map(str, range(4, 23))]
        text = "22 (some (name) with spaces) " + " ".join(fields) + "\n"
        self.assertEqual(live.process_generation(text, "22"), ("22", 22))

    def test_missing_generation_is_not_zero(self):
        with self.assertRaises(RuntimeError): live.process_generation("22 (app) S 1 2", "22")


class CallParserTests(unittest.TestCase):
    def line(self, client="client", count=10, wall=2, seconds=1):
        return f"gpu-host: calls: {client}: {count} in {seconds} s, {wall} ms here; 4/0x105:{count}x{wall}ms; asleep for completions: 4/0x107:2x1990ms"

    def test_completion_sleep_not_cpu_and_boundaries_excluded(self):
        result = live.call_overview("\n".join([self.line(wall=100), self.line(wall=2), self.line(wall=100)]))
        row = result["clients"][0]
        self.assertEqual(row["interior_windows"], 1)
        self.assertEqual(row["calls"], 10)
        self.assertEqual(row["host_dispatch_wall_ms"], 2)
        self.assertEqual(row["wall_ms_per_call"], .2)
        self.assertIsNone(row["cpu_ms"])

    def test_each_client_has_its_own_boundary_windows(self):
        lines = [self.line("A"), self.line("B"), self.line("A"), self.line("B"), self.line("A"), self.line("B")]
        rows = live.call_overview("\n".join(lines))["clients"]
        self.assertEqual([r["interior_windows"] for r in rows], [1, 1])

    def test_empty_and_zero_call_windows_do_not_divide(self):
        self.assertEqual(live.call_overview("")["clients"], [])
        result = live.call_overview("\n".join([self.line(), self.line(count=0, wall=0), self.line()]))
        self.assertIsNone(result["clients"][0]["wall_ms_per_call"])


class AndroidInputTests(unittest.TestCase):
    def test_native_swipes_use_observed_dimensions_and_duration(self):
        s = live.android_actions(["swipe", ".8", ".5", ".2", ".5", ".4"], 1080, 2376)
        self.assertEqual(s, "input swipe 864 1188 216 1188 400")

    def test_many_swipes_are_one_bounded_adb_workload(self):
        s = live.android_actions(["swipe", ".5", ".82", ".5", ".28", ".4"] * 2, 1080, 2376)
        self.assertEqual(s.count("input swipe"), 2)
        self.assertIn("; ", s)

    def test_unknown_truncated_or_unsafe_actions_are_rejected(self):
        for actions in (["key", "home"], ["swipe", "0"], [], ["tap", "nan", ".5"],
                        ["tap", "1.1", ".5"], ["swipe", ".5", ".5", ".2", ".5", "0"],
                        ["tap", ".5;rm -rf files", ".5"]):
            with self.subTest(actions=actions), self.assertRaises(ValueError):
                live.android_actions(actions, 1080, 2376)

    def test_native_workload_does_not_open_extra_panel_connection(self):
        exp = object.__new__(live.Live)
        exp.injector = "android"; exp.adb = ["adb", "-P", "5038", "-s", "offline-test"]
        exp.screen_size = (1080, 2376)
        command = exp.motion_command(["tap", ".5", ".5"])
        self.assertEqual(command, ["adb", "-P", "5038", "-s", "offline-test", "shell", "input tap 540 1188"])
        self.assertNotIn("panel.py", " ".join(command))

    def test_android_bottom_edge_reset_is_explicitly_omitted(self):
        exp = object.__new__(live.Live); exp.injector = "android"; exp.commands = []
        exp.shell = mock.Mock(side_effect=AssertionError("Unexpected physical input"))
        exp.panel(["swipe", "0.5", "0.985", "0.5", "0.35", "0.35"])
        self.assertEqual(len(exp.commands), 1)
        self.assertIn("omitted", exp.commands[0])
        exp.shell.assert_not_called()

    def test_native_motion_has_bounded_process_start_overhead_budget(self):
        exp = object.__new__(live.Live); exp.injector = "android"
        self.assertGreater(exp.motion_budget(64), 64 * .8)
        self.assertLessEqual(exp.motion_budget(1000), 180)


class CoverageTests(unittest.TestCase):
    def trial(self, stamps, samples):
        return {"device_motion_start_ns": 100, "device_motion_end_ns": 1000,
                "present_timestamps_ns": stamps,
                "latency_samples": [{"raw": {"stdout": "8\n" + "\n".join(f"1 {t} 3" for t in sample)}} for sample in samples]}

    def test_overlapping_history_witnesses_merged_intervals(self):
        result = live.coverage(self.trial([200, 300, 400, 500], [[200, 300, 400], [300, 400, 500]]))
        self.assertEqual(result["disjoint_snapshot_pairs"], 0)
        self.assertFalse(result["overlap_risk_detected"])
        self.assertEqual(result["unwitnessed_merged_intervals"], [])

    def test_actual_small_ring_disjoint_history_is_flagged(self):
        result = live.coverage(self.trial([200, 300, 700, 800], [[200, 300], [700, 800]]))
        self.assertEqual(result["disjoint_snapshot_pairs"], 1)
        self.assertTrue(result["overlap_risk_detected"])
        self.assertEqual(result["unwitnessed_merged_intervals"][0]["start_ns"], 300)
        # No requirement that the ring has 127 unique entries.
        self.assertEqual(result["max_valid_unique_timestamps_per_snapshot"], 2)

    def test_same_snapshot_long_gap_remains_witnessed(self):
        result = live.coverage(self.trial([200, 800], [[200, 800]]))
        self.assertFalse(result["overlap_risk_detected"])
        self.assertEqual(result["max_same_snapshot_interval_ms"], .0006)

    def test_worker_returns_metadata_without_mutating_shared_commands(self):
        exp = object.__new__(live.Live); exp.adb = ["never-execute-adb"]; exp.commands = []
        fake = mock.Mock(returncode=0, stdout=b"Thermal Status: 0\nCurrent temperatures from HAL:\nTemperature{mValue=30.0, mType=2, mName=battery, mStatus=0}\n", stderr=b"")
        with mock.patch.object(live.subprocess, "run", return_value=fake):
            result = exp.read_thermal_async()
        self.assertEqual(result["parsed"]["status"], 0)
        self.assertEqual(exp.commands, [])

    def test_worker_failure_keeps_unknown_thermal_not_zero(self):
        exp = object.__new__(live.Live); exp.adb = ["never-execute-adb"]
        fake = mock.Mock(returncode=1, stdout=b"", stderr=b"denied")
        with mock.patch.object(live.subprocess, "run", return_value=fake):
            result = exp.read_thermal_async()
        self.assertIsNone(result["parsed"]["status"])
        self.assertEqual(result["raw"]["returncode"], 1)


class ForegroundSafetyTests(unittest.TestCase):
    def test_main_activity_is_required_not_any_package_window(self):
        exp = object.__new__(live.Live)
        exp.shell = mock.Mock(return_value={"stdout": "mCurrentFocus=Window{abc u0 dev.idroid.panel/dev.idroid.panel.SettingsActivity}\n"})
        with self.assertRaises(RuntimeError): exp.focus()

    def test_observed_main_activity_is_accepted(self):
        exp = object.__new__(live.Live)
        exp.shell = mock.Mock(return_value={"stdout": "mCurrentFocus=Window{abc u0 dev.idroid.panel/dev.idroid.panel.MainActivity}\n"})
        self.assertIn("MainActivity", exp.focus())


if __name__ == "__main__":
    unittest.main()
