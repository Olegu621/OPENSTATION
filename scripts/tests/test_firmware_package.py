"""Verify the checked-in Max release as shipped, without building or deploying."""
import hashlib
import json
import re
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
FIRMWARE = ROOT / "firmware"
REQUIRED = {
    "daemon": "openstationd",
    "bootlogod": "bootlogod",
    "launcher": "OpenStationLauncher.apk",
    "ime": "OpenStationIME.apk",
    "bootlogo": "logo.img",
}


def sha256(file):
    digest = hashlib.sha256()
    with file.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


class FirmwarePackageTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.bridge = json.loads((FIRMWARE / "manifest.json").read_text(encoding="utf-8-sig"))
        cls.manifest = json.loads((FIRMWARE / "manifest-v2.json").read_text(encoding="utf-8-sig"))

    def test_device_and_source_versions(self):
        for m in (self.bridge, self.manifest):
            self.assertEqual(m["device"], "yandexstation_2")
            self.assertEqual(m["channel"], "max")
            self.assertEqual(m.get("releaseTrack", "stable"), "stable")
        version = self.manifest["version"]
        self.assertRegex(version, r"^\d+\.\d+\.\d+$")
        for path, key in [
            ("daemon/src/main.cpp", "kFirmwareVersion"),
            ("launcher/app/build.gradle.kts", "versionName"),
        ]:
            with self.subTest(path=path):
                source = (ROOT / path).read_text(encoding="utf-8-sig")
                self.assertEqual(re.findall(r'\b' + key + r'\s*=\s*"([^"]+)"', source), [version])

    def _check_max_manifest(self, manifest, required_files, max_bytes, check_local=True, asset_names=None):
        files = manifest["files"]
        keys = set(files).intersection(("bootanimation", "optionalBootanimation"))
        self.assertEqual(len(keys), 1)
        self.assertEqual(files[keys.pop()]["fileName"], "bootanimation.zip")
        self.assertEqual({key: files[key]["fileName"] for key in required_files}, required_files)
        names = set()
        for key, entry in files.items():
            name = entry["fileName"]
            with self.subTest(file=name):
                self.assertRegex(name, r"^[A-Za-z0-9][A-Za-z0-9._-]*$")
                self.assertNotIn(name.casefold(), names)
                names.add(name.casefold())
                self.assertGreater(entry["size"], 0)
                asset = (asset_names or {}).get(key, name)
                if check_local:
                    path = FIRMWARE / asset
                    self.assertTrue(path.is_file())
                    self.assertEqual(path.stat().st_size, entry["size"])
                    self.assertEqual(sha256(path), entry["sha256"])
                expected = "https://github.com/Olegu621/OPENSTATION/releases/download"
                self.assertEqual(entry["url"], f"{expected}/v{manifest['version']}/{asset}")
                if key in ("daemon", "launcher", "ime"):
                    self.assertLessEqual(entry["size"], max_bytes)

    def test_release_files(self):
        self._check_max_manifest(self.manifest, REQUIRED, 64 * 1024**2)

    def test_max_legacy_32mib_bridge(self):
        # 2.0.4 saves by fileName, then both install paths open this literal name.
        # The URL must still point to the separate APK below the old 32 MiB cap.
        self.assertEqual(self.bridge["files"]["launcher"]["fileName"], "OpenStationLauncher.apk")
        same_ver = self.manifest["version"] == self.bridge["version"]
        self._check_max_manifest(self.bridge, REQUIRED, 32 * 1024**2, check_local=same_ver,
                                 asset_names={"launcher": "OpenStationLauncherBridge.apk"})
        self.assertEqual(self.bridge["version"], "2.0.56")
        self.assertEqual(self.bridge["files"]["daemon"]["sha256"],
                         "c147a7b588b759a00394e6481181c61e96966dd35e13ce296e077f356070b891")
        self.assertEqual(self.bridge["files"]["launcher"]["sha256"],
                         "afd6e38316ee8393c71ef70c0d0a7d8df7730f34a78f1d18e5a425e2cc15d56e")
        self.assertNotEqual(self.bridge["files"]["launcher"]["sha256"],
                            self.manifest["files"]["launcher"]["sha256"])
        if not same_ver:
            # Verify the bridge APK that stays in firmware/ matches the pinned release entry.
            bridge_apk = FIRMWARE / "OpenStationLauncherBridge.apk"
            self.assertTrue(bridge_apk.is_file())
            self.assertEqual(bridge_apk.stat().st_size, self.bridge["files"]["launcher"]["size"])
            self.assertEqual(sha256(bridge_apk), self.bridge["files"]["launcher"]["sha256"])
        if same_ver:
            # A 2.0.4 daemon can coexist with the latest launcher. Both steps
            # must work on production Android without downgrade permission.
            gradle = (ROOT / "launcher/app/build.gradle.kts").read_text(encoding="utf-8-sig")
            self.assertRegex(gradle, r"(?m)^\s*versionCode\s*=\s*146\s*$")
            self.assertGreaterEqual(self.manifest["buildTimeUtc"], self.bridge["buildTimeUtc"])
            self.assertEqual(self.bridge["files"].keys(), self.manifest["files"].keys())
            different = {key for key, entry in self.manifest["files"].items()
                         if entry["sha256"] != self.bridge["files"][key]["sha256"]}
            self.assertEqual(different, {"launcher"})

    def test_one_android6_upgrade_path(self):
        one = FIRMWARE / "one"
        legacy = json.loads((one / "manifest.json").read_text(encoding="utf-8-sig"))
        active = json.loads((one / "manifest-v2.json").read_text(encoding="utf-8-sig"))
        for manifest in (legacy, active):
            self.assertEqual(manifest["channel"], "one")
            self.assertEqual(manifest["device"], "tulip-d1")
            self.assertEqual(manifest.get("releaseTrack", "stable"), "stable")
        # 2.0.46 cannot install a changed APK on Marshmallow. Its first
        # update must keep both APKs intact and only replace the daemon.
        self.assertEqual(legacy["version"], "2.0.49")
        self.assertEqual(legacy["files"]["launcher"]["sha256"],
                         "467a0e8d82772dcd719fd45eb71dd3d748353d880428588e34e01481b5fdc559")
        self.assertEqual(legacy["files"]["ime"]["sha256"],
                         "c8657c8b739d1c5dac8a65a70906c38b5ce7a58481e9939e2a785fbdde9451eb")
        self.assertEqual(legacy["files"]["launcher"]["url"],
                         "https://github.com/Olegu621/OPENSTATION/releases/download/v2.0.46/OpenStationLauncher.apk")
        # A Max-only update must leave the Android 6 channel pinned
        # to its tested bridge and second-stage launcher.
        self.assertIn(active["version"], {"2.0.49", "2.0.51", self.manifest["version"]})
        if active["version"] == legacy["version"]:
            self.assertGreaterEqual(active["buildTimeUtc"], legacy["buildTimeUtc"])
            different = {key for key, entry in active["files"].items()
                         if entry["sha256"] != legacy["files"][key]["sha256"]}
            self.assertEqual(different, {"launcher"})
        pinned_launchers = {
            "2.0.49": {
                "fileName": "OpenStationLauncher.apk",
                "size": 43547010,
                "sha256": "e322550960c69673fee80a4ce535243aa25e6b3a3f0137ec62272dd4ff771fbc",
                "url": "https://github.com/Olegu621/OPENSTATION/releases/download/v2.0.49/OpenStationLauncher.apk",
            },
            "2.0.51": {
                "fileName": "OpenStationLauncher.apk",
                "size": 44096834,
                "sha256": "495fb9aa48af9421809f1086365fe7cbeb7ed3c3be242427c0f8e96720ab5db1",
                "url": "https://github.com/Olegu621/OPENSTATION/releases/download/v2.0.51/OpenStationLauncher.apk",
            },
        }
        separate = active["version"] != self.manifest["version"]
        if separate:
            self.assertEqual(active["files"]["launcher"], pinned_launchers[active["version"]])
        else:
            self.assertEqual(active["files"]["launcher"], self.manifest["files"]["launcher"])
        for key, entry in active["files"].items():
            if separate and key == "launcher":
                continue  # verified against the signed artifact above
            folder = FIRMWARE if key in ("launcher", "ime") else one
            path = folder / entry["fileName"]
            self.assertEqual(path.stat().st_size, entry["size"])
            self.assertEqual(sha256(path), entry["sha256"])
            prefix = "one-" if key in ("daemon", "bootlogod") else ""
            self.assertEqual(entry["url"], "https://github.com/Olegu621/OPENSTATION/releases/download/"
                             f"v{active['version']}/{prefix}{path.name}")

    def test_home_assistant_installer_pin(self):
        header = (ROOT / "daemon/src/net/ha_installer_pin.hpp").read_text(encoding="utf-8")
        match = re.search(r'kHaInstallerSha256\[\]\s*=\s*"([0-9a-f]*)"', header)
        self.assertIsNotNone(match)
        if match[1]:
            self.assertEqual(sha256(FIRMWARE / "openstation-ha-installer"), match[1])


if __name__ == "__main__":
    unittest.main()
