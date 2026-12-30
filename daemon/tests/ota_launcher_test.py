"""Exercise the actual Android launcher installation script against a fake pm."""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest


HEADER = (Path(__file__).parents[1] / "src/ota/ota_launcher.hpp").read_text(encoding="utf-8")
INSTALL = re.search(r'R"SH\((.*?)\)SH"', HEADER, re.DOTALL)[1].replace("/system/bin/pm", "fake_pm")
# Never use the host's Android staging location, even when running against a real SDK.
INSTALL = INSTALL.replace("/data/local/tmp/", "./")
MOCK = r"""
LAUNCHER_APK="$PWD/new file.apk"
getprop() { echo "${sdk:-28}"; }
timeout() { shift; "$@"; }
sleep() { :; }
fake_pm() {
  case "$1" in
    path)
      [ "$*" = "path --user 0 com.openstation.launcher" ] || return 1
      [ "$scenario" != missing ] || return 1
      printf 'package:%s/base.apk\npackage:%s/split.apk\n' "$PWD" "$PWD"
      return 0 ;;
    install) printf '%s\n' "$*" >> calls ;;
    *) touch forbidden; return 1 ;;
  esac
  if [ "$5" = "-S" ]; then
    [ "$6" = 9 ] && cmp -s - "$LAUNCHER_APK" || return 2
    if [ "$scenario" = legacy ]; then echo "Unknown option -S"; return 1; fi
  elif [ "$5" != "$LAUNCHER_APK" ]; then
    return 3
  fi
  case "$scenario" in
    signature) echo 'Failure [INSTALL_FAILED_UPDATE_INCOMPATIBLE: signatures do not match]'; return 1 ;;
    conflict) echo 'Failure [INSTALL_FAILED_UPDATE_INCOMPATIBLE: test]'; return 1 ;;
    space) echo 'Failure [INSTALL_FAILED_INSUFFICIENT_STORAGE]'; return 1 ;;
    corrupt) echo 'Failure [INSTALL_PARSE_FAILED_NO_CERTIFICATES: private details]'; return 1 ;;
    downgrade) echo 'Failure [INSTALL_FAILED_VERSION_DOWNGRADE]'; return 1 ;;
    timeout) return 124 ;;
    silent) return 0 ;;
    stale) echo Success; return 0 ;;
    lost) cp "$LAUNCHER_APK" base.apk; return 1 ;;
  esac
  cp "$LAUNCHER_APK" base.apk && echo Success
}
"""


class LauncherInstallTest(unittest.TestCase):
    def test_api23_private_source(self):
        stub = r"""
sdk=23
IME_APK=$LAUNCHER_APK
fake_pm() {
  case "$1" in
    path)
      [ "$#" = 2 ] || exit 5
      [ "$2" = "com.openstation.$pkg" ] || exit 6
      printf 'package:%s/base.apk\n' "$PWD"
      return 0 ;;
    install)
      [ "$2 $3 $4" = "--user 0 -r" ] || exit 7
      if [ "$pkg" = ime ]; then
        [ "$5" = -d ] && [ "$#" = 6 ] || exit 8
        target=$6
      else
        [ "$#" = 5 ] || exit 9
        target=$5
      fi ;;
    *) touch forbidden; exit 10 ;;
  esac
  case "$target" in ./openstation-pm-*/verified.apk) ;; *) exit 11 ;; esac
  cmp -s "$LAUNCHER_APK" "$target" || exit 12
  echo "$target" >> calls
  if [ "$scenario" = reject ]; then echo "Failure [INSTALL_FAILED_INVALID_URI]"; return 1; fi
  if [ "$scenario" != stale ]; then cp "$target" base.apk || return 1; fi
  echo Success
}
if [ "$scenario" = copy_error ]; then cp() { return 1; }; fi
if [ "$pkg" = ime ]; then install_legacy_ime; else install_launcher; fi
"""
        for pkg in ("ime", "launcher"):
            for scenario in ("success", "reject", "copy_error", "stale"):
                with self.subTest(pkg=pkg, scenario=scenario), tempfile.TemporaryDirectory() as tmp:
                    root = Path(tmp)
                    (root / "base.apk").write_bytes(b"old")
                    (root / "new file.apk").write_bytes(b"candidate")
                    result = subprocess.run([os.environ.get("OPENSTATION_TEST_BASH", "bash"), "-c", MOCK + INSTALL + stub],
                                            cwd=tmp, env=dict(os.environ, scenario=scenario, pkg=pkg),
                                            capture_output=True, encoding="utf-8", timeout=15)
                    self.assertEqual(result.returncode == 0, scenario == "success", (result.stdout, result.stderr))
                    self.assertEqual((root / "calls").exists(), scenario != "copy_error")
                    self.assertFalse((root / "forbidden").exists())
                    self.assertFalse(list(root.glob("openstation-pm-*")))
                    self.assertEqual((root / "new file.apk").read_bytes(), b"candidate")
                    self.assertEqual((root / "base.apk").read_bytes(), b"candidate" if scenario == "success" else b"old")

    def run_case(self, scenario, ok, reason="", attempts=1):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "base.apk").write_bytes(b"old")
            (root / "new file.apk").write_bytes(b"candidate")
            cmd = MOCK + INSTALL + '\ninstall_launcher && exit 0; echo "$LAUNCHER_ERROR"; exit 1'
            result = subprocess.run([os.environ.get("OPENSTATION_TEST_BASH", "bash"), "-c", cmd],
                                    cwd=tmp, env=dict(os.environ, scenario=scenario),
                                    capture_output=True, encoding="utf-8", timeout=15)
            self.assertEqual(result.returncode, 0 if ok else 1, (result.stdout, result.stderr))
            self.assertIn(reason, result.stdout)
            self.assertNotIn("private details", result.stdout)
            self.assertFalse((root / "forbidden").exists())
            calls = (root / "calls").read_text().splitlines()
            self.assertEqual(len(calls), attempts, calls)
            self.assertEqual(calls[0], "install --user 0 -r -S 9")
            if ok:
                self.assertEqual((root / "base.apk").read_bytes(), b"candidate")
            elif scenario != "missing":
                self.assertEqual((root / "base.apk").read_bytes(), b"old")

    def test_stream(self):
        self.run_case("stream", True)

    def test_path_fallback(self):
        self.run_case("legacy", True, attempts=2)

    def test_lost_reply_but_committed(self):
        self.run_case("lost", True)

    def test_success_but_old_or_unregistered_apk(self):
        for scenario in ("stale", "missing"):
            with self.subTest(scenario=scenario):
                self.run_case(scenario, False, "подтвердить")

    def test_silent_zero_exit_is_not_success(self):
        self.run_case("silent", False, "подтвердить", 2)

    def test_no_destructive_or_unnecessary_retry(self):
        for scenario, reason in (("signature", "Подпись"), ("space", "места"),
                                 ("conflict", "INSTALL_FAILED_UPDATE_INCOMPATIBLE"),
                                 ("corrupt", "INSTALL_PARSE_FAILED_NO_CERTIFICATES"),
                                 ("downgrade", "INSTALL_FAILED_VERSION_DOWNGRADE"),
                                 ("timeout", "прервана")):
            with self.subTest(scenario=scenario):
                self.run_case(scenario, False, reason)


if __name__ == "__main__":
    unittest.main()
