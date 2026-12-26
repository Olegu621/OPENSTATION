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
    "bootanimation": "bootanimation.zip",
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
                    self.assertLessEqual(entry["size"], 32 * 1024**2)

    def test_home_assistant_installer_pin(self):
        header = (ROOT / "daemon/src/net/ha_installer_pin.hpp").read_text(encoding="utf-8")
        match = re.search(r'kHaInstallerSha256\[\]\s*=\s*"([0-9a-f]*)"', header)
        self.assertIsNotNone(match)
        if match[1]:
            self.assertEqual(sha256(FIRMWARE / "openstation-ha-installer"), match[1])


if __name__ == "__main__":
    unittest.main()
