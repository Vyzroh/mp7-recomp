"""Run with: python -m unittest discover -s tests

Staging in setup.py: new folder only, replace with backup, user/ untouched.
Everything happens in a temporary folder with fake files; dist/ is never used.
"""
import contextlib
import io
import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path[:0] = [str(REPO_ROOT)]
import setup  # noqa: E402

EXE = ".exe" if os.name == "nt" else ""


def write(path: Path, text: str) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")
    return path


class StagingTest(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.root = Path(self._tmp.name)
        self.mg = self.root / "build_mg"
        for name in ("MP7NativeHost", "MP7RecompPrepare", "dolrecomp"):
            write(self.mg / (name + EXE), "new " + name + ("\0vcruntime140.dll\0" if name == "MP7NativeHost" else ""))
        self.redist = self.root / "redist"
        for name in ("vcruntime140.dll", "msvcp140.dll"):
            write(self.redist / name, "crt " + name)
        patcher = mock.patch.object(setup, "MSVC_REDIST", self.redist)
        patcher.start()
        self.addCleanup(patcher.stop)
        write(self.mg / "Sys" / "GC" / "dsp_coef.bin", "coef")
        write(self.mg / "Sys" / "GameSettings" / "x.ini", "x")
        self.module = write(self.root / "mod" / "gGP7E01_recomp.dll", "module")
        self.overlays = write(self.root / "mod" / "gGP7E01_overlays_index.dll", "index")
        write(self.root / "mod" / "gGP7E01_packs" / "w01dll.dll", "pack")
        self.ini = write(self.root / "GP7E01.ini", "ini")
        self.game = self.root / "game"
        write(self.game / "sys" / "main.dol", "dol")
        self.dist = self.root / "dist"
        self.dist.mkdir()
        patcher = mock.patch.object(setup, "DIST_DIR", self.dist / "MP7Recomp")
        patcher.start()
        self.addCleanup(patcher.stop)

    def stage(self, **kw):
        with contextlib.redirect_stdout(io.StringIO()):
            return setup.stage_portable_dist(self.module, self.game, self.ini, self.overlays,
                                             build_mg=self.mg, today="2026-12-15", **kw)

    def make_install(self):
        install = self.dist / "MP7Recomp"
        write(install / ("MP7RecompRunner" + EXE), "old runner")
        write(install / "gGP7E01_recomp.dll", "old module")
        write(install / "gGP7E01_overlays.dll", "old overlays")
        write(install / "Sys" / "old.txt", "old sys")
        write(install / "default-game.txt", "user/Game\n")
        write(install / "user" / "GC" / "USA" / "Card A" / "save.gci", "SAVE")
        write(install / "user" / "config.ini", "[Video]\nfullscreen=true\n")
        return install

    def user_snapshot(self, install: Path):
        return {p.relative_to(install).as_posix(): (p.read_text(), p.stat().st_mtime_ns)
                for p in sorted((install / "user").rglob("*")) if p.is_file()}

    def test_default_is_new_dated_folder_then_suffixed(self):
        first = self.stage()
        self.assertEqual(first.name, "MP7Recomp-native-2026-12-15")
        self.assertTrue((first / "staged-by.txt").is_file())
        self.assertIn("sha256", (first / "staged-by.txt").read_text())
        self.assertEqual((first / "default-game.txt").read_text().strip(), "user/Game")
        self.assertTrue((first / "user" / "Game" / "sys" / "main.dol").is_file())
        self.assertEqual((first / "gGP7E01_overlays_index.dll").read_text(), "index")
        self.assertEqual((first / "gGP7E01_packs" / "w01dll.dll").read_text(), "pack")
        self.assertTrue((first / "user" / "Cache" / "Shaders").is_dir())
        second = self.stage()
        self.assertEqual(second.name, "MP7Recomp-native-2026-12-15-2")
        self.assertEqual(sorted(p.name for p in self.dist.iterdir() if p.name.startswith(".")), [])

    @unittest.skipUnless(os.name == "nt", "Windows staging")
    def test_stage_has_host_play_bat_and_no_runner(self):
        stage = self.stage()
        self.assertTrue((stage / "MP7NativeHost.exe").is_file())
        self.assertFalse(any(stage.glob("MP7RecompRunner*")))
        self.assertEqual((stage / "vcruntime140.dll").read_text(), "crt vcruntime140.dll")
        bat = (stage / "Play.bat").read_bytes().decode()
        self.assertIn("MP7NativeHost.exe", bat)
        self.assertIn("--window", bat)
        self.assertIn("user\\Game", bat)

    def test_refuses_existing_folder_without_replace(self):
        install = self.make_install()
        before = self.user_snapshot(install)
        with self.assertRaises(setup.StageError):
            self.stage(stage_to=install)
        self.assertEqual((install / "gGP7E01_recomp.dll").read_text(), "old module")
        self.assertEqual(self.user_snapshot(install), before)
        self.assertFalse(any(self.dist.glob("*.bak-*")))

    def test_replace_needs_yes_without_terminal(self):
        install = self.make_install()
        with mock.patch.object(setup.sys, "stdin", io.StringIO("")):
            with self.assertRaises(setup.StageError):
                self.stage(stage_to=install, replace=True)
        self.assertEqual((install / "gGP7E01_recomp.dll").read_text(), "old module")

    def test_replace_answer_no_changes_nothing(self):
        install = self.make_install()
        with self.assertRaises(setup.StageError):
            self.stage(stage_to=install, replace=True, ask=lambda _: "n")
        self.assertEqual((install / "gGP7E01_recomp.dll").read_text(), "old module")
        self.assertFalse(any(self.dist.glob("*.bak-*")))

    def test_replace_with_backup_and_user_untouched(self):
        install = self.make_install()
        before = self.user_snapshot(install)
        self.stage(stage_to=install, replace=True, ask=lambda _: "y")
        self.assertEqual((install / "gGP7E01_recomp.dll").read_text(), "module")
        self.assertEqual((install / ("MP7NativeHost" + EXE)).read_text().split("\0")[0], "new MP7NativeHost")
        self.assertFalse((install / ("MP7RecompRunner" + EXE)).exists())
        self.assertFalse((install / "gGP7E01_overlays.dll").exists())
        self.assertTrue((install / "gGP7E01_packs" / "w01dll.dll").is_file())
        self.assertFalse((install / "Sys" / "old.txt").exists())
        self.assertTrue((install / "Sys" / "GC" / "dsp_coef.bin").is_file())
        self.assertTrue((install / "staged-by.txt").is_file())
        self.assertEqual((install / "default-game.txt").read_text(), "user/Game\n")
        self.assertEqual(self.user_snapshot(install), before)
        backup = self.dist / "MP7Recomp.bak-2026-12-15"
        self.assertEqual((backup / "gGP7E01_recomp.dll").read_text(), "old module")
        self.assertEqual((backup / ("MP7RecompRunner" + EXE)).read_text(), "old runner")
        self.assertEqual((backup / "Sys" / "old.txt").read_text(), "old sys")
        self.assertFalse((backup / "user").exists())
        self.assertFalse(any(p.name.startswith(".") for p in self.dist.iterdir()))

    def test_replace_with_yes_flag_and_second_backup_name(self):
        install = self.make_install()
        self.stage(stage_to=install, replace=True, assume_yes=True)
        self.stage(stage_to=install, replace=True, assume_yes=True)
        self.assertTrue((self.dist / "MP7Recomp.bak-2026-12-15").is_dir())
        self.assertTrue((self.dist / "MP7Recomp.bak-2026-12-15-2").is_dir())
        self.assertEqual((install / "user" / "GC" / "USA" / "Card A" / "save.gci").read_text(), "SAVE")

    def test_failed_stage_leaves_install_and_no_temp(self):
        install = self.make_install()
        (self.mg / ("dolrecomp" + EXE)).unlink()
        with self.assertRaises(RuntimeError):
            self.stage(stage_to=install, replace=True, assume_yes=True)
        self.assertEqual((install / "gGP7E01_recomp.dll").read_text(), "old module")
        self.assertFalse(any(p.name.startswith(".") for p in self.dist.iterdir()))
        self.assertFalse(any(self.dist.glob("*.bak-*")))

    def test_replace_on_missing_folder_is_a_fresh_stage(self):
        target = self.dist / "Fresh"
        self.stage(stage_to=target, replace=True, assume_yes=True)
        self.assertTrue((target / "user" / "Game").is_dir())


if __name__ == "__main__":
    unittest.main()
