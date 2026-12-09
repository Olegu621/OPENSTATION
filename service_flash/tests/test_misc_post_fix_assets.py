import hashlib
import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SF = ROOT / "service_flash"
POST_SH = ROOT / "scripts" / "post_fix_misc.sh"
MISC_INC = ROOT / "daemon" / "src" / "hw" / "misc_repair_data.inc"
MISC_HPP = ROOT / "daemon" / "src" / "hw" / "misc_universal.hpp"

PREFIX = b"setenv silent 0;setenv lock 10000000;setenv avb2 1;setenv jtag disable;"


def universal_image(dt=None, rev=None):
    cmd = PREFIX + (f"setenv aml_dt {dt};setenv hw_rev {rev};".encode() if dt else b"") + b"saveenv;"
    img = bytearray(1048576)
    img[:13] = b"uboot-command"
    img[64:64 + len(cmd)] = cmd
    return bytes(img)


class MiscUniversalAssetsTests(unittest.TestCase):
    def test_service_flash_images_are_universal(self):
        expected = {
            "misc_universal.img": universal_image(),
            "misc.img": universal_image("g12a_s905x2_rev35f", 4),
            "misc_00053.img": universal_image("g12a_s905x2_rev376f", 5),
            "misc_0008_ti.img": universal_image("g12a_s905x2_rev3f", 3),
        }
        for name, data in expected.items():
            got = (SF / name).read_bytes()
            self.assertEqual(got, data, name)
            # No hard-coded kernel cmdline / template serial anymore
            self.assertNotIn(b"setenv bootargs", got)
            self.assertNotIn(b"X10PBB0005RM1K", got)

    def test_prefix_matches_daemon_header(self):
        hpp = MISC_HPP.read_text(encoding="utf-8")
        self.assertIn(PREFIX.decode(), hpp)

    def test_post_fix_misc_sh_builds_universal_command(self):
        raw = POST_SH.read_bytes()
        self.assertNotIn(b"\r\n", raw, "post_fix_misc.sh must use LF line endings for mksh")
        text = raw.decode("utf-8")
        self.assertNotIn("B64_", text)
        self.assertIn(PREFIX.decode() + "setenv aml_dt $TARGET_DT;setenv hw_rev $TARGET_REV;saveenv;", text)
        self.assertRegex(text, r'dd if="\$TARGET_IMG" of="\$MISC_DEV" bs=2048 count=1')

    def test_legacy_images_still_identified_by_daemon(self):
        inc = MISC_INC.read_text(encoding="utf-8")
        for name in ("misc.img", "misc_00053.img"):
            sha = hashlib.sha256((SF / "legacy" / name).read_bytes()[:1048576]).hexdigest()
            self.assertIn(sha, inc, name)

    def test_windows_wrapper_and_ps1_exist(self):
        bat = (ROOT / "POST_FIX_MISC.bat").read_text(encoding="utf-8")
        ps1 = (ROOT / "scripts" / "post_fix_misc.ps1").read_text(encoding="utf-8")
        self.assertIn("post_fix_misc.ps1", bat)
        self.assertIn("post_fix_misc.sh", ps1)


if __name__ == "__main__":
    unittest.main()
