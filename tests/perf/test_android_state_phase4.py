# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline only: python3 -B -m unittest discover -s tests/perf -p test_android_state_phase4.py."""
import importlib.util
from pathlib import Path
import subprocess
import sys
import unittest
from unittest import mock


_PERF = Path(__file__).resolve().parent
sys.path.insert(0, str(_PERF))
try:
    _SPEC = importlib.util.spec_from_file_location("android_state_phase4", _PERF / "android_state_phase4.py")
    state = importlib.util.module_from_spec(_SPEC)
    _SPEC.loader.exec_module(state)
finally:
    sys.path.remove(str(_PERF))


def setUpModule():
    for name in ("run", "Popen"):
        patcher = mock.patch.object(subprocess, name,
                                    side_effect=AssertionError("Offline test attempted a real subprocess"))
        patcher.start()
        unittest.addModuleCleanup(patcher.stop)


def record(text="", code=0):
    return {"stdout": text, "stderr": "", "returncode": code}


def activity(status="RESUMED", visible=True, mode="fullscreen", component=None):
    return "\n".join([
        "RootTask #2: type=standard mode=" + mode,
        "  * Task{abc #8 A=dev.idroid.panel U=0 visible=" + str(visible).lower() + "}",
        "    * Hist  #0: ActivityRecord{def u0 " + (component or state.COMPONENT) + " t8}",
        "      mState=" + status,
        "      mVisibleRequested=" + str(visible).lower() + " mVisible=" + str(visible).lower(),
    ])


def windows(package=state.PACKAGE):
    return "mCurrentFocus=Window{aaa u0 " + package + "/.MainActivity}"


def snapshot(pid="101", start=123, thermal_status=0):
    # /proc/stat fields 3..22, including comm containing ')' and whitespace.
    stat = pid + " (a tricky) name) S " + " ".join(["0"] * 18 + [str(start)])
    return {"thermal": {"parsed": {"status": thermal_status,
                                   "current": {"battery": {"celsius": 30, "status": 0}}}},
            "app_processes": record("101 1 dev.idroid.panel fg\n102 1 libgpuhost.so fg\n103 1 libidroidrelay.so fg"),
            "critical_processes": {pid: record("Name: app\n" + stat + "\ncmdline")}}


def fake_experiment():
    exp = state.StateExperiment.__new__(state.StateExperiment)
    exp.out = Path("not-created")
    exp.adb = ["never-execute-adb", "-s", "offline-test"]
    exp.commands = []
    exp.command_timeout = 8
    exp.deadline = None
    exp.clock_path = "/not-deployed-clock"
    exp.save = mock.Mock()
    exp.screenshot = mock.Mock()
    return exp


class LifecycleTests(unittest.TestCase):
    def parse(self, text, focus=None):
        return state.parse_lifecycle(text, windows() if focus is None else focus)

    def test_foreground_requires_resumed_visible_and_focus(self):
        self.assertEqual(self.parse(activity())["classification"], "foreground")
        for text, focus in ((activity("PAUSED"), windows()),
                            (activity(visible=False), windows()),
                            (activity(), windows("com.android.settings")),
                            (activity(), "mCurrentFocus=null")):
            with self.subTest(text=text, focus=focus):
                self.assertNotEqual(self.parse(text, focus)["classification"], "foreground")

    def test_stopped_invisible_with_other_focus_is_full_background(self):
        parsed = self.parse(activity("STOPPED", False), windows("com.android.settings"))
        self.assertEqual(parsed["classification"], "full-background")
        for status in ("PAUSED", "STOPPING", "RESUMED"):
            self.assertNotEqual(self.parse(activity(status, False), windows("launcher"))["classification"], "full-background")

    def test_pip_is_not_background_even_when_paused_and_unfocused(self):
        parsed = self.parse(activity("PAUSED", True, "pinned"), windows("launcher"))
        self.assertEqual(parsed["classification"], "pip")
        self.assertTrue(parsed["records"][0]["pinned"])

    def test_unrelated_pinned_task_does_not_classify_target_as_pip(self):
        unrelated = activity("PAUSED", True, "pinned", "other.app/.MainActivity")
        parsed = self.parse(unrelated + "\n" + activity("STOPPED", False), windows("launcher"))
        self.assertEqual(parsed["classification"], "full-background")

    def test_numeric_pinned_mode_and_full_component(self):
        text = activity("PAUSED", True, "2", state.PACKAGE + "/dev.idroid.panel.MainActivity")
        self.assertEqual(self.parse(text, windows("launcher"))["classification"], "pip")

    def test_missing_duplicate_and_summary_only_records_are_unknown(self):
        for text in ("", "mResumedActivity: ActivityRecord{abc u0 " + state.COMPONENT + " t8}",
                     activity() + "\n" + activity()):
            self.assertEqual(self.parse(text)["classification"], "unknown")

    def test_ambiguous_state_or_visibility_never_means_full_background(self):
        for text in (activity("STOPPED", False) + "\n      mState=PAUSED",
                     activity("STOPPED", False) + "\n      mVisible=true",
                     activity("STOPPED", False).replace("mVisibleRequested=false mVisible=false", "")):
            self.assertNotEqual(self.parse(text, windows("launcher"))["classification"], "full-background")

    def test_unknown_focus_does_not_prove_background(self):
        for focus in ("", "mCurrentFocus=null"):
            self.assertEqual(self.parse(activity("STOPPED", False), focus)["classification"], "unknown")


