"""Unit tests for Part B: compile_mode UI, fake builder protocol, netplay missing-pack gate,
and on-demand pack failure / builder-death handling.

Run with: python -m unittest tests/test_compile_ui.py
"""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
SUFFIX = ".exe" if os.name == "nt" else ""
LIB_EXT = ".dll" if os.name == "nt" else (".dylib" if sys.platform == "darwin" else ".so")
BUILD = REPO_ROOT / "build" / "mg"
HOST = BUILD / f"MP7NativeHost{SUFFIX}"
SETTINGS_TEST = BUILD / f"gp7-settings-config-test{SUFFIX}"
FAKE_BUILDER = REPO_ROOT / "tests" / "fake_pack_builder.py"
FULL_USA = REPO_ROOT / "work" / "split" / "full-usa"
GAME = REPO_ROOT / "work" / "game"


def make_env(**extra: str) -> dict:
    env = dict(os.environ)
    env["MP7_PREPARE_EXE"] = str(FAKE_BUILDER)
    env.update(extra)
    return env


class FakeBuilderProtocolTest(unittest.TestCase):
    def test_pack_status_output(self):
        proc = subprocess.run(
            [sys.executable, str(FAKE_BUILDER), "--data", ".", "--pack-status"],
            capture_output=True, text=True, timeout=15,
            env=make_env(FAKE_PACK_READY="59", FAKE_PACK_TOTAL="129",
                         FAKE_PACK_ETA_FULL="720", FAKE_PACK_ETA_BG="2700",
                         FAKE_PACK_ETA_MINI="10"),
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("ready 59", proc.stdout)
        self.assertIn("total 129", proc.stdout)
        self.assertIn("eta_full 720", proc.stdout)
        self.assertIn("eta_background 2700", proc.stdout)
        self.assertIn("eta_median_minigame 10", proc.stdout)

    @unittest.skipUnless(SETTINGS_TEST.is_file(), "needs gp7-settings-config-test")
    def test_cpp_settings_and_pack_status_unit_tests(self):
        proc = subprocess.run([str(SETTINGS_TEST)], capture_output=True, text=True, timeout=30)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertIn("PASS: settings_config_test", proc.stdout)


@unittest.skipUnless(
    HOST.is_file() and (FULL_USA / "StaticRecompModules" / f"gGP7E01_overlays_index{LIB_EXT}").is_file()
    and (GAME / "sys" / "main.dol").is_file(),
    "needs MP7NativeHost, work/game, and work/split/full-usa",
)
class HostPackBehaviorTest(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="mp7-compile-ui-test-"))
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)
        self.data = self.tmp / "data"
        (self.data / "Game" / "sys").mkdir(parents=True)
        for name in ("boot.bin", "main.dol"):
            shutil.copy2(GAME / "sys" / name, self.data / "Game" / "sys" / name)
        mod_dst = self.data / "StaticRecompModules"
        mod_dst.mkdir(parents=True)
        src_mod = FULL_USA / "StaticRecompModules"
        for name in (f"gGP7E01_recomp{LIB_EXT}", f"gGP7E01_overlays_index{LIB_EXT}",
                     "gGP7E01_overlays_index.version"):
            if (src_mod / name).is_file():
                shutil.copy2(src_mod / name, mod_dst / name)
        self.packs_dst = mod_dst / "gGP7E01_packs"
        self.packs_dst.mkdir(parents=True)
        # Copy only menu packs (leave m701 missing so EnsurePack triggers on --start-at m701).
        for p in (src_mod / "gGP7E01_packs").iterdir():
            if not p.name.lower().startswith("m701"):
                shutil.copy2(p, self.packs_dst / p.name)

    def test_headless_netplay_refuses_missing_packs(self):
        proc = subprocess.run(
            [str(HOST), "--game", str(GAME), "--user-dir", str(self.data),
             "--video", "Null", "--mute", "--no-mic", "--netplay-host", "26999"],
            capture_output=True, text=True, timeout=30,
            env=make_env(FAKE_PACK_READY="59", FAKE_PACK_TOTAL="129"),
        )
        self.assertEqual(proc.returncode, 3, proc.stdout + proc.stderr)
        combined = proc.stdout + proc.stderr
        self.assertIn("parts are still missing", combined)

    def test_failed_pack_exits_cleanly_with_native_miss(self):
        proc = subprocess.run(
            [str(HOST), "--game", str(GAME), "--user-dir", str(self.data),
             "--video", "Null", "--mute", "--no-mic",
             "--seconds", "60", "--start-at", "m701", "--start-players", "0"],
            capture_output=True, text=True, timeout=60,
            env=make_env(FAKE_PACK_MODE="fail_need", FAKE_PACK_NEED_DELAY_MS="150"),
        )
        self.assertEqual(proc.returncode, 4, proc.stdout + proc.stderr)
        self.assertIn("failed to build", proc.stderr)

    def test_dying_builder_exits_cleanly_with_native_miss(self):
        proc = subprocess.run(
            [str(HOST), "--game", str(GAME), "--user-dir", str(self.data),
             "--video", "Null", "--mute", "--no-mic",
             "--seconds", "60", "--start-at", "m701", "--start-players", "0"],
            capture_output=True, text=True, timeout=60,
            env=make_env(FAKE_PACK_MODE="die_need", FAKE_PACK_NEED_DELAY_MS="150"),
        )
        self.assertEqual(proc.returncode, 4, proc.stdout + proc.stderr)


if __name__ == "__main__":
    unittest.main()
