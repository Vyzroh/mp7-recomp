"""Run with: python -m unittest discover -s tests

Save path resolution, copy-only migration, atomic SRAM write-back, and backup
rotation in tools/gp7runtime/src/save_paths.cpp
(tools/gp7runtime/tests/save_paths_test.cpp, target gp7-save-paths-test).
No game files; uses temp directories only. Skipped if build/mg/gp7-save-paths-test
isn't built.
"""
import os
import subprocess
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
TEST = REPO_ROOT / "build" / "mg" / ("gp7-save-paths-test.exe" if os.name == "nt" else "gp7-save-paths-test")


class SavePathsTest(unittest.TestCase):
    @unittest.skipUnless(TEST.is_file(), "gp7-save-paths-test is not built")
    def test_save_paths_migration_and_backups(self):
        result = subprocess.run([str(TEST)], capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("checks OK", result.stdout)


if __name__ == "__main__":
    unittest.main()