class RealLifecycleTests(unittest.TestCase):
    # Minimal verbatim lines from root's 2026-12-13 read-only preflight:
    # inventory-lifecycle.json + window-displays.txt, with only iDroid retained.
    DETAIL = "\n".join([
        "ACTIVITY MANAGER ACTIVITIES (dumpsys activity activities)",
        "Display #0 (activities from top to bottom):",
        "  * Task{95be80f #1299 type=standard A=10429:dev.idroid.panel U=0 visible=true visibleRequested=true mode=fullscreen translucent=false sz=1}",
        "    topResumedActivity=ActivityRecord{58591465 u0 dev.idroid.panel/.MainActivity t1299}",
        "    * Hist  #0: ActivityRecord{58591465 u0 dev.idroid.panel/.MainActivity t1299}",
        "      packageName=dev.idroid.panel processName=dev.idroid.panel",
        "      state=RESUMED finishing=false",
        "      mVisibleRequested=true mVisible=true mClientVisible=true reportedDrawn=true reportedVisible=true",
        "      mLastReportedPictureInPictureMode=false",
    ])
    SUMMARY = "\n".join([
        "  Task display areas in top down Z order:",
        "    TaskDisplayArea DefaultTaskDisplayArea",
        "      Application tokens in top down Z order:",
        "      * Task{95be80f #1299 type=standard A=10429:dev.idroid.panel U=0 visible=true visibleRequested=true mode=fullscreen translucent=false sz=1}",
        "        bounds=[0,0][1080,2376]",
        "        * ActivityRecord{58591465 u0 dev.idroid.panel/.MainActivity t1299}",
    ])
    WINDOWS = "\n".join([
        "WINDOW MANAGER WINDOWS (dumpsys window windows)",
        "  Window #8 Window{262e342 u0 dev.idroid.panel/dev.idroid.panel.MainActivity}:",
        "    mOwnerUid=10429 showForAllUsers=false package=dev.idroid.panel appop=NONE",
    ])
    DISPLAYS = "\n".join([
        "WINDOW MANAGER DISPLAY CONTENTS (dumpsys window displays)",
        "  Display: mDisplayId=0 (organized)",
        "  mCurrentFocus=Window{262e342 u0 dev.idroid.panel/dev.idroid.panel.MainActivity}",
        "    mFocusedWindow=Window{262e342 u0 dev.idroid.panel/dev.idroid.panel.MainActivity}",
    ])

    def parse(self, text=None, displays=None):
        return state.parse_lifecycle(self.DETAIL + "\n" + self.SUMMARY if text is None else text,
                                     self.WINDOWS, self.DISPLAYS if displays is None else displays)

    def test_actual_same_id_summary_and_display_focus_are_foreground(self):
        parsed = self.parse()
        self.assertEqual(parsed["classification"], "foreground")
        self.assertEqual(len(parsed["records"]), 1)
        detail = parsed["records"][0]
        self.assertEqual(detail["record_id"], "58591465")
        self.assertEqual(detail["state"], "RESUMED")
        self.assertTrue(detail["visible"])
        self.assertEqual(detail["occurrences"], 2)
        self.assertEqual(len(detail["summaries"]), 1)
        self.assertIsNone(detail["summaries"][0]["state"])
        self.assertEqual({item["source"] for item in parsed["focus_candidates"]}, {"displays"})

    def test_absent_display_focus_never_uses_window_inventory_as_focus(self):
        parsed = self.parse(displays="")
        self.assertIsNone(parsed["target_focus"])
        self.assertNotEqual(parsed["classification"], "foreground")
        self.assertEqual(len(parsed["records"]), 1)

    def test_summary_before_detail_still_uses_detailed_state(self):
        self.assertEqual(self.parse(self.SUMMARY + "\n" + self.DETAIL)["classification"], "foreground")

    def test_genuinely_different_summary_id_is_rejected(self):
        parsed = self.parse(self.DETAIL + "\n" + self.SUMMARY.replace("58591465", "58591466"))
        self.assertEqual(parsed["classification"], "unknown")
        self.assertEqual(len(parsed["records"]), 2)

    def test_genuinely_different_detailed_id_is_rejected(self):
        parsed = self.parse(self.DETAIL + "\n" + self.DETAIL.replace("58591465", "58591466"))
        self.assertEqual(parsed["classification"], "unknown")
        self.assertEqual(len(parsed["records"]), 2)

    def test_summary_only_cannot_prove_pip_even_with_visible_pinned_task(self):
        parsed = self.parse(self.SUMMARY.replace("mode=fullscreen", "mode=pinned"))
        self.assertEqual(parsed["classification"], "unknown")

    def test_explicit_focused_window_fallback_without_current_focus(self):
        displays = "\n".join(line for line in self.DISPLAYS.splitlines() if "mCurrentFocus" not in line)
        self.assertEqual(self.parse(displays=displays)["classification"], "foreground")

    def test_null_current_focus_cannot_fall_back_to_last_focused_window(self):
        displays = self.DISPLAYS.replace(
            "mCurrentFocus=Window{262e342 u0 dev.idroid.panel/dev.idroid.panel.MainActivity}", "mCurrentFocus=null")
        parsed = self.parse(displays=displays)
        self.assertIsNone(parsed["target_focus"])
        self.assertNotEqual(parsed["classification"], "foreground")

    def test_conflicting_explicit_focus_never_proves_foreground(self):
        displays = self.DISPLAYS + "\n  mCurrentFocus=Window{123 u0 com.android.settings/.Settings}"
        parsed = self.parse(displays=displays)
        self.assertIsNone(parsed["target_focus"])
        self.assertNotEqual(parsed["classification"], "foreground")

    def test_stopped_same_id_summary_with_settings_focus_is_background(self):
        text = (self.DETAIL + "\n" + self.SUMMARY).replace("state=RESUMED", "state=STOPPED")
        for key in ("visible", "visibleRequested", "mVisibleRequested", "mVisible", "mClientVisible"):
            text = text.replace(key + "=true", key + "=false")
        displays = self.DISPLAYS.replace("dev.idroid.panel/dev.idroid.panel.MainActivity", "com.android.settings/.Settings")
        self.assertEqual(self.parse(text, displays)["classification"], "full-background")

    def test_observe_preserves_all_three_raw_read_only_dumps(self):
        exp = fake_experiment()
        raw_activity, raw_windows, raw_displays = record(self.DETAIL + "\n" + self.SUMMARY), record(self.WINDOWS), record(self.DISPLAYS)
        exp.shell = mock.Mock(side_effect=[raw_activity, raw_windows, raw_displays])
        observation = exp.observe()
        self.assertIs(observation["activity"], raw_activity)
        self.assertIs(observation["windows"], raw_windows)
        self.assertIs(observation["displays"], raw_displays)
        self.assertEqual(observation["parsed"]["classification"], "foreground")
        self.assertEqual(exp.shell.call_args_list, [mock.call("dumpsys activity activities"),
                                                   mock.call("dumpsys window windows"),
                                                   mock.call("dumpsys window displays")])


