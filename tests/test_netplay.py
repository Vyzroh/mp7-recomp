"""Run with: python -m unittest discover -s tests

Netplay of MP7NativeHost without game files: the messages with broken, cut and oversized
input, the lobby (chat, ready, ports, late join, leave), refusals and rude peers, and a
lockstep game of 2 to 4 players on a made-up RAM, all on 127.0.0.1
(tools/gp7runtime/tests/netplay_test.cpp, target gp7-netplay-test). Skipped if
build/mg/gp7-netplay-test isn't built (cmake --build build/mg --target gp7-netplay-test).
"""
import os
import re
import subprocess
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
SUFFIX = ".exe" if os.name == "nt" else ""
TEST = REPO_ROOT / "build" / "mg" / f"gp7-netplay-test{SUFFIX}"
HOST = REPO_ROOT / "build" / "mg" / f"MP7NativeHost{SUFFIX}"
# Each part has its own TCP ports, so they can run side by side.
PARTS = {"protocol": 0, "lobby": 27710, "refusal": 27720, "game": 27740, "faults": 27770}


@unittest.skipUnless(TEST.is_file(), "gp7-netplay-test is not built")
class NetplayTest(unittest.TestCase):
    def test_all_parts(self):
        def run(part):
            return subprocess.run([str(TEST), part, str(PARTS[part])], capture_output=True, text=True,
                                  encoding="utf-8", errors="replace", timeout=90)
        with ThreadPoolExecutor(len(PARTS)) as pool:
            results = dict(zip(PARTS, pool.map(run, PARTS)))
        for part, result in results.items():
            with self.subTest(part=part):
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr[-2000:])
                self.assertRegex(result.stdout, rf"{part}: \d+ checks OK")


@unittest.skipUnless(HOST.is_file(), "MP7NativeHost is not built")
class NetplayFlagsTest(unittest.TestCase):
    def run_host(self, *args):
        return subprocess.run([str(HOST), *args], capture_output=True, text=True, timeout=60)

    def test_numbers_out_of_range_are_refused(self):
        for flag, bad in (("--netplay-players", ("1", "5", "x", "")), ("--netplay-pads", ("0", "5", "-1", "22"))):
            for value in bad:
                with self.subTest(flag=flag, value=value):
                    result = self.run_host("--netplay-host", flag, value)
                    self.assertEqual(result.returncode, 1)
                    self.assertIn(f"{flag}: a number from", result.stderr)

    def test_lobby_needs_a_side(self):
        result = self.run_host("--netplay-lobby")
        self.assertEqual(result.returncode, 1)
        self.assertIn("--netplay-lobby needs --netplay-host or --netplay-join", result.stderr)

    def test_the_guide_names_the_flags(self):
        guide = (REPO_ROOT / "docs" / "NETPLAY.md").read_text(encoding="utf-8")
        main = (REPO_ROOT / "tools" / "gp7runtime" / "src" / "main.cpp").read_text(encoding="utf-8")
        for flag in set(re.findall(r"--netplay-[a-z]+(?:-[a-z]+)*", guide)):
            self.assertIn(f'arg == "{flag}"', main, flag)
        for flag in ("--netplay-players", "--netplay-pads", "--netplay-lobby"):
            self.assertIn(flag, guide)


if __name__ == "__main__":
    unittest.main()
