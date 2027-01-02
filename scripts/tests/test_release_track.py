"""Package prebuilt fixtures with the actual PowerShell manifest code, offline."""

import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


SCRIPTS = Path(__file__).resolve().parents[1]
PWSH = shutil.which("pwsh")
VERSION = "2.0.47"
HA_ASSET = "openstation-ha-installer"
HA_CONTENT = b"pinned installer"
HA_HEADER = "daemon/src/net/ha_installer_pin.hpp"
MOCK_GRADLE = """
$gradle = {
    if ($args -notcontains 'assembleRelease') { throw 'Expected a release build' }
    Copy-Item -LiteralPath 'input' -Destination 'app/build/outputs/apk/release/app-release.apk' -Force
    $global:LASTEXITCODE = 0
}
"""
MODELS = {
    # Script, model directory, device ID, stable tag, beta tag.
    "max": ("build_firmware.ps1", "", "yandexstation_2", "v2.0.47", "v2.0.47-beta"),
    "one": ("build_one.ps1", "one", "tulip-d1", "v2.0.47", "v2.0.47-one-beta"),
    "midi": ("build_midi.ps1", "midi", "cucumber", "v2.0.47-midi", "v2.0.47-midi-beta"),
}
ONE_HELPERS = ("yst1_ampd", "libyst1route.so", "libfortify_compat.so", "apply.sh",
               "start.sh", "boot_net.sh", "wifi.sh", "mediaserver.sh", "audio_policy.conf")


def packaging_steps(model):
    """Keep actual parameter binding, path selection and publishing. Omit compilers."""
    src = (SCRIPTS / MODELS[model][0]).read_text(encoding="utf-8-sig")

    def line(prefix):
        return next(s for s in src.splitlines() if s.startswith(prefix)) + "\n"

    if model == "midi":
        # CMake provides the Rust wake helper in the selected build directory.
        return (src[:src.index("$ZigExe = $null")] + "$Strip = $null\n$ZigExe = $null\n"
                + line("New-Item -ItemType Directory -Force -Path $OutDir")
                + src[src.index("$BuiltBin = "):])

    setup = src[:src.index("\n$sdkRoot = ")] + "\n"
    if model == "one":
        return (setup + src[src.index('. "$PSScriptRoot\\release_track.ps1"'):src.index("if ($Clean")]
                + MOCK_GRADLE + src[src.index('foreach ($app in @("launcher", "ime"))'):])
    return (setup + MOCK_GRADLE + src[src.index("$buildDir = "):src.index("if ($Clean")]
            + src[src.index("$fwImePrebuilt = "):])


def snapshot(directory, skip=None):
    return {f.relative_to(directory): (f.read_bytes(), f.stat().st_mtime_ns)
            for f in directory.rglob("*") if f.is_file() and skip not in f.parents}


