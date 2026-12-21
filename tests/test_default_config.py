"""Run with: python -m unittest discover -s tests

The config.ini MP7NativeHost writes for a --user-dir without one (portable installs) must
equal recomplauncher.json's config[0].ensure, so the two cannot drift.
"""
import json
import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
HOST = REPO_ROOT / "build" / "mg" / ("MP7NativeHost.exe" if os.name == "nt" else "MP7NativeHost")
SETTINGS_CONFIG_TEST = REPO_ROOT / "build" / "mg" / (
    "gp7-settings-config-test.exe" if os.name == "nt" else "gp7-settings-config-test"
)
MAIN_CPP = REPO_ROOT / "tools" / "gp7runtime" / "src" / "main.cpp"
DEFAULT_CONFIG_HPP = REPO_ROOT / "tools" / "gp7runtime" / "src" / "default_config.hpp"


def parse_ini(text: str) -> dict:
    out, section = {}, None
    for line in text.splitlines():
        line = line.strip()
        if not line:
            continue
        if line.startswith("["):
            section = line[1:-1]
        else:
            key, value = line.split("=", 1)
            out[f"{section}/{key}"] = value
    return out


def ensure() -> dict:
    return json.loads((REPO_ROOT / "recomplauncher.json").read_text(encoding="utf-8"))["config"][0]["ensure"]


class DefaultConfig(unittest.TestCase):
    def test_source_defaults_match_manifest(self):
        src = DEFAULT_CONFIG_HPP.read_text(encoding="utf-8")
        body = re.search(r"kDefaultConfigIni =(.*?);", src, re.S).group(1)
        text = "".join(re.findall(r'"((?:[^"\\]|\\.)*)"', body)).replace("\\n", "\n")
        parsed = parse_ini(text)
        self.assertEqual(parsed, ensure())
        # Verify the settings-screen and audio keys are present with expected defaults.
        self.assertEqual(parsed["Video/frame_rate_cap"], "60")
        self.assertEqual(parsed["Audio/volume"], "100")
        self.assertEqual(parsed["Audio/mute"], "false")
        self.assertEqual(parsed["Audio/microphone"], "true")
        self.assertEqual(parsed["UI/settings_at_start"], "true")
        # main.cpp uses the shared header instead of duplicating kDefaultConfigIni.
        main_src = MAIN_CPP.read_text(encoding="utf-8")
        self.assertIn('#include "default_config.hpp"', main_src)
        self.assertIn("gp7::kDefaultConfigIni", main_src)

    @unittest.skipUnless(SETTINGS_CONFIG_TEST.exists(), "build/mg/gp7-settings-config-test not built")
    def test_settings_config_helper_unit_tests(self):
        proc = subprocess.run([str(SETTINGS_CONFIG_TEST)], capture_output=True, text=True, timeout=30)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertIn("PASS: settings_config_test", proc.stdout)

    @unittest.skipUnless(HOST.exists(), "build/mg/MP7NativeHost not built")
    def test_host_writes_defaults_and_keeps_existing(self):
        with tempfile.TemporaryDirectory() as tmp:
            user = Path(tmp) / "user"
            cmd = [str(HOST), "--user-dir", str(user), "--mute", "--no-mic"]
            subprocess.run(cmd, capture_output=True, timeout=60)
            ini = user / "config.ini"
            self.assertTrue(ini.is_file())
            self.assertEqual(parse_ini(ini.read_text(encoding="utf-8")), ensure())
            ini.write_text("[Video]\nresolution=640x480\n", encoding="utf-8")
            subprocess.run(cmd, capture_output=True, timeout=60)
            self.assertEqual(ini.read_text(encoding="utf-8"), "[Video]\nresolution=640x480\n")

    @unittest.skipUnless(HOST.exists(), "build/mg/MP7NativeHost not built")
    def test_audio_config_keys_and_cli_override(self):
        with tempfile.TemporaryDirectory() as tmp:
            user = Path(tmp) / "user"
            user.mkdir()
            ini = user / "config.ini"
            # With [Audio] mute=true in config.ini, --window without --audio should report audio=none.
            ini.write_text(
                "[Video]\nresolution=1280x720\nbackend=Vulkan\n\n"
                "[Audio]\nvolume=50\nmute=true\nmicrophone=false\n",
                encoding="utf-8",
            )
            proc = subprocess.run(
                [str(HOST), "--user-dir", str(user), "--window", "--skip-settings", "--no-mic"],
                capture_output=True,
                text=True,
                timeout=60,
            )
            self.assertIn("audio=none", proc.stdout + proc.stderr)
            # CLI --audio cubeb overrides config.ini mute=true.
            proc2 = subprocess.run(
                [str(HOST), "--user-dir", str(user), "--window", "--skip-settings", "--audio", "cubeb", "--no-mic"],
                capture_output=True,
                text=True,
                timeout=60,
            )
            self.assertIn("audio=cubeb", proc2.stdout + proc2.stderr)


if __name__ == "__main__":
    unittest.main()
