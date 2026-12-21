"""Test --frame-rate-cap of MP7NativeHost: Usage text, parsing and the video log line."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

try:
    from test_native_host_startup import HOST, fake_disc, manifest_config_ini
except ImportError:  # run as tests.test_native_host_frame_rate_cap
    from tests.test_native_host_startup import HOST, fake_disc, manifest_config_ini

# With a fake disc and no module the host gets past the flags and the diagnostics, then
# stops with exit code 3 (native code missing).
NO_MODULE = 3
COULD_NOT_START = 1


@unittest.skipUnless(HOST.is_file(), "MP7NativeHost is not built")
class NativeHostFrameRateCapTest(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.root = Path(self._tmp.name)
        self.user = self.root / "data"
        self.user.mkdir()
        if any(HOST.parent.glob("gGP7E01_recomp.*")):
            self.skipTest("a module next to the program would be found first")
        self.env = {k: v for k, v in os.environ.items() if k != "STATICRECOMP_MODULE"}
        fake_disc(self.user / "Game")
        (self.user / "config.ini").write_text(manifest_config_ini(), encoding="utf-8")

    def run_host(self, *args):
        return subprocess.run([str(HOST), *map(str, args)], capture_output=True, text=True,
                              timeout=60, env=self.env)

    def test_usage_lists_the_flag(self):
        result = self.run_host("--no-such-flag")
        self.assertEqual(result.returncode, COULD_NOT_START, result.stderr)
        self.assertIn("--frame-rate-cap <30|60>", result.stderr)

    def test_flag_needs_a_value(self):
        result = self.run_host("--user-dir", self.user, "--frame-rate-cap")
        self.assertEqual(result.returncode, COULD_NOT_START, result.stderr)
        self.assertIn("--frame-rate-cap needs a value", result.stderr)

    def test_bad_value_is_rejected(self):
        result = self.run_host("--user-dir", self.user, "--frame-rate-cap", "45")
        self.assertEqual(result.returncode, COULD_NOT_START, result.stderr)
        self.assertIn("--frame-rate-cap: 30 or 60", result.stderr)

    def test_flag_wins_over_config(self):
        result = self.run_host("--user-dir", self.user, "--frame-rate-cap", "30")
        self.assertEqual(result.returncode, NO_MODULE, result.stderr)
        self.assertIn("frame_rate_cap=60 -> present cap 60", result.stdout)
        self.assertIn("--frame-rate-cap=30 -> present cap 30", result.stdout)


if __name__ == "__main__":
    unittest.main()