@unittest.skipUnless(PWSH, "PowerShell 7 (pwsh) is required")
class ReleaseTrackTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="ota fixture ")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.scripts = self.root / "scripts"
        self.scripts.mkdir()
        shutil.copyfile(SCRIPTS / "release_track.ps1", self.scripts / "release_track.ps1")
        for model in MODELS:
            (self.scripts / MODELS[model][0]).write_text(packaging_steps(model), encoding="utf-8")
        self.write("daemon/src/main.cpp", f'constexpr auto kFirmwareVersion = "{VERSION}";')
        self.write("launcher/app/build.gradle.kts", f'versionName = "{VERSION}"')
        self.write(HA_HEADER, f'constexpr char kHaInstallerSha256[] = "{hashlib.sha256(HA_CONTENT).hexdigest()}";')
        self.write(f"firmware/{HA_ASSET}", HA_CONTENT.decode())
        self.write("launcher/app/build/outputs/apk/release/output-metadata.json", json.dumps({
            "elements": [{"versionName": VERSION, "outputFile": "app-release.apk"}]}))
        for app in ("launcher", "ime"):
            self.write(f"{app}/app/build/outputs/apk/release/app-release.apk", "obsolete checkout")
        for model, (_, name, *_) in MODELS.items():
            base = Path("firmware") / name
            support = {"max": ("bootanimation.zip", "logo.img"), "one": ONE_HELPERS,
                       "midi": ("install_midi.sh",)}[model]
            for filename in support:
                self.write(base / filename, f"{model} {filename}")
            suffix = "" if model == "max" else "-" + name
            for extra in ("", "-beta"):
                build = Path("daemon") / ("build" + suffix + extra)
                for filename in ("openstationd", "bootlogod", "midi_alice_wake"):
                    self.write(build / filename, f"{model}{extra} {filename}")

    def write(self, name, data):
        file = self.root / name
        file.parent.mkdir(exist_ok=True, parents=True)
        file.write_bytes(data.encode("utf-8"))

    def package(self, model, track=None, *, reject=False, version=None, bridge=False):
        args = [PWSH, "-NoProfile", "-NonInteractive", "-File", str(self.scripts / MODELS[model][0])]
        if model != "midi":
            for app in ("launcher", "ime"):
                self.write(f"{app}/input", f"{model} {app} {track or 'stable'}")
            args += ["-Changelog", f"{model} {track or 'stable'}"]
        if bridge:
            self.write("launcher/input", "compact launcher")
            args.append("-BuildBridge")
        if version is not None:
            args += ["-Version", version]
        if track is not None:
            args += ["-ReleaseTrack", track]
        run = subprocess.run(args, cwd=self.root, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, timeout=60)
        self.assertEqual(run.returncode != 0, reject, run.stdout.decode("utf-8", "replace"))

    def check_manifest(self, model, beta):
        _, folder, device, stable_tag, beta_tag = MODELS[model]
        tag = beta_tag if beta else stable_tag
        base = self.root / "firmware" / folder
        if beta:
            base /= "beta"
        manifest_name = "manifest-v2.json" if model in ("one", "max") and not beta else "manifest.json"
        manifest = json.loads((base / manifest_name).read_text(encoding="utf-8"))
        self.assertEqual(manifest["version"], VERSION)
        self.assertEqual(manifest["device"], device)
        self.assertEqual(manifest["channel"], model)
        self.assertIs(manifest["isBeta"], model != "max")
        if beta:
            self.assertEqual(manifest["releaseTrack"], "beta")
        else:
            self.assertNotIn("releaseTrack", manifest)
        kind = model + ("-beta" if beta else "")
        self.assertEqual((base / "openstationd").read_bytes(), f"{kind} openstationd".encode())
        expected = {"daemon"}
        if model == "midi":
            expected.update(("midi_alice_wake", "install_script"))
        else:
            expected.update(("launcher", "ime", "bootlogod"))
            for app in ("ime", "launcher"):
                apk = base / manifest["files"][app]["fileName"]
                self.assertEqual(apk.read_text(), f"{model} {app} {'beta' if beta else 'stable'}")
            if beta:
                self.assertEqual((base / HA_ASSET).read_bytes(), HA_CONTENT)
            if model == "one":
                expected.update(("yst1_ampd", "libyst1route"))
                for filename in ONE_HELPERS:
                    self.assertTrue((base / filename).is_file(), filename)
            else:
                expected.update(("optionalBootanimation", "bootlogo"))
        self.assertEqual(set(manifest["files"]), expected)
        for key, entry in manifest["files"].items():
            filename = entry["fileName"]
            asset = filename
            if model == "one" and not beta and key in ("daemon", "bootlogod"):
                asset = "one-" + filename
            url = f"https://github.com/Olegu621/OPENSTATION/releases/download/{tag}/{asset}"
            self.assertEqual(entry["url"], url)
            payload = (base / filename).read_bytes()
            self.assertEqual(entry["sha256"], hashlib.sha256(payload).hexdigest())
            self.assertEqual(entry["size"], len(payload))

    def test_isolated_publication(self):
        for model, (_, folder, *_) in MODELS.items():
            with self.subTest(model=model):
                firmware = self.root / "firmware"
                beta = firmware / folder / "beta"
                if model == "one":
                    self.write("firmware/one/manifest.json", "legacy Android 6 bridge")
                if model == "max":
                    self.write("firmware/manifest.json", "legacy 32 MiB bridge")
                self.package(model)  # Legacy invocation must still build stable.
                self.check_manifest(model, False)
                previous = snapshot(firmware, skip=beta)
                self.package(model, "beta")
                self.assertEqual(snapshot(firmware, skip=beta), previous)
                self.check_manifest(model, True)
                beta_files = snapshot(beta)
                self.package(model, "stable")
                self.assertEqual(snapshot(beta), beta_files)
                if model == "one":
                    self.assertEqual((firmware / folder / "manifest.json").read_text(), "legacy Android 6 bridge")
                if model == "max":
                    self.assertEqual((firmware / "manifest.json").read_text(), "legacy 32 MiB bridge")
                self.check_manifest(model, False)

    def test_max_bridge_reuses_published_files_and_epoch(self):
        self.package("max")
        firmware = self.root / "firmware"
        full = firmware / "manifest-v2.json"
        base = json.loads(full.read_text(encoding="utf-8"))
        base["buildTimeUtc"] = "2026-01-01T10:00:00Z"
        full.write_text(json.dumps(base), encoding="utf-8")
        original = snapshot(firmware)
        self.write("daemon/build/openstationd", "unreleased daemon")
        self.package("max", bridge=True)
        after = snapshot(firmware)
        self.assertEqual(original, {key: after[key] for key in original})
        stage = json.loads((firmware / "manifest.json").read_text(encoding="utf-8"))
        self.assertEqual(stage["buildTimeUtc"], base["buildTimeUtc"])
        apk = stage["files"].pop("launcher")
        self.assertEqual(apk["fileName"], "OpenStationLauncher.apk")
        self.assertTrue(apk["url"].endswith("/OpenStationLauncherBridge.apk"))
        base["files"].pop("launcher")
        self.assertEqual(stage["files"], base["files"])
        self.write("firmware/openstationd", "modified after release")
        previous = snapshot(firmware)
        self.package("max", bridge=True, reject=True)
        self.assertEqual(snapshot(firmware), previous)

    def test_bad_ha_pin_leaves_existing_beta_untouched(self):
        firmware = self.root / "firmware"
        self.write(f"firmware/{HA_ASSET}", "different installer")
        for model in ("max", "one"):
            with self.subTest(model=model):
                self.write(firmware / MODELS[model][1] / "beta" / HA_ASSET, "prior installer")
                previous = snapshot(firmware)
                self.package(model, "beta", reject=True)
                self.assertEqual(snapshot(firmware), previous)

    def test_unpinned_installer_is_not_copied(self):
        self.write(HA_HEADER, 'constexpr char kHaInstallerSha256[] = "";')
        for model in ("max", "one"):
            with self.subTest(model=model):
                self.package(model, "beta")
                beta = self.root / "firmware" / MODELS[model][1] / "beta"
                self.assertFalse((beta / HA_ASSET).exists())

    def test_midi_rejects_mismatched_and_missing_version(self):
        firmware = self.root / "firmware"
        previous = snapshot(firmware)
        self.package("midi", "beta", version="2.0.48", reject=True)
        self.write("daemon/src/main.cpp", "// No version.")
        self.package("midi", reject=True)
        self.assertEqual(snapshot(firmware), previous)

    def test_stale_launcher_metadata_cannot_publish(self):
        self.write("launcher/app/build/outputs/apk/release/output-metadata.json", json.dumps({
            "elements": [{"versionName": "2.0.46", "outputFile": "app-release.apk"}]}))
        firmware = self.root / "firmware"
        previous = snapshot(firmware)
        for model in ("max", "one"):
            with self.subTest(model=model):
                self.package(model, "beta", reject=True)
                self.assertEqual(snapshot(firmware), previous)

    def test_misspelled_track_cannot_publish(self):
        firmware = self.root / "firmware"
        previous = snapshot(firmware)
        for model in MODELS:
            with self.subTest(model=model):
                self.package(model, "btea", reject=True)
                self.assertEqual(snapshot(firmware), previous)

    def test_non_directory_at_beta_path_is_rejected(self):
        self.write("firmware/beta", "existing data")
        firmware = self.root / "firmware"
        previous = snapshot(firmware)
        self.package("max", "beta", reject=True)
        self.assertEqual(snapshot(firmware), previous)


if __name__ == "__main__":
    unittest.main()
