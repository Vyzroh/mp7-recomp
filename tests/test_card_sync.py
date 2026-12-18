"""Run with: python -m unittest discover -s tests

Netplay save sync on MP7NativeHost: the framing of the card messages, the folder
filter and the session copy of tools/gp7runtime/src/card_sync.cpp
(tools/gp7runtime/tests/card_sync_test.cpp, target gp7-card-sync-test). No game
files. Skipped if build/mg/gp7-card-sync-test isn't built
(cmake --build build/mg --target gp7-card-sync-test).
"""
import os
import subprocess
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
TEST = REPO_ROOT / "build" / "mg" / ("gp7-card-sync-test.exe" if os.name == "nt" else "gp7-card-sync-test")


class CardSyncTest(unittest.TestCase):
    @unittest.skipUnless(TEST.is_file(), "gp7-card-sync-test is not built")
    def test_framing_and_session_copy(self):
        result = subprocess.run([str(TEST)], capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("checks OK", result.stdout)


if __name__ == "__main__":
    unittest.main()
