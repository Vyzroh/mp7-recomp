"""The stamps netplay compares must be the same in a Windows (CRLF) and a Linux/macOS (LF) release."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SOURCES = {
    "DolRecomp/src/app/pipeline.c": 'int a[2] = {1, 2};\nconst char *s = "x;\\n[y]";\n',
    "GXRuntime/include/core/cpu.h": "#pragma once\n// a \\\n// b\n",
    "GXRuntime/src/core/float.c": "\nint f(void) { return 0; }",
}


class ReleaseStampsTest(unittest.TestCase):
    def generator_hash(self, files: dict[str, bytes]) -> str:
        with tempfile.TemporaryDirectory() as folder:
            for name, data in files.items():
                path = Path(folder, "dolphin", name)
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(data)
            out = Path(folder, "hash.h")
            subprocess.run(["cmake", f"-DDOLPHIN_DIR={(Path(folder) / 'dolphin').as_posix()}",
                            f"-DOUTPUT={out.as_posix()}", "-P", str(ROOT / "tools/generator_hash.cmake")], check=True)
            return out.read_text()

    @unittest.skipUnless(shutil.which("cmake"), "needs cmake")
    def test_generator_hash_ignores_line_endings_only(self):
        lf = {name: text.encode() for name, text in SOURCES.items()}
        crlf = {name: data.replace(b"\n", b"\r\n") for name, data in lf.items()}
        changed = {**lf, "GXRuntime/src/core/float.c": b"\nint f(void) { return 1; }"}
        self.assertEqual(self.generator_hash(lf), self.generator_hash(crlf))
        self.assertNotEqual(self.generator_hash(lf), self.generator_hash(changed))

    def test_text_inputs_are_hashed_as_text(self):
        prepare = (ROOT / "tools/mp7_prepare.cpp").read_text(encoding="utf-8")
        self.assertNotRegex(prepare, r"Sha1OfFile\(kit\.")
        self.assertEqual(prepare.count("Sha1OfTextFile(kit."), 3)


if __name__ == "__main__":
    unittest.main()
