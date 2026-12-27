"""Exercise the actual HA resolver and startup snippets without Android or a network."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest


SOURCE = (Path(__file__).parents[1] / "src/net/local_home_assistant.cpp").read_text(encoding="utf-8")
OPTIONS = "options timeout:2 attempts:2"
WIFI = "wlan0 00000000 0101A8C0 0003 0 0 20 00000000\n"
ETH = "eth0 00000000 0100000A 0003 0 0 5 00000000\n"
SHELL = os.environ.get("OPENSTATION_TEST_BASH", str(Path(os.environ["ProgramFiles"]) /
                       "Git/bin/bash.exe") if os.name == "nt" else "/bin/sh")


def build_probe(root):
    start = SOURCE.index("template<class Property>\nstd::string ha_resolver")
    end = SOURCE.index("std::string ha_dns_environment()", start)
    probe = """
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "Ws2_32.lib")
#else
#include <arpa/inet.h>
#endif
#include <algorithm>
#include <climits>
#include <iostream>
#include <map>
#include <sstream>
#include <vector>
""" + SOURCE[start:end] + """
int main(int argc, char **argv) {
    std::map<std::string,std::string> props;
    for (int i=1; i+1<argc; i+=2) props[argv[i]]=argv[i+1];
    std::cout << ha_resolver(std::cin, [&](const std::string& key) { return props[key]; });
}
"""
    (root / "probe.cpp").write_text(probe, encoding="utf-8")
    if os.name == "nt":
        setup = ""
        if not shutil.which("cl"):
            vs = Path(os.environ["ProgramFiles"]) / "Microsoft Visual Studio"
            setup = f'call "{next(vs.glob("*/*/VC/Auxiliary/Build/vcvars64.bat"))}" >nul && '
        subprocess.run(setup + "cl /nologo /EHsc /std:c++17 /utf-8 probe.cpp",
                       cwd=root, shell=True, check=True)
        return root / "probe.exe"
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "probe.cpp", "-o", "probe"],
                   cwd=root, check=True)
    return root / "probe"


class ResolverTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.probe = build_probe(Path(tmp.name))

    def check_dns(self, expected, routes="", props=None):
        args = [v for pair in (props or {}).items() for v in pair]
        result = subprocess.run([self.probe, *args], input=routes, capture_output=True,
                                text=True, check=True)
        self.assertEqual(result.stdout, "".join("nameserver " + ip + "\n" for ip in expected) + OPTIONS)

    def test_active_interface_wins(self):
        props = {"dhcp.wlan0.dns1": "192.168.1.9", "dhcp.eth0.dns1": "10.0.0.8",
                 "dhcp.eth0.dns2": "1.1.1.1", "net.dns1": "8.8.8.8", "net.dns2": "10.22.0.1"}
        self.check_dns(["10.0.0.8"], WIFI + ETH, props)
        self.check_dns(["192.168.1.9"], WIFI, props)

    def test_private_dns_excludes_public_even_without_default_route(self):
        self.check_dns(["192.168.0.1"], props={"net.dns1": "fe80::1%wlan0",
                        "net.dns2": "1.1.1.1", "net.dns3": "8.8.8.8", "net.dns4": "192.168.0.1"})
        self.check_dns(["fd01::1", "172.20.1.1"], props={"net.dns1": "fd01::1",
                        "net.dns2": "fd01:0::1", "net.dns3": "172.20.1.1", "net.dns4": "2001:4860::1"})

    def test_public_dns_must_be_explicit_and_limited(self):
        self.check_dns(["1.1.1.1", "8.8.8.8", "2001:4860::1"], WIFI,
                       {"net.dns1": "1.1.1.1", "net.dns2": "8.8.8.8",
                        "net.dns3": "2001:4860::1", "net.dns4": "9.9.9.9"})

    def test_router_only_as_last_resort(self):
        self.check_dns(["192.168.1.1"], WIFI, {"net.dns1": "::1", "net.dns2": "127.0.0.1",
                       "net.dns3": "192.168.1.3\nnameserver 8.8.8.8", "net.dns4": "fe80::1"})
        self.check_dns([], WIFI.replace("0101A8C0", "08080808"))
        self.check_dns([], WIFI.replace("0003", "0000"))
        self.check_dns([])


def script(name):
    raw = re.search(r'constexpr char ' + name + r'\[\] = R"SH\((.*?)\)SH"', SOURCE, re.S)[1]
    return raw.replace("cd /data/local/tmp/openstation-home-assistant", "test -e .sandbox").replace(
        "/proc/self/oom_score_adj", "oom_score_adj").replace("/system/bin/nice -n 10", "").replace(
        "/system/bin/sleep 1", ":")


class HaShellTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        (self.root / ".sandbox").touch()
        self.resolv = self.root / "work/resolv.conf"

    def launch(self, dns, startup=False, success=True):
        cmd = "PATH=/usr/bin:/bin\n" + script("kHaDns") + (script("kRun") if startup else "")
        self.assertNotRegex(cmd, r"/data/|/system/|/proc/self/|\bcd\s")
        result = subprocess.run([SHELL, "-c", cmd], cwd=self.root, timeout=10,
                                env={**os.environ, "HA_DNS": dns}, text=True, capture_output=True)
        self.assertEqual(result.returncode == 0, success, result.stderr)

    def test_proot_binds_restart_and_live_refresh(self):
        proot = self.root / "runtime/proot"
        proot.parent.mkdir()
        proot.write_bytes(b"""#!/bin/sh
set -eu
test -z "${HA_DNS+set}"
test "$PROOT_TMP_DIR" = "$PWD/work"
test "$PROOT_LOADER" = "$PWD/runtime/loader"
test -f work/hosts && test -s work/resolv.conf || exit 1
echo "$*" >> calls
if [ ! -e restarted ]; then touch restarted; exit 100; fi
""")
        proot.chmod(0o755)
        initial = "nameserver 10.1.1.1\n" + OPTIONS
        self.launch(initial, startup=True)
        calls = (self.root / "calls").read_text().splitlines()
        self.assertEqual(len(calls), 2)
        for args in calls:
            self.assertIn("work/resolv.conf:/etc/resolv.conf", args)
            self.assertIn("work/hosts:/etc/hosts", args)
            self.assertIn("-m homeassistant --config /config --skip-pip", args)
        self.assertEqual(self.resolv.read_text(), initial + "\n")
        os.utime(self.resolv, (1000000000, 1000000000))
        self.launch(initial)
        self.assertEqual(self.resolv.stat().st_mtime, 1000000000)
        changed = "nameserver 192.168.0.1\n" + OPTIONS
        self.launch(changed)
        self.assertEqual(self.resolv.read_text(), changed + "\n")
        self.assertEqual((self.root / "calls").read_text().splitlines(), calls)

    def test_refuse_non_regular_resolver(self):
        self.resolv.mkdir(parents=True)
        self.launch(OPTIONS, success=False)
        self.assertEqual(list(self.resolv.iterdir()), [])

    def test_refuse_symlink(self):
        self.resolv.parent.mkdir()
        target = self.root / "unrelated"
        target.write_bytes(b"untouched")
        try:
            self.resolv.symlink_to(target)
        except OSError as err:
            if os.name == "nt" and err.winerror == 1314:
                self.skipTest("Windows symlink permission required")
            raise
        self.launch(OPTIONS, success=False)
        self.assertEqual(target.read_bytes(), b"untouched")


if __name__ == "__main__":
    unittest.main()