class IdentityTests(unittest.TestCase):
    def test_starttime_with_whitespace_parentheses_in_comm(self):
        self.assertEqual(state.critical_identity(snapshot()), {"101": 123})

    def test_empty_failed_or_missing_stat_is_rejected(self):
        for value in ({"critical_processes": {}},
                      {"critical_processes": {"1": record("1 (x) S 1", 1)}},
                      {"critical_processes": {"1": record("Name: x")}}):
            with self.assertRaises(RuntimeError):
                state.critical_identity(value)

    def test_missing_required_process_is_rejected(self):
        value = snapshot()
        value["app_processes"] = record("101 1 dev.idroid.panel fg")
        with self.assertRaises(RuntimeError):
            state.critical_identity(value)


class BoundTests(unittest.TestCase):
    def test_command_reuses_parent_logging_and_minimum_deadline(self):
        exp = fake_experiment()
        exp.deadline = 12
        with mock.patch.object(state.time, "monotonic", return_value=10), mock.patch.object(
                state.Experiment, "command", return_value=record()) as parent:
            exp.command(["get-state"], timeout=9)
        parent.assert_called_once_with(["get-state"], required=True, timeout=2)

    def test_expired_budget_never_dispatches(self):
        exp = fake_experiment()
        exp.deadline = 5
        with mock.patch.object(state.time, "monotonic", return_value=6), mock.patch.object(state.Experiment, "command") as parent:
            with self.assertRaisesRegex(RuntimeError, "deadline"):
                exp.command(["get-state"])
        parent.assert_not_called()

    def test_cli_limits_and_nan_reject_before_experiment(self):
        for option, value in (("--repeats", "9"), ("--dwell", "nan"), ("--settle", "6"),
                              ("--verify-seconds", "21"), ("--group-timeout", "181"),
                              ("--restore-timeout", "61"), ("--command-timeout", "0")):
            with (self.subTest(option=option), mock.patch.object(state, "StateExperiment") as constructor,
                  mock.patch("sys.stderr")):
                with self.assertRaises(SystemExit):
                    state.main(["--serial", "offline", option, value])
                constructor.assert_not_called()

    def test_activity_error_in_success_stdout_is_failure(self):
        exp = fake_experiment()
        exp.shell = mock.Mock(return_value=record("Error: Activity not started"))
        with self.assertRaises(RuntimeError):
            exp.start_activity(state.RESUME_COMMAND)


