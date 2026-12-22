"""Run with: python -m unittest discover -s tests

Runs build/mg/gp7-controls-test: the control binding defaults (today's keyboard and gamepad
layout), key/button names, config.ini [Controls] parse/serialise, and the key and gamepad
lookup window_sdl.cpp uses.
"""
import os
import subprocess
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
CONTROLS_TEST = REPO_ROOT / "build" / "mg" / ("gp7-controls-test.exe" if os.name == "nt" else "gp7-controls-test")


class ControlsConfigTest(unittest.TestCase):
    @unittest.skipUnless(CONTROLS_TEST.exists(), "build/mg/gp7-controls-test not built")
    def test_controls_unit_tests(self):
        proc = subprocess.run([str(CONTROLS_TEST)], capture_output=True, text=True, timeout=30)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertIn("PASS: controls_config_test", proc.stdout)


if __name__ == "__main__":
    unittest.main()
