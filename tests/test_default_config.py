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
MAIN_CPP = REPO_ROOT / "tools" / "gp7runtime" / "src" / "main.cpp"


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
        src = MAIN_CPP.read_text(encoding="utf-8")
        body = re.search(r"kDefaultConfigIni =(.*?);", src, re.S).group(1)
        text = "".join(re.findall(r'"((?:[^"\\]|\\.)*)"', body)).replace("\\n", "\n")
        self.assertEqual(parse_ini(text), ensure())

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


if __name__ == "__main__":
    unittest.main()