class TrialTests(unittest.TestCase):
    def run_trial(self, transition="cover", away="full-background", failure=None, restored=True):
        exp = fake_experiment()
        exp.snapshot = mock.Mock(return_value=snapshot())
        exp.observe = mock.Mock(side_effect=[{"parsed": {"classification": "foreground"}},
                                            {"parsed": {"classification": away}},
                                            {"parsed": {"classification": away}}])
        exp.device_clock = mock.Mock(return_value=1000)
        exp.start_activity = mock.Mock(side_effect=failure, return_value=record())
        exp.shell = mock.Mock(side_effect=failure, return_value=record())
        exp.restore = mock.Mock(return_value={"verified": restored, **({} if restored else {"error": "restore failed"})})
        with mock.patch.object(state.time, "sleep"), mock.patch.object(state.time, "monotonic", side_effect=[0, 0, 2]):
            result = exp.trial(1, transition, {"101": 123}, 1, 0, 12, 120, 45)
        return exp, result

    def test_cover_success_restores_in_finally(self):
        exp, result = self.run_trial()
        exp.start_activity.assert_called_once_with(state.COVER_COMMAND)
        exp.restore.assert_called_once_with({"101": 123}, 12, 45, "01-cover-restored")
        self.assertTrue(result["complete"])
        exp.save.assert_any_call("01-cover.json", result)

    def test_home_pip_is_recorded_and_not_mislabeled_background(self):
        exp, result = self.run_trial("home", "pip")
        exp.shell.assert_called_once_with(state.HOME_COMMAND)
        self.assertEqual(result["observed_state"], "pip")
        self.assertTrue(result["complete"])

    def test_cover_pip_fails_but_restores(self):
        exp, result = self.run_trial(away="pip")
        self.assertFalse(result["complete"])
        self.assertIn("did not establish full background: pip", result["error"])
        exp.restore.assert_called_once()

    def test_dispatch_timeout_exception_and_interrupt_always_restore(self):
        for failure in (RuntimeError("dispatch uncertain"), subprocess.TimeoutExpired("fake", 1), KeyboardInterrupt()):
            with self.subTest(failure=failure):
                exp, result = self.run_trial(failure=failure)
                self.assertFalse(result["complete"])
                self.assertIn(type(failure).__name__, result["error"])
                exp.restore.assert_called_once()

    def test_restore_failure_is_separate_and_never_success(self):
        exp, result = self.run_trial(failure=RuntimeError("initial failure"), restored=False)
        self.assertIn("initial failure", result["error"])
        self.assertEqual(result["restore_error"], "restore failed")
        self.assertFalse(result["complete"])


