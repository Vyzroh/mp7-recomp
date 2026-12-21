"""Test --gpu and --allow-power-throttling of MP7NativeHost: Usage text, parsing, [diag] lines."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

try:
    from test_native_host_startup import HOST, fake_disc, manifest_config_ini
except ImportError:  # run as tests.test_native_host_gpu_flag
    from tests.test_native_host_startup import HOST, fake_disc, manifest_config_ini

# With a fake disc and no module the host gets past the flags and the diagnostics, then
# stops with exit code 3 (native code missing).
NO_MODULE = 3
COULD_NOT_START = 1


@unittest.skipUnless(HOST.is_file(), "MP7NativeHost is not built")
class NativeHostGpuFlagTest(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.root = Path(self._tmp.name)
        self.user = self.root / "data"
        self.user.mkdir()
        if any(HOST.parent.glob("gGP7E01_recomp.*")):
            self.skipTest("a module next to the program would be found first")
        self.env = {k: v for k, v in os.environ.items() if k not in ("STATICRECOMP_MODULE", "MP7_GPU")}
        fake_disc(self.user / "Game")
        (self.user / "config.ini").write_text(manifest_config_ini(), encoding="utf-8")

    def run_host(self, *args, env=None):
        return subprocess.run([str(HOST), *map(str, args)], capture_output=True, text=True,
                              timeout=60, env=env or self.env)

    def test_usage_lists_the_flags(self):
        result = self.run_host("--no-such-flag")
        self.assertEqual(result.returncode, COULD_NOT_START, result.stderr)
        self.assertIn("--gpu <index|name part>", result.stderr)
        self.assertIn("--allow-power-throttling", result.stderr)
        self.assertIn("MP7_GPU", result.stderr)

    def test_gpu_needs_a_value(self):
        result = self.run_host("--user-dir", self.user, "--gpu")
        self.assertEqual(result.returncode, COULD_NOT_START, result.stderr)
        self.assertIn("--gpu needs a value", result.stderr)

    def test_flags_are_parsed(self):
        result = self.run_host("--user-dir", self.user, "--gpu", "radeon", "--allow-power-throttling")
        self.assertEqual(result.returncode, NO_MODULE, result.stderr)
        self.assertNotIn("unknown option", result.stderr)

    def test_env_var_is_accepted(self):
        env = dict(self.env, MP7_GPU="1")
        result = self.run_host("--user-dir", self.user, env=env)
        self.assertEqual(result.returncode, NO_MODULE, result.stderr)

    @unittest.skipUnless(os.name == "nt", "diagnostics are Windows only")
    def test_diag_lines_and_throttling_choice(self):
        result = self.run_host("--user-dir", self.user)
        self.assertEqual(result.returncode, NO_MODULE, result.stderr)
        self.assertIn("[diag] cpu: ", result.stdout)
        self.assertIn("[diag] power scheme: ", result.stdout)
        self.assertIn("[diag] power throttling: ", result.stdout)
        self.assertNotIn("left to Windows", result.stdout)
        result = self.run_host("--user-dir", self.user, "--allow-power-throttling")
        self.assertIn("[diag] power throttling: left to Windows", result.stdout)
