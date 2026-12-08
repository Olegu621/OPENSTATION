import json
import os
import unittest
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "scripts"))

import build_plugins_index as bpi  # noqa: E402

LEGACY_REMOVED_IDS = {
    "cinema-ambilight",
    "crypto-rates",
    "telegram-notifier",
    "webhook-automations",
    "wol-pc",
}


class PluginsCatalogTests(unittest.TestCase):
    def test_index_matches_manifests_and_contains_only_dsp(self):
        expected = bpi.build_index()
        ids = [p["id"] for p in expected["plugins"]]
        self.assertEqual(ids, ["alerts", "dsp", "live-personas"])
        self.assertTrue(expected["plugins"][0]["builtin"])
        self.assertEqual(expected["plugins"][0]["uiMode"], "alerts")
        by_id = {p["id"]: p for p in expected["plugins"]}
        self.assertEqual(by_id["dsp"]["uiMode"], "dsp")
        self.assertEqual(by_id["live-personas"]["uiMode"], "personas")
        self.assertEqual(by_id["live-personas"]["apiVersion"], 3)
        self.assertIn("assistant.profile", by_id["live-personas"]["permissions"])
        self.assertIn("http.route", by_id["alerts"]["permissions"])
        self.assertEqual(expected["schemaVersion"], 2)

        for legacy_id in LEGACY_REMOVED_IDS:
            self.assertFalse(os.path.exists(os.path.join(bpi.PLUGINS_DIR, legacy_id)))

        with open(bpi.INDEX_PATH, "r", encoding="utf-8") as f:
            actual = json.load(f)
        self.assertEqual(actual, expected)

    def test_plugin_ids_and_tool_names_unique(self):
        index = bpi.build_index()
        ids = [p["id"] for p in index["plugins"]]
        self.assertEqual(len(ids), len(set(ids)))
        all_tools = []
        for p in index["plugins"]:
            all_tools.extend(p["tools"])
        self.assertEqual(len(all_tools), len(set(all_tools)))


if __name__ == "__main__":
    unittest.main()
