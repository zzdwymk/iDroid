# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline protocol/cleanup checks; no adb or real subprocesses."""
import json
import unittest
from unittest import mock

import gpu_phase2_smoke as smoke


def client_text(iterations=2, buffers=1):
    rows = [{"schema": smoke.SCHEMA, "kind": "meta", "iterations": iterations, "warmup": 1, "buffers": buffers}]
    for case in ("heap_unique", "heap_cached", "empty_cb"):
        for i in range(buffers if case == "empty_cb" else iterations):
            row = {"schema": smoke.SCHEMA, "kind": "sample", "case": case, "iteration": i,
                   "wall_ns": 1000 + i * 100, "caller_cpu_ns": 400 + i * 10}
            if case != "empty_cb": row["reply_seq"] = i + 1 if case == "heap_unique" else 0
            else: row.update(status=0, gpu_start_ns=0, gpu_end_ns=0, wait_completions_call_wall_ns=100)
            rows.append(row)
    rows.append({"schema": smoke.SCHEMA, "kind": "end", "status": "complete"})
    return rows


class ClientTests(unittest.TestCase):
    def summary(self, rows):
        return smoke.client_summary("\n".join(json.dumps(r) for r in rows), 2, 1)

    def test_valid_smoke_keeps_gpu_timer_unknown(self):
        result = self.summary(client_text())
        self.assertEqual(result["heap_unique"]["count"], 2)
        self.assertEqual(result["empty_cb"]["gpu_timer_available"], 0)
        self.assertEqual(result["empty_cb"]["gpu_timer_unavailable"], 1)
        self.assertNotIn("gpu_duration_ms", result["empty_cb"])

    def test_missing_end_is_incomplete(self):
        with self.assertRaisesRegex(ValueError, "end marker"):
            self.summary(client_text()[:-1])

    def test_duplicate_or_missing_samples_are_rejected(self):
        rows = client_text()
        for changed in (rows[:-1] + [rows[1], rows[-1]], rows[:1] + rows[2:]):
            with self.subTest(rows=changed), self.assertRaises(ValueError): self.summary(changed)

    def test_wrong_schema_is_rejected(self):
        rows = client_text(); rows[0]["schema"] = "other"
        with self.assertRaises(ValueError): self.summary(rows)

    def test_query_cache_route_requires_sequence_evidence(self):
        for index, seq in ((1, 0), (3, 1)):
            rows = client_text(); rows[index]["reply_seq"] = seq
            with self.subTest(index=index), self.assertRaises(ValueError): self.summary(rows)

    def test_invalid_cpu_wall_fields_are_not_zeros(self):
        for field in ("wall_ns", "caller_cpu_ns", "iteration"):
            for value in (None, True, -1, 1.5, "100"):
                rows = client_text(); rows[1][field] = value
                with self.subTest(field=field, value=value), self.assertRaises(ValueError): self.summary(rows)

    def test_failed_cb_is_not_smoke_success(self):
        rows = client_text(); rows[-2]["status"] = 1
        with self.assertRaisesRegex(ValueError, "CB completion failed"): self.summary(rows)

    def test_count_metadata_must_match_runner(self):
        rows = client_text(); rows[0]["iterations"] = 1
        with self.assertRaisesRegex(ValueError, "protocol mismatch"): self.summary(rows)

    def test_cpu_exceeds_wall_is_counted_not_clamped(self):
        rows = client_text(); rows[1]["caller_cpu_ns"] = 2000
        result = self.summary(rows)
        self.assertEqual(result["heap_unique"]["cpu_exceeds_wall"], 1)

    def test_wake_call_is_separate_from_cb_wall(self):
        result = self.summary(client_text())["empty_cb"]
        self.assertEqual(result["wall_ms"]["median"], .001)
        self.assertEqual(result["wait_completions_call_wall_ms"]["median"], .0001)


class ScriptTests(unittest.TestCase):
    base = "files/dev/phase2-smoke-123456abcdef"
    socket = "@idroid.perf.phase2.123456abcdef.1"

    def script(self, base=None, socket=None, mode="on", index=1, iterations=128, warmup=16, buffers=16):
        return smoke.trial_script(base or self.base, index, mode, socket or self.socket, iterations, warmup, buffers)

    def test_cleanup_targets_only_spawned_child_and_unique_executable(self):
        _, script = self.script()
        self.assertIn("H=$!", script)
        self.assertIn("readlink /proc/$H/exe", script)
        self.assertIn('= "$target"', script)
        self.assertIn("trap cleanup EXIT HUP INT TERM", script)
        self.assertIn("kill -KILL", script)
        for forbidden in ("pkill", "killall", "force-stop", "adb install", "settings put", "drop_caches", "su ", "rm -"):
            self.assertNotIn(forbidden, script)

    def test_on_off_change_only_diagnostic_flag(self):
        _, on = self.script(mode="on")
        _, off = self.script(mode="off")
        self.assertIn("--phase2-timing", on)
        self.assertNotIn("--phase2-timing", off)
        self.assertEqual(on.replace("trial-01-on", "trial-01-off").replace(" --phase2-timing", ""), off)

    def test_refuses_production_socket_or_unsafe_directory(self):
        for socket in ("@dev.idroid.panel.gpu", "/data/local/tmp/gpu", "@idroid.perf.phase2.bad;evil"):
            with self.subTest(socket=socket), self.assertRaises(ValueError): self.script(socket=socket)
        for base in ("files/root", "files/dev/../root", "/data/local/tmp/idroid", self.base + "/extra"):
            with self.subTest(base=base), self.assertRaises(ValueError): self.script(base=base)

    def test_refuses_unbounded_or_invalid_protocol(self):
        for changed in ({"index": 0}, {"index": 17}, {"mode": "other"}, {"iterations": 0},
                        {"iterations": 513}, {"warmup": 0}, {"warmup": 65}, {"buffers": 0}, {"buffers": 65}):
            with self.subTest(changed=changed), self.assertRaises(ValueError): self.script(**changed)

    def test_shell_script_has_no_general_guest_or_display_path(self):
        path, script = self.script()
        self.assertTrue(path.startswith(self.base + "/trial-"))
        self.assertNotIn("files/root", script)
        self.assertNotIn("--display", script)
        self.assertIn("--surface-ram 0", script)


if __name__ == "__main__":
    unittest.main()
