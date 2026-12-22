"""Run with: python -m unittest discover -s tests

Player Gecko / Action Replay codes on MP7NativeHost (Phase 4 step 16): the parser
and the engine of tools/gp7runtime/src/cheats.cpp on a fake RAM
(tools/gp7runtime/tests/cheats_test.cpp, target gp7-cheats-test), and the
manifest's Mods action, which is gone because the host doesn't load .mgm mods.
The C++ part is skipped if build/mg/gp7-cheats-test isn't built
(cmake --build build/mg --target gp7-cheats-test). All codes are made up.
"""
import json
import os
import subprocess
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
TEST = REPO_ROOT / "build" / "mg" / ("gp7-cheats-test.exe" if os.name == "nt" else "gp7-cheats-test")
MANIFEST = REPO_ROOT / "recomplauncher.json"


class CheatEngineTest(unittest.TestCase):
    @unittest.skipUnless(TEST.is_file(), "gp7-cheats-test is not built")
    def test_engine_on_fake_ram(self):
        result = subprocess.run([str(TEST)], capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("checks OK", result.stdout)

    def test_manifest_has_no_mods_action(self):
        manifest = json.loads(MANIFEST.read_text(encoding="utf-8"))
        self.assertNotIn("mods", [action.get("id") for action in manifest.get("actions", [])])
        self.assertNotIn("mods", manifest.get("folders", {}))


if __name__ == "__main__":
    unittest.main()
