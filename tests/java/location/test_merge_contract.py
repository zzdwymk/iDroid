#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline v0.8 merge contracts, not Android hardware or guest-delivery tests."""
import hashlib
from pathlib import Path
import unittest
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[3]
APP = ROOT / "app/src/dev/idroid/panel"
ANDROID = "{http://schemas.android.com/apk/res/android}"


class MergeContractTest(unittest.TestCase):
    def test_official_bridge_bytes(self):
        # Fixed official main 8122616, deliberately not the identically named old collector.
        self.assertEqual(hashlib.sha256((APP / "LocationLink.java").read_bytes()).hexdigest(),
                         "8c3b064fe398772d651e64ca6608fbf2a20301f9390b13dcf76669f7bf95e7cc")

    def test_snapshot_is_independent(self):
        collector = (APP / "VirtualLocationLink.java").read_text(encoding="utf-8")
        snapshot = (APP / "LocationSnapshot.java").read_text(encoding="utf-8")
        self.assertIn("final class VirtualLocationLink implements AutoCloseable", collector)
        self.assertIn("SNAPSHOT_NAME = \"location-v1\"", collector)
        self.assertIn("SIZE = 80", snapshot)
        self.assertNotIn("BatteryLink", collector)
        self.assertNotIn("requestPermissions", collector)

    def test_main_retains_official_hooks_and_input_trace(self):
        main = (APP / "MainActivity.java").read_text(encoding="utf-8")
        for hook in ["LocationLink.ask(this);", "LocationLink.start(this);",
                     "LocationLink.stop(this);", "request == LocationLink.REQUEST",
                     "InputTrace.resumed(", "InputTrace.paused();", "returnKey.cancel();"]:
            self.assertIn(hook, main)
        self.assertIn("new VirtualLocationLink(this, Kernel.home(this))", main)
        self.assertIn(".getBoolean(SettingsActivity.LOCATION_ENABLED, false)", main)
        self.assertIn("!isInPictureInPictureMode()", main)

    def test_settings_controls_only_the_snapshot(self):
        settings = (APP / "SettingsActivity.java").read_text(encoding="utf-8")
        self.assertEqual(settings.count("VirtualLocationLink.hasPermission(this)"), 3)
        self.assertNotIn("LocationLink.stop(", settings)
        self.assertIn("hardwarePrefs().getBoolean(LOCATION_ENABLED, false)", settings)
        self.assertIn("LOCATION_REQUEST = 7303", settings)

    def test_manifest_deduplicates_permissions(self):
        manifest = ET.parse(ROOT / "app/AndroidManifest.xml").getroot()
        permissions = [e.attrib[ANDROID + "name"] for e in manifest.findall("uses-permission")]
        for permission in ["ACCESS_FINE_LOCATION", "ACCESS_COARSE_LOCATION"]:
            self.assertEqual(permissions.count("android.permission." + permission), 1)
        self.assertNotIn("android.permission.ACCESS_BACKGROUND_LOCATION", permissions)
        for feature in manifest.findall("uses-feature"):
            if feature.attrib[ANDROID + "name"].startswith(("android.hardware.location", "android.hardware.bluetooth")):
                self.assertEqual(feature.attrib[ANDROID + "required"], "false")

    def test_all_three_languages_distinguish_the_official_bridge(self):
        for locale in ["values", "values-zh", "values-ja"]:
            resources = ET.parse(ROOT / "app/res" / locale / "hardware_services.xml").getroot()
            strings = {e.attrib["name"]: e.text for e in resources.findall("string")}
            self.assertIn("iOS", strings["hw_location_off"])
            self.assertIn("iOS", strings["hw_location_scope"])


if __name__ == "__main__":
    unittest.main()
