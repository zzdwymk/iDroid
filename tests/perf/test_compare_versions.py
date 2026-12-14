# SPDX-License-Identifier: GPL-3.0-or-later
"""Pure offline safety checks for version-data preparation."""
import unittest
from compare_versions import APP_HOME, RESERVE_KB, capacity_guard, copy_command, device_path, parse_df, parse_du


class DataSafetyTests(unittest.TestCase):
    base = "perf-version-compare-123456abcdef"

    def test_exact_scope_and_home_are_required(self):
        self.assertEqual(device_path(APP_HOME, self.base + "/current/files"), APP_HOME + "/" + self.base + "/current/files")
        for home in ("/data/local/tmp", "/data/user/1/dev.idroid.panel", APP_HOME + "/files"):
            with self.subTest(home=home), self.assertRaises(ValueError): device_path(home, self.base)

    def test_traversal_unrelated_paths_and_injection_are_rejected(self):
        for path in ("files", "../files", "/data", self.base + "/../files", self.base + "/./current",
                     self.base + "/current/root", self.base + ";rm -rf files", "perf-version-compare-short/current/files"):
            with self.subTest(path=path), self.assertRaises(ValueError): device_path(APP_HOME, path)

    def test_copy_only_targets_new_scope_not_original(self):
        source, target, command = copy_command(APP_HOME, self.base, "v07", "files")
        self.assertEqual(source, APP_HOME + "/files")
        self.assertEqual(target, APP_HOME + "/" + self.base + "/v07/files")
        self.assertIn("test ! -L", command)
        self.assertIn("test ! -e", command)
        self.assertIn("cp -a ", command)
        for forbidden in ("cp -al", "mv ", "rm ", "clear ", "su ", "killall", "pkill"):
            self.assertNotIn(forbidden, command)

    def test_unknown_version_component_or_existing_scope_cannot_be_copied(self):
        for variant, component in (("original", "files"), ("v07", "root"), ("other", "shared_prefs")):
            with self.subTest(variant=variant), self.assertRaises(ValueError): copy_command(APP_HOME, self.base, variant, component)

    def test_capacity_keeps_fifty_gib_reserve_and_two_full_copies(self):
        needed = 2 * (1024 + 20) + RESERVE_KB
        self.assertEqual(capacity_guard(needed, 1024, 20), needed)
        with self.assertRaises(RuntimeError): capacity_guard(needed - 1, 1024, 20)

    def test_missing_or_invalid_sizes_do_not_become_zero(self):
        for values in ((1, 0, 1), (-1, 1, 1), (1, True, 1), (1, 1.0, 1), (1, 1, -1)):
            with self.subTest(values=values), self.assertRaises(ValueError): capacity_guard(*values)

    def test_android_df_and_du_parse_actual_units(self):
        self.assertEqual(parse_df("Filesystem 1K-blocks Used Available Use% Mounted on\n/dev/block/dm-34 1000 100 900 10% /data/user/0\n"),
                         {"total_kb": 1000, "used_kb": 100, "available_kb": 900})
        self.assertEqual(parse_du("24357901\tfiles\n20\tshared_prefs\n"), {"files": 24357901, "shared_prefs": 20})

    def test_unknown_disk_telemetry_is_rejected(self):
        for text in ("", "permission denied", "Filesystem header only", "/dev/data ? ? ? 10% /data"):
            with self.subTest(text=text), self.assertRaises(ValueError): parse_df(text)


if __name__ == "__main__":
    unittest.main()
