"""Run the embedded OTA shell scripts in an isolated, simulated boot directory."""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest


HEADER = (Path(__file__).parents[1] / "src/ota/ota_trial.hpp").read_text(encoding="utf-8")
CONTROL, PREPARE, STOP, GUARD = re.findall(r'R"SH\((.*?)\)SH"', HEADER, re.DOTALL)
BASH = os.environ.get("OPENSTATION_TEST_BASH", "bash")
MOCK = r"""
TARGET_VER=1.6.78
boot=boot-B
ticks=0
cat() { local row; while IFS= read -r row || [ -n "$row" ]; do printf '%s\n' "$row"; done < "$1"; }
pidof() { echo "1 2 3 98 123"; }
killall() { return 127; }
kill() {
  echo "$@" >> signals
  [ "$scenario" = stuck ] && return 1
  [ "$scenario" = force ] && [ "$1" = -TERM ] && return 0
  rm -f "proc/$2/comm"
}
sync() { :; }
timeout() { shift; "$@"; }
readlink() {
  [ "$scenario" = denied ] && return 1
  if [ -e "$1" ]; then echo "$D/$(cat "$1")"; else echo "$D/openstationd"; fi
}
getprop() {
  case "$1" in
    sys.boot_completed) if [ "$scenario" = early ]; then echo 0; else echo 1; fi ;;
    sys.powerctl) if [ "$scenario" = stopping ]; then echo reboot; fi ;;
  esac
}
sleep() {
  ticks=$((ticks+1))
  case "$scenario" in
    good) echo "boot-B 123 $ticks" > ota_pulse ;;
    stale) echo "boot-A 123 $ticks" > ota_pulse ;;
    changing) echo "boot-B 321 $ticks" > ota_pulse ;;
    replaced) echo "boot-A 1.6.80" > ota_trial ;;
  esac
}
"""


def simulate(directory, script, scenario, version="1.6.78", device="max"):
    script = CONTROL + script
    script = script.replace("D=/data/local/openstation", 'D="$PWD"')
    script = script.replace("/proc/sys/kernel/random/boot_id", "mock_boot_id")
    script = script.replace("/proc/", "proc/")
    if os.name == "nt":  # Limit slow Git Bash process creation.
        script = script.replace('"$n" -lt 96', '"$n" -lt 12').replace('"$seen" -lt 36', '"$seen" -lt 10').replace('"$seen" -ge 36', '"$seen" -ge 10')
    assert "/data/local/openstation" not in script
    subprocess.run([BASH, "-c", MOCK + script, "ota-test", version, device],
                   cwd=directory, env=dict(os.environ, scenario=scenario),
                   check=True, timeout=30, capture_output=True)


class TrialTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.write("mock_boot_id", "boot-A\n")
        self.write("firmware_manifest.json", "old manifest")
        self.write("openstationd", '#!/bin/sh\nif [ "$1" = --version ]; then echo "openstationd 1.6.77"; else echo restarted > restarted; fi\n')
        (self.root / "openstationd").chmod(0o755)
        (self.root / "ota_tmp").mkdir()
        self.write("ota_tmp/openstationd", "candidate")
        self.write("ota_apply.sh", "in progress")

    def write(self, name, text):
        (self.root / name).write_bytes(text.encode())

    def process(self, pid, path):
        (self.root / f"proc/{pid}").mkdir(parents=True)
        self.write(f"proc/{pid}/comm", "openstationd\n")
        # Generate the absolute path in the test shell (also works on Git Bash).
        self.write(f"proc/{pid}/exe", path + "\n")

    def stop_one(self, scenario):
        simulate(self.root, 'BIN_TARGET="$PWD/bin/openstationd"\n' + PREPARE + STOP, scenario)

    def test_one_stops_only_the_verified_daemon(self):
        self.process(98, "other/openstationd")
        self.process(123, "bin/openstationd")
        self.stop_one("force")
        self.assertEqual((self.root / "signals").read_text().splitlines(), ["-TERM 123", "-KILL 123"])
        self.assertTrue((self.root / "proc/98/comm").exists())

    def test_refuse_swap_if_previous_instance_is_still_running(self):
        self.process(123, "bin/openstationd")
        self.write("openstationd.ready", "123 1.6.77\n")
        self.write(".daemon_retry", "9999999999\n")
        with self.assertRaises(subprocess.CalledProcessError):
            self.stop_one("stuck")
        self.assertTrue((self.root / "openstationd.ready").exists())
        self.assertTrue((self.root / "ota_apply.failed.sh").exists())
        self.assertFalse((self.root / "ota_trial.tmp").exists())
        self.assertFalse((self.root / ".daemon_retry").exists())

    def test_refuse_swap_if_executable_cannot_be_verified(self):
        self.process(123, "bin/openstationd")
        self.write("proc/123/stat", "123 (openstationd) S 1\n")
        with self.assertRaises(subprocess.CalledProcessError):
            self.stop_one("denied")
        self.assertFalse((self.root / "signals").exists())
        self.assertFalse((self.root / "ota_trial.tmp").exists())

    def test_one_accepts_real_bin_path(self):
        self.stage()
        self.process(123, "bin/openstationd")
        simulate(self.root, GUARD, "good", device="one")
        self.assertFalse((self.root / "ota_trial").exists())
        self.assertFalse((self.root / "restarted").exists())
        self.assertFalse((self.root / "signals").exists())

    def test_one_rollback_preserves_entry_point_and_new_instance(self):
        self.stage()
        (self.root / "bin").mkdir()
        self.write("bin/openstationd", "candidate")
        self.process(123, "bin/openstationd (deleted)")
        self.process(321, "bin/openstationd")
        simulate(self.root, GUARD, "stalled", device="one")
        self.assertEqual((self.root / "signals").read_text().splitlines(), ["-TERM 123"])
        self.assertIn("1.6.77", (self.root / "bin/openstationd").read_text())
        self.assertEqual((self.root / "openstationd").read_text(), "candidate")
        self.assertFalse((self.root / "restarted").exists())

    def stage(self):
        simulate(self.root, PREPARE, "")
        (self.root / "ota_trial.tmp").rename(self.root / "ota_trial")
        self.write("ota_committed", "boot-A 1.6.78\n")
        (self.root / "ota_apply.sh").unlink()
        self.write("openstationd", "candidate")
        self.write("firmware_manifest.json", "new manifest")
        self.write("openstationd.ready", "123 1.6.78\n")
        self.write("ota_pulse", "boot-B 123 1\n")
        self.write("mock_boot_id", "boot-B\n")

    def test_confirm_new_boot(self):
        self.stage()
        simulate(self.root, GUARD, "good")
        self.assertFalse((self.root / "openstationd.prev").exists())
        self.assertFalse((self.root / "ota_trial").exists())
        self.assertEqual((self.root / "openstationd").read_text(), "candidate")

    def test_no_confirmation_in_same_boot_or_during_shutdown(self):
        self.stage()
        self.write("mock_boot_id", "boot-A\n")
        simulate(self.root, GUARD, "good")
        self.write("mock_boot_id", "boot-B\n")
        for mode in ("early", "stopping", "replaced"):
            simulate(self.root, GUARD, mode)
            self.assertTrue((self.root / "ota_trial").exists())
            self.assertTrue((self.root / "openstationd.prev").exists())
            self.assertEqual((self.root / "openstationd").read_text(), "candidate")

    def test_no_swap_without_backup(self):
        (self.root / "openstationd").unlink()
        with self.assertRaises(subprocess.CalledProcessError):
            simulate(self.root, PREPARE, "")
        self.assertFalse((self.root / "ota_trial.tmp").exists())
        self.assertTrue((self.root / "ota_last_error.txt").exists())

    def test_power_loss_during_install_even_if_next_daemon_is_alive(self):
        self.stage()
        (self.root / "ota_committed").unlink()
        self.write("ota_apply.sh", "in progress")
        simulate(self.root, GUARD, "good")
        self.assertTrue((self.root / "ota_apply.failed.sh").exists())
        self.assertTrue((self.root / "restarted").exists())
        self.assertEqual((self.root / "firmware_manifest.json").read_text(), "old manifest")

    def test_rom_fallback_only_for_exact_previous_binary(self):
        self.stage()
        simulate(self.root, GUARD, "good", "1.6.77")
        self.assertTrue((self.root / "ota_trial").exists())
        self.write("openstationd", (self.root / "openstationd.prev").read_text())
        simulate(self.root, GUARD, "good", "1.6.77")
        self.assertFalse((self.root / "ota_trial").exists())
        self.assertFalse((self.root / "restarted").exists())
        self.assertEqual((self.root / "firmware_manifest.json").read_text(), "old manifest")

    def test_stalled_daemon(self):
        self.rollback("stalled")

    def test_previous_boot_pulse(self):
        self.rollback("stale")

    def test_wrong_pid(self):
        self.rollback("changing")

    def rollback(self, scenario):
        self.stage()
        simulate(self.root, GUARD, scenario)
        self.assertTrue((self.root / "restarted").exists())
        self.assertTrue((self.root / "ota_last_error.txt").exists())
        self.assertFalse((self.root / "ota_committed").exists())
        self.assertFalse((self.root / "ota_trial").exists())
        self.assertEqual((self.root / "firmware_manifest.json").read_text(), "old manifest")


if __name__ == "__main__":
    unittest.main()
