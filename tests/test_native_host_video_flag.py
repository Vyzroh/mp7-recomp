"""Test the --video flag functionality in MP7NativeHost.

Tests that the --video flag correctly processes different backend names
and produces the expected settings output or exits with error code 1.
"""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

try:
    from test_native_host_startup import HOST, fake_disc, manifest_config_ini
except ImportError:  # run as tests.test_native_host_video_flag
    from tests.test_native_host_startup import HOST, fake_disc, manifest_config_ini

# With a fake disc and no module, the host gets past the flags and the settings line,
# then stops with exit code 3 (native code missing): enough to see the matched name.
NO_MODULE = 3


@unittest.skipUnless(HOST.is_file(), "MP7NativeHost is not built")
class NativeHostVideoFlagTest(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.root = Path(self._tmp.name)
        self.user = self.root / "data"
        self.user.mkdir()
        if any(HOST.parent.glob("gGP7E01_recomp.*")):
            self.skipTest("a module next to the program would be found first")
        self.env = {k: v for k, v in os.environ.items() if k != "STATICRECOMP_MODULE"}

    def run_host(self, *args):
        return subprocess.run([str(HOST), *map(str, args)], capture_output=True, text=True,
                              timeout=60, env=self.env)

    def test_video_flag_vulkan(self):
        """Test --video vulkan produces video=Vulkan in settings line."""
        fake_disc(self.user / "Game")
        base = manifest_config_ini()
        (self.user / "config.ini").write_text(base, encoding="utf-8")
        result = self.run_host("--user-dir", self.user, "--video", "vulkan")
        self.assertEqual(result.returncode, NO_MODULE, result.stderr)
        self.assertIn("[native] settings: video=Vulkan ", result.stdout)

    def test_video_flag_d3d11(self):
        """Test --video d3d11 produces video=D3D in settings line."""
        fake_disc(self.user / "Game")
        base = manifest_config_ini()
        (self.user / "config.ini").write_text(base, encoding="utf-8")
        result = self.run_host("--user-dir", self.user, "--video", "d3d11")
        self.assertEqual(result.returncode, NO_MODULE, result.stderr)
        self.assertIn("[native] settings: video=D3D ", result.stdout)

    def test_video_flag_null(self):
        """Test --video NULL produces video=Null in settings line."""
        fake_disc(self.user / "Game")
        base = manifest_config_ini()
        (self.user / "config.ini").write_text(base, encoding="utf-8")
        result = self.run_host("--user-dir", self.user, "--video", "NULL")
        self.assertEqual(result.returncode, NO_MODULE, result.stderr)
        self.assertIn("[native] settings: video=Null ", result.stdout)

    def test_video_flag_bogus_exits_with_code_1(self):
        """Test --video bogus exits with code 1 and shows error message."""
        fake_disc(self.user / "Game")
        result = self.run_host("--user-dir", self.user, "--video", "bogus")
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("not bogus", result.stderr)