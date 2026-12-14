# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline tests: python3 -B -m unittest discover -s tests/perf -p test_system_phase4.py.

All subprocess entry points are blocked unless a test supplies a mock. No adb,
Android device, output directory, or third-party Python package is needed.
"""
import importlib.util
from pathlib import Path
import subprocess
import sys
from types import SimpleNamespace
import unittest
from unittest import mock


_SPEC = importlib.util.spec_from_file_location(
    "system_phase4", Path(__file__).with_name("system_phase4.py"))
phase4 = importlib.util.module_from_spec(_SPEC)
sys.modules[_SPEC.name] = phase4
_SPEC.loader.exec_module(phase4)


def setUpModule():
    for name in ("run", "Popen"):
        patcher = mock.patch.object(
            phase4.subprocess, name,
            side_effect=AssertionError("Offline test attempted a real subprocess"))
        patcher.start()
        unittest.addModuleCleanup(patcher.stop)


class LatencyTests(unittest.TestCase):
    def test_empty_or_non_numeric_header(self):
        for text in ("", "SurfaceFlinger unavailable\n", "not-a-period\n1 200 3"):
            with self.subTest(text=text):
                period, stamps = phase4.parse_latency(text)
                self.assertIsNone(period)
                self.assertEqual(stamps, {200} if "1 200 3" in text else set())

    def test_pending_zero_and_duplicate_actual_present_timestamps(self):
        text = "\n".join([
            "16666666", "0 0 0", "1 1000000000 3", "9 1000000000 11",
            "1 1016666666 3", "1 9223372036854775807 3",
            f"1 {1 << 62} 3", f"1 {(1 << 62) - 1} 3",
        ])
        self.assertEqual(phase4.parse_latency(text), (
            16666666, {1000000000, 1016666666, (1 << 62) - 1}))

    def test_malformed_rows_are_ignored(self):
        text = "\n".join([
            "16666666", "1 2", "1 2 3 4", "x 2 3", "1 x 3", "1 2 x",
            "1 -2 3", "1 2.5 3", "", "  1\t42\t3  ",
        ])
        self.assertEqual(phase4.parse_latency(text), (16666666, {42}))

    def test_overlapping_ring_buffer_samples_deduplicate(self):
        stamps = set()
        for text in ("16666666\n1 1000000000 3\n1 1016000000 3",
                     "16666666\n1 1016000000 3\n1 1032000000 3"):
            _, current = phase4.parse_latency(text)
            stamps.update(current)
        summary = phase4.frame_summary(stamps)
        self.assertEqual(summary["frames"], 3)
        self.assertEqual(summary["intervals"], 2)
        self.assertEqual(summary["histogram_ms"], {16: 2})


class FrameSummaryTests(unittest.TestCase):
    def test_stalls_remain_in_percentiles_span_and_rate(self):
        summary = phase4.frame_summary([
            1366000000, 1000000000, 1116000000, 1016000000, 1116000000])
        self.assertEqual(summary["frames"], 4)
        self.assertEqual(summary["intervals"], 3)
        self.assertAlmostEqual(summary["span_s"], .366)
        self.assertAlmostEqual(summary["present_rate_over_span"], 3000 / 366)
        self.assertEqual(summary["p50_ms"], 100)
        self.assertEqual(summary["p95_ms"], 250)
        self.assertEqual(summary["max_ms"], 250)
        self.assertEqual(summary["over_25ms"], 2)
        self.assertEqual(summary["over_100ms"], 2)
        self.assertEqual(summary["histogram_ms"], {16: 1, 100: 1, 250: 1})

    def test_all_intervals_over_100ms_are_not_discarded(self):
        summary = phase4.frame_summary([0, 101000000, 251000000])
        self.assertEqual(summary["intervals"], 2)
        self.assertEqual(summary["p50_ms"], 101)
        self.assertEqual(summary["p95_ms"], 150)
        self.assertEqual(summary["over_100ms"], 2)
        self.assertAlmostEqual(summary["present_rate_over_span"], 2000 / 251)

    def test_stall_counter_boundaries(self):
        summary = phase4.frame_summary([0, 25000000, 50000001, 150000001])
        self.assertEqual(summary["over_25ms"], 2)  # Strictly greater than 25.
        self.assertEqual(summary["over_100ms"], 1)  # Includes exactly 100.

    def test_empty_single_and_duplicate_only_have_no_intervals(self):
        for stamps, frames in (([], 0), ([12], 1), ([12, 12], 1)):
            with self.subTest(stamps=stamps):
                summary = phase4.frame_summary(stamps)
                self.assertEqual(summary["frames"], frames)
                self.assertEqual(summary["intervals"], 0)
                self.assertEqual(summary["histogram_ms"], {})
                self.assertEqual(summary["over_25ms"], 0)
                self.assertEqual(summary["over_100ms"], 0)
                for key in ("span_s", "present_rate_over_span", "p50_ms", "p95_ms", "max_ms"):
                    self.assertIsNone(summary[key], key)

    def test_percentile_uses_nearest_rank_without_mutating_input(self):
        values = list(range(20, 0, -1))
        self.assertEqual(phase4.percentile(values, .5), 10)
        self.assertEqual(phase4.percentile(values, .95), 19)
        self.assertEqual(phase4.percentile(values, 1), 20)
        self.assertEqual(phase4.percentile(values, 0), 1)
        self.assertEqual(values, list(range(20, 0, -1)))
        self.assertEqual(phase4.percentile([9, 1, 7, 3], .5), 3)
        self.assertEqual(phase4.percentile([7], .95), 7)
        self.assertIsNone(phase4.percentile([], .95))


class ThermalTests(unittest.TestCase):
    def test_current_hal_overrides_stale_cached_temperatures(self):
        text = "\n".join([
            "Thermal Status: 1", "Cached temperatures:",
            "Temperature{mValue=99.0, mType=2, mName=battery, mStatus=6}",
            "Temperature{mValue=110.0, mType=0, mName=CPU0, mStatus=6}",
            "Current temperatures from HAL:",
            "Temperature{mValue=39.5, mType=2, mName=battery, mStatus=0}",
            "Temperature{mValue=70.0, mType=0, mName=CPU0, mStatus=1}",
            "Current cooling devices from HAL:",
            "Temperature{mValue=999.0, mType=3, mName=skin, mStatus=6}",
        ])
        parsed = phase4.parse_thermal(text)
        self.assertEqual(parsed, {"status": 1, "current": {
            "battery": {"celsius": 39.5, "status": 0},
            "CPU0": {"celsius": 70.0, "status": 1},
        }})
        phase4.guard_thermal(parsed)

    def test_cached_only_is_not_current_telemetry(self):
        parsed = phase4.parse_thermal("\n".join([
            "Thermal Status: 0", "Cached temperatures:",
            "Temperature{mValue=30.0, mType=2, mName=battery, mStatus=0}",
        ]))
        self.assertEqual(parsed, {"status": 0, "current": {}})
        with self.assertRaises(RuntimeError):
            phase4.guard_thermal(parsed)

    def test_missing_global_status_or_empty_output(self):
        self.assertEqual(phase4.parse_thermal(""), {"status": None, "current": {}})
        parsed = phase4.parse_thermal("\n".join([
            "Current temperatures from HAL:",
            "Temperature{mValue=30.0, mType=2, mName=battery, mStatus=0}",
        ]))
        self.assertIsNone(parsed["status"])
        self.assertEqual(parsed["current"]["battery"]["celsius"], 30)
        with self.assertRaises(RuntimeError):
            phase4.guard_thermal(parsed)

    def test_guard_rejects_missing_telemetry(self):
        for thermal in ({"status": None, "current": {}},
                        {"status": None, "current": {"battery": {"celsius": 30, "status": 0}}},
                        {"status": 0, "current": {}}, {"status": 0, "current": None}):
            with self.subTest(thermal=thermal), self.assertRaises(RuntimeError):
                phase4.guard_thermal(thermal)

    def test_guard_global_status_boundary(self):
        for status in (0, 1, 2, 3, 6):
            thermal = {"status": status, "current": {"battery": {"celsius": 30, "status": 0}}}
            with self.subTest(status=status):
                if status < 2:
                    phase4.guard_thermal(thermal)
                else:
                    with self.assertRaises(RuntimeError):
                        phase4.guard_thermal(thermal)

    def test_guard_sensor_status_boundary_even_for_unknown_sensor(self):
        for status in (0, 1, 2, 3, 6):
            thermal = {"status": 0, "current": {"vendor-sensor": {"celsius": 30, "status": status}}}
            with self.subTest(status=status):
                if status < 2:
                    phase4.guard_thermal(thermal)
                else:
                    with self.assertRaises(RuntimeError):
                        phase4.guard_thermal(thermal)

    def test_guard_temperature_threshold_is_inclusive(self):
        for name, limit in (("battery", 42), ("skin", 43), ("CPU", 80), ("CPU0", 80), ("GPU0", 80)):
            with self.subTest(sensor=name):
                safe = {"status": 1, "current": {name: {"celsius": limit - .001, "status": 1}}}
                phase4.guard_thermal(safe)
                for value in (limit, limit + .001):
                    thermal = {"status": 0, "current": {name: {"celsius": value, "status": 0}}}
                    with self.subTest(value=value), self.assertRaises(RuntimeError):
                        phase4.guard_thermal(thermal)

    def test_guard_rejects_non_finite_temperature(self):
        for value in (float("nan"), float("inf"), float("-inf")):
            thermal = {"status": 0, "current": {"battery": {"celsius": value, "status": 0}}}
            with self.subTest(value=value), self.assertRaises(RuntimeError):
                phase4.guard_thermal(thermal)


class GpuTests(unittest.TestCase):
    def test_display_gpu_and_call_log_formats(self):
        text = "\n".join([
            "[gpu-host] the display: 120 frames to the app in 2.0 s",
            "[gpu-host] the GPU: UIKit: scene: 30 command buffers in 2.0 s, 15.5 ms of the GPU's time (longest 3.25)",
            "[gpu-host] calls: UIKit: scene: 42 in 2.0 s, 6.5 ms here; 1/selector:2x1.0ms",
        ])
        parsed = phase4.parse_gpu(text)
        self.assertEqual(parsed["display_windows"], [{"frames": 120, "seconds": 2.0, "fps": 60.0}])
        self.assertEqual(parsed["gpu_windows"], [{
            "client": "UIKit: scene", "buffers": 30, "seconds": 2.0,
            "buffers_per_s": 15.0, "gpu_ms": 15.5, "longest_ms": 3.25,
        }])
        self.assertEqual(parsed["call_windows"], [{
            "client": "UIKit: scene", "count": 42, "seconds": 2.0, "host_ms": 6.5,
        }])

    def test_zero_second_rate_windows_do_not_divide_by_zero(self):
        parsed = phase4.parse_gpu("\n".join([
            "the display: 120 frames to the app in 0.0 s",
            "the GPU: client: 30 command buffers in 0 s, 1 ms of the GPU's time (longest 1)",
            "calls: client: 3 in 0.0 s, 2.0 ms here",
        ]))
        self.assertEqual(parsed["display_windows"], [])
        self.assertEqual(parsed["gpu_windows"], [])
        # Call windows contain no derived rate, so a raw zero duration is safe.
        self.assertEqual(parsed["call_windows"], [{
            "client": "client", "count": 3, "seconds": 0.0, "host_ms": 2.0,
        }])

    def test_empty_unrelated_and_incomplete_logs_have_no_windows(self):
        for text in ("", "unrelated diagnostics", "the display: x frames to the app in 2 s",
                     "the GPU: client: 3 command buffers in 2 s", "calls: client: 3 in 2 s"):
            with self.subTest(text=text):
                parsed = phase4.parse_gpu(text)
                for key in ("display_windows", "gpu_windows", "call_windows"):
                    self.assertEqual(parsed[key], [], key)

    def test_preserves_separate_windows_and_zero_counts(self):
        parsed = phase4.parse_gpu("\n".join([
            "the display: 0 frames to the app in 2 s",
            "the display: 60 frames to the app in 1 s",
            "the GPU: idle: 0 command buffers in 2 s, 0 ms of the GPU's time (longest 0)",
            "the GPU: active: 10 command buffers in 1 s, 5 ms of the GPU's time (longest 1)",
        ]))
        self.assertEqual([item["fps"] for item in parsed["display_windows"]], [0, 60])
        self.assertEqual([item["buffers_per_s"] for item in parsed["gpu_windows"]], [0, 10])
        self.assertEqual([item["client"] for item in parsed["gpu_windows"]], ["idle", "active"])


def fake_experiment():
    # Bypass __init__: tests never mkdir or configure an actual adb executable.
    exp = phase4.Experiment.__new__(phase4.Experiment)
    exp.adb = ["never-execute-adb", "-s", "offline-test"]
    exp.out = Path("not-created")
    exp.commands = []
    exp.save = mock.Mock()
    return exp


class CommandTests(unittest.TestCase):
    def setUp(self):
        self.exp = fake_experiment()

    def test_command_success_records_and_decodes_output(self):
        result = SimpleNamespace(returncode=0, stdout=b"ok\xff", stderr=b"warning")
        with mock.patch.object(phase4.subprocess, "run", return_value=result) as run:
            record = self.exp.command(["get-state"])
        run.assert_called_once_with(self.exp.adb + ["get-state"], capture_output=True, timeout=20)
        self.assertEqual(record["stdout"], "ok\ufffd")
        self.assertEqual(record["stderr"], "warning")
        self.assertEqual(record["returncode"], 0)
        self.assertGreaterEqual(record["elapsed_s"], 0)
        self.assertEqual(self.exp.commands, [record])

    def test_required_command_failure_is_saved_before_raise(self):
        result = SimpleNamespace(returncode=1, stdout=b"partial", stderr=b"denied")
        with mock.patch.object(phase4.subprocess, "run", return_value=result):
            with self.assertRaisesRegex(RuntimeError, "denied"):
                self.exp.command(["shell", "command"])
        self.assertEqual(self.exp.commands[0]["returncode"], 1)
        self.exp.save.assert_called_once_with("commands.json", self.exp.commands)

    def test_optional_command_failure_returns_record(self):
        result = SimpleNamespace(returncode=1, stdout=b"", stderr=b"unsupported")
        with mock.patch.object(phase4.subprocess, "run", return_value=result):
            record = self.exp.command(["shell", "command"], required=False)
        self.assertEqual(record["returncode"], 1)
        self.assertEqual(self.exp.commands, [record])
        self.exp.save.assert_not_called()

    def test_timeout_keeps_partial_output_and_fails_required_command(self):
        error = subprocess.TimeoutExpired("mock adb", 20, output=b"partial")
        with mock.patch.object(phase4.subprocess, "run", side_effect=error):
            with self.assertRaisesRegex(RuntimeError, "timeout"):
                self.exp.command(["get-state"])
        self.assertIsNone(self.exp.commands[0]["returncode"])
        self.assertEqual(self.exp.commands[0]["stdout"], "partial")
        self.assertEqual(self.exp.commands[0]["stderr"], "timeout")
        self.exp.save.assert_called_once_with("commands.json", self.exp.commands)

    def test_launch_error_is_recorded_and_saved_before_raise(self):
        with mock.patch.object(phase4.subprocess, "run", side_effect=OSError("adb executable missing")):
            with self.assertRaisesRegex(RuntimeError, "adb executable missing"):
                self.exp.command(["get-state"])
        record = self.exp.commands[0]
        self.assertIsNone(record["returncode"])
        self.assertEqual(record["stdout"], "")
        self.assertIn("adb executable missing", record["stderr"])
        self.exp.save.assert_called_once_with("commands.json", self.exp.commands)

    def test_optional_launch_error_returns_record(self):
        with mock.patch.object(phase4.subprocess, "run", side_effect=OSError("permission denied")):
            record = self.exp.command(["get-state"], required=False)
        self.assertIsNone(record["returncode"])
        self.assertIn("permission denied", record["stderr"])
        self.assertEqual(self.exp.commands, [record])
        self.exp.save.assert_not_called()

    def test_set_mode_sends_and_verifies_expected_state(self):
        for mode, value in (("normal", "0"), ("powersave", "1")):
            with self.subTest(mode=mode):
                self.exp.shell = mock.Mock(side_effect=[{}, {"stdout": value + "\n"}])
                self.exp.set_mode(mode)
                self.assertEqual(self.exp.shell.call_args_list, [
                    mock.call("cmd power set-mode " + value),
                    mock.call("settings get global low_power"),
                ])

    def test_set_mode_rejects_mismatch_or_missing_observed_value(self):
        for value in ("0", "", "null"):
            with self.subTest(observed=value):
                self.exp.shell = mock.Mock(side_effect=[{}, {"stdout": value}])
                with self.assertRaises(RuntimeError):
                    self.exp.set_mode("powersave")

    def test_set_mode_command_failure_is_not_silently_accepted(self):
        self.exp.shell = mock.Mock(side_effect=RuntimeError("set-mode denied"))
        with self.assertRaisesRegex(RuntimeError, "set-mode denied"):
            self.exp.set_mode("powersave")
        self.exp.shell.assert_called_once_with("cmd power set-mode 1")


class MainRestoreTests(unittest.TestCase):
    def setUp(self):
        self.exp = mock.create_autospec(phase4.Experiment, instance=True)
        self.exp.out = Path("not-created")
        self.exp.commands = []
        self.exp.shell.return_value = {"stdout": "0\n"}
        self.exp.snapshot.return_value = {}
        self.exp.trial.return_value = {"name": "01-powersave-home", "frames": {}}
        self.argv = ["system_phase4.py", "--serial", "offline-test", "--adb", "never-execute-adb",
                     "--out", "not-created", "--scene", "home", "--series", "powersave", "--cooldown", "0"]
        for patcher in (mock.patch.object(phase4, "Experiment", return_value=self.exp),
                        mock.patch.object(phase4.time, "sleep"), mock.patch("builtins.print")):
            patcher.start()
            self.addCleanup(patcher.stop)

    def run_main(self, active=True):
        argv = self.argv + (["--run"] if active else [])
        with mock.patch.object(phase4.sys, "argv", argv):
            phase4.main()

    def saved(self, name):
        return [call.args[1] for call in self.exp.save.call_args_list if call.args[0] == name]

    def test_read_only_inventory_does_not_change_or_restore_mode(self):
        self.run_main(active=False)
        self.exp.set_mode.assert_not_called()
        self.exp.trial.assert_not_called()
        self.exp.panel.assert_not_called()
        self.assertEqual(self.saved("restored.json"), [])
        self.assertTrue(self.saved("summary.json")[-1]["complete"])

    def test_trial_failure_restores_both_possible_original_modes(self):
        for original, mode in (("0", "normal"), ("1", "powersave")):
            with self.subTest(original=original):
                self.exp.reset_mock()
                self.exp.shell.return_value = {"stdout": original + "\n"}
                self.exp.trial.side_effect = RuntimeError("trial failed")
                with self.assertRaisesRegex(SystemExit, "trial failed"):
                    self.run_main()
                self.exp.set_mode.assert_called_once_with(mode)
                self.assertEqual(self.saved("restored.json"), [{"low_power": original, "verified": True}])
                summary = self.saved("summary.json")[-1]
                self.assertFalse(summary["complete"])
                self.assertIn("trial failed", summary["error"])
                self.assertIsNone(summary["restore_error"])

    def test_forward_command_failure_still_restores_original_mode(self):
        def command(args, **kwargs):
            if args[0] == "forward":
                raise RuntimeError("forward command failed")
            return {"stdout": "device\n", "returncode": 0}
        self.exp.command.side_effect = command
        with self.assertRaisesRegex(SystemExit, "forward command failed"):
            self.run_main()
        self.exp.set_mode.assert_called_once_with("normal")
        self.exp.trial.assert_not_called()
        self.assertTrue(self.saved("restored.json")[-1]["verified"])
        self.assertFalse(self.saved("summary.json")[-1]["complete"])

    def test_failure_before_original_is_known_never_changes_mode(self):
        self.exp.command.side_effect = RuntimeError("get-state failed")
        with self.assertRaisesRegex(SystemExit, "get-state failed"):
            self.run_main()
        self.exp.set_mode.assert_not_called()
        self.exp.trial.assert_not_called()
        self.assertEqual(self.saved("restored.json"), [])

    def test_unknown_original_state_never_restores_to_guessed_normal(self):
        self.exp.shell.return_value = {"stdout": "null\n"}
        with self.assertRaises(SystemExit):
            self.run_main()
        self.exp.set_mode.assert_not_called()
        self.exp.trial.assert_not_called()
        self.assertEqual(self.saved("restored.json"), [])
        self.assertFalse(self.saved("summary.json")[-1]["complete"])

    def test_keyboard_interrupt_still_restores_mode(self):
        self.exp.trial.side_effect = KeyboardInterrupt()
        with self.assertRaisesRegex(SystemExit, "KeyboardInterrupt"):
            self.run_main()
        self.exp.set_mode.assert_called_once_with("normal")
        self.assertTrue(self.saved("restored.json")[-1]["verified"])
        self.assertFalse(self.saved("summary.json")[-1]["complete"])

    def test_restore_failure_is_unverified_and_exit_is_failure(self):
        self.exp.set_mode.side_effect = RuntimeError("restore denied")
        with self.assertRaisesRegex(SystemExit, "restore denied"):
            self.run_main()
        restored = self.saved("restored.json")[-1]
        self.assertEqual(restored["low_power"], "0")
        self.assertFalse(restored["verified"])
        self.assertIn("restore denied", restored["error"])
        summary = self.saved("summary.json")[-1]
        self.assertFalse(summary["complete"])
        self.assertIsNone(summary["error"])
        self.assertIn("restore denied", summary["restore_error"])

    def test_clock_probe_failure_restores_known_mode_without_active_input(self):
        for original, mode in (("0", "normal"), ("1", "powersave")):
            for error in (RuntimeError("clock probe missing"),
                          RuntimeError("Invalid device monotonic clock"),
                          ValueError("clock probe is not numeric")):
                with self.subTest(original=original, error=error):
                    self.exp.reset_mock()
                    self.exp.shell.return_value = {"stdout": original + "\n"}
                    self.exp.device_clock.side_effect = error
                    with self.assertRaises(SystemExit):
                        self.run_main()
                    self.exp.device_clock.assert_called_once_with()
                    self.exp.panel.assert_not_called()
                    self.exp.trial.assert_not_called()
                    self.exp.command.assert_called_once_with(["get-state"])
                    self.exp.set_mode.assert_called_once_with(mode)
                    self.assertEqual(self.saved("restored.json"), [
                        {"low_power": original, "verified": True}])
                    summary = self.saved("summary.json")[-1]
                    self.assertFalse(summary["complete"])
                    self.assertIn(str(error), summary["error"])
                    self.assertIsNone(summary["restore_error"])
                    self.assertEqual(summary["results"], [])

    def test_clock_path_cli_override_and_probe_precede_forward_and_input(self):
        path = "/data/local/tmp/offline clock probe"
        self.argv.extend(["--clock-device-path", path])
        self.exp.device_clock.return_value = 9007199254740993
        self.run_main()
        self.assertEqual(self.exp.clock_path, path)
        self.exp.device_clock.assert_called_once_with()
        calls = self.exp.mock_calls
        probe = calls.index(mock.call.device_clock())
        forward = calls.index(mock.call.command(["forward", "tcp:27042", "tcp:27042"]))
        first_input = next(i for i, call in enumerate(calls) if call[0] == "panel")
        self.assertLess(probe, forward)
        self.assertLess(probe, first_input)
        self.assertTrue(self.saved("summary.json")[-1]["complete"])

    def test_read_only_inventory_does_not_require_clock_probe(self):
        self.exp.device_clock.side_effect = RuntimeError("probe absent in inventory mode")
        self.run_main(active=False)
        self.exp.device_clock.assert_not_called()
        self.exp.panel.assert_not_called()
        self.exp.trial.assert_not_called()
        self.exp.set_mode.assert_not_called()
        self.assertTrue(self.saved("summary.json")[-1]["complete"])

    def test_unknown_original_state_does_not_reach_clock_probe(self):
        self.exp.shell.return_value = {"stdout": "null\n"}
        with self.assertRaises(SystemExit):
            self.run_main()
        self.exp.device_clock.assert_not_called()
        self.exp.panel.assert_not_called()
        self.exp.set_mode.assert_not_called()


class DeviceClockTests(unittest.TestCase):
    def setUp(self):
        self.exp = fake_experiment()
        self.exp.clock_path = "/data/local/tmp/offline-clock"
        self.exp.shell = mock.Mock()

    def test_positive_integer_output_preserves_nanosecond_precision(self):
        for value in (1, 123456789012345, 9007199254740993):
            with self.subTest(value=value):
                self.exp.shell.reset_mock()
                self.exp.shell.return_value = {"stdout": "  " + str(value) + "\n"}
                observed = self.exp.device_clock()
                self.assertEqual(observed, value)
                self.assertIsInstance(observed, int)
                self.exp.shell.assert_called_once_with(self.exp.clock_path)

    def test_custom_clock_path_is_shell_quoted(self):
        self.exp.clock_path = "/data/local/tmp/clock with 'quotes';echo ignored"
        self.exp.shell.return_value = {"stdout": "123\n"}
        self.assertEqual(self.exp.device_clock(), 123)
        self.exp.shell.assert_called_once_with(phase4.shlex.quote(self.exp.clock_path))

    def test_non_positive_output_is_rejected(self):
        for text in ("0", "0\n", "-1", "-123456789012345"):
            with self.subTest(text=text):
                self.exp.shell.return_value = {"stdout": text}
                with self.assertRaisesRegex(RuntimeError, "monotonic clock"):
                    self.exp.device_clock()

    def test_non_integer_or_missing_output_is_rejected(self):
        for text in ("", " \n", "not-a-clock", "12.5", "nan", "inf", "1\n2"):
            with self.subTest(text=text):
                self.exp.shell.return_value = {"stdout": text}
                with self.assertRaises((ValueError, RuntimeError)):
                    self.exp.device_clock()

    def test_failed_probe_command_propagates_without_parsing(self):
        self.exp.shell.side_effect = RuntimeError("clock probe executable missing")
        with self.assertRaisesRegex(RuntimeError, "clock probe executable missing"):
            self.exp.device_clock()
        self.exp.shell.assert_called_once_with(self.exp.clock_path)

    def test_failed_command_cannot_turn_numeric_stdout_into_a_clock(self):
        exp = fake_experiment()
        exp.clock_path = "/data/local/tmp/offline-clock"
        result = SimpleNamespace(returncode=127, stdout=b"123\n", stderr=b"probe failed")
        with mock.patch.object(phase4.subprocess, "run", return_value=result) as run:
            with self.assertRaisesRegex(RuntimeError, "probe failed"):
                exp.device_clock()
        run.assert_called_once_with(exp.adb + ["shell", exp.clock_path],
                                    capture_output=True, timeout=20)
        self.assertEqual(exp.commands[0]["returncode"], 127)
        exp.save.assert_called_once_with("commands.json", exp.commands)


class TrialClockWindowTests(unittest.TestCase):
    @staticmethod
    def latency_text(stamps):
        return "\n".join(["16666666", *(
            f"{stamp - 1} {stamp} {stamp + 1}" for stamp in stamps)])

    def run_trial(self, pre_stamps, sample_stamps, final_stamps, start, end):
        exp = fake_experiment()
        thermal = {"status": 0, "current": {"battery": {"celsius": 30, "status": 0}}}
        exp.thermal = mock.Mock(return_value={"parsed": thermal})
        exp.snapshot = mock.Mock(return_value={
            "thermal": {"parsed": thermal}, "critical_processes": {"123": {}}})
        exp.set_mode = mock.Mock()
        exp.panel = mock.Mock()
        exp.layer = mock.Mock(return_value="iDroid panel#42")
        exp.log_size = mock.Mock(side_effect=[10, 20])
        exp.log_segment = mock.Mock(return_value="")
        windows = iter([pre_stamps, *sample_stamps, final_stamps])

        def shell(script, **kwargs):
            if "--latency " in script:
                return {"stdout": self.latency_text(next(windows)), "returncode": 0}
            self.assertIn("--latency-clear ", script)
            return {"stdout": "", "returncode": 0}

        exp.shell = mock.Mock(side_effect=shell)
        clock_values = iter([start, end])
        events = []

        def clock():
            value = next(clock_values)
            events.append(("clock", value))
            return value

        exp.device_clock = mock.Mock(side_effect=clock)
        proc = mock.Mock()
        proc.poll.side_effect = [None] * len(sample_stamps) + [0, 0]
        proc.returncode = 0

        def popen(*args, **kwargs):
            events.append(("injector", None))
            return proc

        # Keep device and host clocks deliberately far apart; no host or BOOTTIME
        # value may define the SurfaceFlinger actual-present timestamp window.
        with (
            mock.patch.object(phase4.time, "sleep"),
            mock.patch.object(phase4.time, "monotonic", return_value=0),
            mock.patch.object(phase4.subprocess, "Popen", side_effect=popen) as injector,
            mock.patch.object(phase4.Path, "open", mock.mock_open()),
            mock.patch.object(phase4.Path, "write_text") as write_text,
            mock.patch("builtins.print"),
        ):
            result = exp.trial(1, "normal", "home", 1)
        exp.device_clock.assert_has_calls([mock.call(), mock.call()])
        self.assertEqual(exp.device_clock.call_count, 2)
        self.assertEqual(events, [("clock", start), ("injector", None), ("clock", end)])
        injector.assert_called_once()
        proc.kill.assert_not_called()
        proc.wait.assert_called_once_with(timeout=5)
        write_text.assert_called_once()
        self.assertEqual(result["device_motion_start_ns"], start)
        self.assertEqual(result["device_motion_end_ns"], end)
        self.assertEqual(result["pre_motion_watermark_ns"], max(pre_stamps, default=0))
        return result

    def test_empty_pre_motion_cache_cannot_resurrect_old_frames(self):
        start, end = 1000000000000, 1000200000000
        expected = [start + i * 10000000 for i in range(21)]
        result = self.run_trial(
            [],
            [[start - 1, *expected[:11], end + 1],
             [start - 50000000, *expected[5:16], end]],
            [start - 1, *expected[16:], end + 100000000],
            start, end)
        self.assertEqual(result["pre_motion_watermark_ns"], 0)
        self.assertEqual(result["present_timestamps_ns"], expected)
        self.assertEqual(result["frames"]["frames"], 21)
        self.assertEqual(result["frames"]["intervals"], 20)
        self.assertAlmostEqual(result["frames"]["span_s"], .2)
        self.assertEqual(len(result["latency_samples"]), 3)

    def test_cached_watermark_is_diagnostic_not_the_motion_time_boundary(self):
        start, end = 2000000000000, 2000200000000
        expected = [start + i * 1000000 for i in range(1, 21)] + [end]
        result = self.run_trial(
            [start - 50000000],
            [[start - 10000000, *expected[:10], end + 1]],
            [start - 1, *expected[10:], end + 1],
            start, end)
        # A timestamp newer than the cached watermark but older than actual
        # motion is still stale. The final post-motion query is bounded too.
        self.assertEqual(result["present_timestamps_ns"], expected)
        self.assertEqual(result["frames"]["frames"], 21)
        self.assertEqual(result["frames"]["intervals"], 20)

if __name__ == "__main__":
    unittest.main()