class RestoreTests(unittest.TestCase):
    def setUp(self):
        self.exp = fake_experiment()
        self.exp.start_activity = mock.Mock(return_value=record())
        self.exp.observe = mock.Mock(return_value={"parsed": {"classification": "foreground"}})
        self.exp.snapshot = mock.Mock(return_value=snapshot())

    def run_restore(self, stamps, snapshot_value=None, clock_error=False):
        if snapshot_value is not None:
            self.exp.snapshot.return_value = snapshot_value
        def shell(script):
            if "--list" in script:
                return record("iDroid panel#987\n")
            return record("16666666\n" + "\n".join(f"1 {stamp} 3" for stamp in stamps))
        self.exp.shell = mock.Mock(side_effect=shell)
        self.exp.device_clock = mock.Mock(side_effect=[RuntimeError("clock missing"), 200] if clock_error else [100, 200])
        with mock.patch.object(state.time, "sleep"), mock.patch.object(state.time, "monotonic", side_effect=[0, 0, 0, 13, 13]):
            return self.exp.restore({"101": 123}, 12, 45)

    def test_restore_accepts_only_device_window_fresh_presents(self):
        result = self.run_restore([99, 100, 101, 200, 201])
        self.assertTrue(result["verified"])
        sample = result["samples"][0]
        self.assertEqual(sample["fresh_present_timestamps_ns"], [101, 200])
        self.assertEqual(sample["layer"], "iDroid panel#987")
        self.exp.start_activity.assert_called_once_with(state.RESUME_COMMAND)

    def test_stale_sf_cache_cannot_verify_resume(self):
        result = self.run_restore([99, 100, 201])
        self.assertFalse(result["verified"])
        self.assertIn("fresh SF", result["error"])

    def test_changed_starttime_invalidates_recovery_even_with_fresh_sf(self):
        result = self.run_restore([101], snapshot("101", 999))
        self.assertFalse(result["verified"])
        self.assertIn("PID/starttime changed", result["error"])

    def test_clock_failure_still_dispatches_restore_but_cannot_verify(self):
        result = self.run_restore([101], clock_error=True)
        self.exp.start_activity.assert_called_once_with(state.RESUME_COMMAND)
        self.assertFalse(result["verified"])
        self.assertIn("clock missing", result["clock_error"])

    def test_restore_command_exception_recorded(self):
        self.exp.device_clock = mock.Mock(return_value=100)
        self.exp.start_activity.side_effect = RuntimeError("restore denied")
        result = self.exp.restore({"101": 123}, 12, 45)
        self.assertFalse(result["verified"])
        self.assertIn("restore denied", result["error"])
        self.exp.save.assert_any_call("restored.json", result)


class MainTests(unittest.TestCase):
    def setUp(self):
        self.exp = mock.create_autospec(state.StateExperiment, instance=True)
        self.exp.out = Path("not-created")
        self.exp.commands = []
        self.exp.snapshot.return_value = snapshot()
        self.exp.observe.return_value = {"parsed": {"classification": "foreground"}}
        self.exp.trial.return_value = {"name": "01-cover", "complete": True}
        self.constructor = mock.patch.object(state, "StateExperiment", return_value=self.exp)
        self.constructor.start()
        self.addCleanup(self.constructor.stop)
        print_patcher = mock.patch("builtins.print")
        print_patcher.start()
        self.addCleanup(print_patcher.stop)
        self.args = ["--serial", "offline", "--adb", "never-execute-adb", "--out", "not-created"]

    def test_default_read_only_never_runs_clock_or_lifecycle_actions(self):
        state.main(self.args)
        self.exp.command.assert_called_once_with(["get-state"])
        self.exp.trial.assert_not_called()
        self.exp.restore.assert_not_called()
        self.exp.start_activity.assert_not_called()
        self.exp.screenshot.assert_not_called()
        self.exp.device_clock.assert_not_called()

    def test_active_requires_existing_foreground_and_clock_before_trial(self):
        self.exp.observe.return_value = {"parsed": {"classification": "unknown"}}
        with self.assertRaises(SystemExit):
            state.main(self.args + ["--run"])
        self.exp.trial.assert_not_called()
        self.exp.device_clock.assert_not_called()

    def test_missing_probe_causes_no_transition(self):
        self.exp.device_clock.side_effect = RuntimeError("native clock not deployed")
        with self.assertRaises(SystemExit):
            state.main(self.args + ["--run"])
        self.exp.trial.assert_not_called()
        self.exp.start_activity.assert_not_called()

    def test_first_failed_group_stops_following_repeats_and_preserves_errors(self):
        self.exp.trial.return_value = {"name": "01-cover", "complete": False,
                                       "error": "away failed", "restore_error": "restore failed"}
        with self.assertRaises(SystemExit):
            state.main(self.args + ["--run", "--repeats", "3"])
        self.assertEqual(self.exp.trial.call_count, 1)
        summaries = [call.args[1] for call in self.exp.save.call_args_list if call.args[0] == "summary.json"]
        self.assertFalse(summaries[-1]["complete"])
        self.assertEqual(summaries[-1]["results"][0]["restore_error"], "restore failed")


if __name__ == "__main__":
    unittest.main()
