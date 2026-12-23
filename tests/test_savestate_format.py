"""Run with: python -m unittest discover -s tests

Save-state container format, header compatibility checks, truncation, corruption,
old Dolphin state refusal, and atomic writes in
tools/gp7runtime/src/savestate_format.cpp (target gp7-savestate-test).
No game files; uses temp directories only. Skipped if gp7-savestate-test isn't built.
"""
import os
import subprocess
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
TEST = REPO_ROOT / "build" / "mg" / ("gp7-savestate-test.exe" if os.name == "nt" else "gp7-savestate-test")


class SaveStateFormatTest(unittest.TestCase):
    @unittest.skipUnless(TEST.is_file(), "gp7-savestate-test is not built")
    def test_savestate_format_and_validation(self):
        result = subprocess.run([str(TEST)], capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("checks OK", result.stdout)


if __name__ == "__main__":
    unittest.main()
