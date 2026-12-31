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
        cls.manifest = json.loads((FIRMWARE / "manifest.json").read_text(encoding="utf-8-sig"))

    def test_device_and_source_versions(self):
        self.assertEqual(self.manifest["device"], "yandexstation_2")
        version = self.manifest["version"]
        self.assertRegex(version, r"^\d+\.\d+\.\d+$")
        for path, key in [
            ("daemon/src/main.cpp", "kFirmwareVersion"),
            ("launcher/app/build.gradle.kts", "versionName"),
        ]:
            with self.subTest(path=path):
                source = (ROOT / path).read_text(encoding="utf-8-sig")
                self.assertEqual(re.findall(r'\b' + key + r'\s*=\s*"([^"]+)"', source), [version])

    def test_release_files(self):
        files = self.manifest["files"]
        keys = set(files).intersection(("bootanimation", "optionalBootanimation"))
        self.assertEqual(len(keys), 1)
        self.assertEqual(files[keys.pop()]["fileName"], "bootanimation.zip")
        self.assertEqual({key: files[key]["fileName"] for key in REQUIRED}, REQUIRED)
        names = set()
        for key, entry in files.items():
            name = entry["fileName"]
            with self.subTest(file=name):
                self.assertRegex(name, r"^[A-Za-z0-9][A-Za-z0-9._-]*$")
                self.assertNotIn(name.casefold(), names)
                names.add(name.casefold())
                path = FIRMWARE / name
                self.assertTrue(path.is_file())
                self.assertGreater(entry["size"], 0)
                self.assertEqual(path.stat().st_size, entry["size"])
                self.assertEqual(sha256(path), entry["sha256"])
                expected = "https://github.com/Olegu621/OPENSTATION/releases/download"
                self.assertEqual(entry["url"], f"{expected}/v{self.manifest['version']}/{name}")
                if key in ("daemon", "launcher", "ime"):
                    self.assertLessEqual(entry["size"], 64 * 1024**2)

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
        # A Max-only radio hotfix must leave the Android 6 channel pinned
        # to its tested bridge and second-stage launcher.
        self.assertIn(active["version"], {"2.0.49", self.manifest["version"]})
        if active["version"] == legacy["version"]:
            self.assertGreaterEqual(active["buildTimeUtc"], legacy["buildTimeUtc"])
            different = {key for key, entry in active["files"].items()
                         if entry["sha256"] != legacy["files"][key]["sha256"]}
            self.assertEqual(different, {"launcher"})
        separate = active["version"] != self.manifest["version"]
        if separate:
            self.assertEqual(active["files"]["launcher"], {
                "fileName": "OpenStationLauncher.apk",
                "size": 43547010,
                "sha256": "e322550960c69673fee80a4ce535243aa25e6b3a3f0137ec62272dd4ff771fbc",
                "url": "https://github.com/Olegu621/OPENSTATION/releases/download/v2.0.49/OpenStationLauncher.apk",
            })
        else:
            self.assertEqual(active["files"]["launcher"], self.manifest["files"]["launcher"])
        for key, entry in active["files"].items():
            if separate and key == "launcher":
                continue  # verified against the signed v2.0.49 artifact above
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
