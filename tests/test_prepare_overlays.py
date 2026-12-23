"""Run with: python -m unittest discover -s tests

Checks that players' setup makes the same overlay code as tools/build_overlays.py.
The tests that need the extracted game or the built tools are skipped without them.
The comparison needs 2 GB of disk space and about a minute.
"""
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from unittest import mock

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path[:0] = [str(REPO_ROOT / "tools"), str(REPO_ROOT)]
import build_overlays  # noqa: E402
import gecko_patches as gp  # noqa: E402
import package_release  # noqa: E402
import setup  # noqa: E402

GAME = REPO_ROOT / "work" / "game"
TABLE = REPO_ROOT / "config" / "overlay_patches.txt"
INI = REPO_ROOT / "config" / "GameSettings" / "GP7E01.ini"
SUFFIX = ".exe" if os.name == "nt" else ""
PREPARE = REPO_ROOT / "build" / "mg" / f"MP7RecompPrepare{SUFFIX}"
DOLRECOMP = REPO_ROOT / "build" / "mg" / f"dolrecomp{SUFFIX}"
UPDATE = "run: python tools/gecko_patches.py --table config/overlay_patches.txt"

needs_game = unittest.skipUnless((GAME / "files" / "dll").is_dir(), "needs the extracted game")


class PatchTableTest(unittest.TestCase):
    def test_codes_are_current(self):
        codes = gp.parse_ini(INI.read_text(encoding="utf-8"))
        self.assertIn(f"codes {gp.codes_sha1(codes)}\n", TABLE.read_text(encoding="ascii"), UPDATE)

    @needs_game
    def test_table_is_current_and_has_no_original_words(self):
        rels = [gp.Overlay(p) for p in sorted((GAME / "files" / "dll").glob("*.rel"),
                                              key=lambda p: p.name.lower())]
        codes = gp.parse_ini(INI.read_text(encoding="utf-8"))
        result = gp.compile_codes(codes, gp.Dol((GAME / "sys" / "main.dol").read_bytes()), rels)
        self.assertEqual(TABLE.read_text(encoding="ascii"), gp.patch_table(codes, result), UPDATE)
        # A word of the table may only be one that the Gecko code itself contains.
        own = {w for code in codes for _, a, b in code["words"] for w in (a, b)}
        for line in TABLE.read_text(encoding="ascii").splitlines():
            if line.startswith(("write ", "insert ")):
                for word in line.split()[3:]:
                    self.assertIn(int(word, 16), own, line)

    def test_needs_update_after_a_change(self):
        codes = gp.parse_ini("[Gecko]\n$A\n04003100 60000000\n")
        other = gp.parse_ini("[Gecko]\n$A\n04003100 60000001\n")
        same = gp.parse_ini("[Gecko]\n# comment\n$A [someone]\n*note\n04003100 60000000\n")
        self.assertNotEqual(gp.codes_sha1(codes), gp.codes_sha1(other))
        self.assertEqual(gp.codes_sha1(codes), gp.codes_sha1(same))


@needs_game
@unittest.skipUnless(PREPARE.is_file() and DOLRECOMP.is_file(), "needs the built tools")
class SameCodeTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory(prefix="prepare-overlays-")
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        self.install = self.folder / "install"
        sdk = self.install / "recomp-sdk"
        sdk.mkdir(parents=True)
        shutil.copy2(PREPARE, self.install)
        shutil.copy2(DOLRECOMP, self.install)
        shutil.copy2(TABLE, sdk)
        hook_list = REPO_ROOT / "config" / "hle_functions.txt"
        if hook_list.is_file():
            shutil.copy2(hook_list, sdk)

    def prepare(self, game: Path, output: Path) -> subprocess.CompletedProcess:
        return subprocess.run([str(self.install / PREPARE.name), f"--game={game}",
                               "--write-overlay-code", str(output)],
                              capture_output=True, text=True)

    def test_same_files(self):
        class Generated(Exception):
            pass

        python, native = self.folder / "python", self.folder / "native"
        with mock.patch.object(build_overlays, "BUILD_DIR", python), \
                mock.patch.object(build_overlays.setup, "run_in_build_env", side_effect=Generated), \
                mock.patch.object(sys, "argv", ["build_overlays.py", "--all"]), \
                self.assertRaises(Generated):
            build_overlays.main()
        result = self.prepare(GAME, native)
        self.assertEqual(result.returncode, 0, result.stderr)
        for part in ("generated", "patched", "real_mode"):
            expected, actual = ({p.relative_to(root / part): p for p in (root / part).rglob("*")
                                 if p.is_file() and p.name != "stamp.txt"}
                                for root in (python, native))
            self.assertEqual(expected.keys(), actual.keys())
            self.assertTrue(expected)
            different = [str(name) for name, path in expected.items()
                         if path.read_bytes() != actual[name].read_bytes()]
            self.assertEqual(different, [], part)

    def test_other_version_of_the_game(self):
        """One changed byte in a file that gets patched: an error, not a wrong patch."""
        for name, message in (("files/dll/instdll.rel", "instdll.rel isn't the supported version (USA Rev 1)"),
                              ("sys/main.dol", "main.dol isn't the supported version (USA Rev 1)")):
            with self.subTest(name):
                game = self.folder / Path(name).stem
                shutil.copytree(GAME / "files" / "dll", game / "files" / "dll")
                (game / "sys").mkdir()
                for file in ("boot.bin", "main.dol"):  # boot.bin has the game ID and revision
                    shutil.copy2(GAME / "sys" / file, game / "sys")
                data = bytearray((game / name).read_bytes())
                data[-1] ^= 1
                (game / name).write_bytes(data)
                result = self.prepare(game, self.folder / f"out_{game.name}")
                self.assertEqual(result.returncode, 1)
                self.assertIn(message, result.stderr)


class PackageTest(unittest.TestCase):
    def audit(self, *names: str) -> None:
        with redirect_stdout(io.StringIO()):
            package_release.audit_archive_entries(["recomplauncher.json", *names])

    def test_ships_the_native_host_not_the_runner(self):
        self.assertEqual(package_release.PROGRAMS, ("MP7NativeHost", "MP7RecompPrepare", "dolrecomp"))
        manifest = json.loads((REPO_ROOT / "recomplauncher.json").read_text(encoding="utf-8"))
        self.assertIn(manifest["start"]["program"][-1], package_release.PROGRAMS)
        self.assertIn(manifest["prepare"]["program"][-1], package_release.PROGRAMS)

    @unittest.skipUnless(PREPARE.is_file() and DOLRECOMP.is_file(), "needs the built tools")
    def test_ships_every_region(self):
        try:
            names = [arc for _, arc in package_release.collect_release_files()]
        except FileNotFoundError as error:
            self.skipTest(str(error))
        self.assertEqual(len(names), len(set(names)))
        for region in ("GP7P01", "GP7J01"):
            for name in (f"recomp-sdk/regions/{region}_hle_functions.txt",
                         f"recomp-sdk/regions/{region}_overlay_patches.txt",
                         f"Sys/GameSettings/{region}.ini"):
                self.assertIn(name, names)
        self.audit(*names)

    def test_never_writes_into_a_staged_install(self):
        for folder in package_release.PROTECTED_DIRS:
            for target in (folder, folder / "sub"):
                with self.subTest(str(target)), self.assertRaises(RuntimeError):
                    package_release.check_output_folder(target)
        package_release.check_output_folder(REPO_ROOT / "work" / "package-test" / "x")

    def test_named_local_dlls_must_be_shipped(self):
        with tempfile.TemporaryDirectory() as name:
            program = Path(name) / "MP7NativeHost.exe"
            program.write_bytes(b"MZ\x00kernel32.dll\x00SDL3.dll\x00")
            with self.assertRaisesRegex(RuntimeError, "sdl3.dll"):
                package_release.audit_program_libraries([(program, "MP7NativeHost.exe")])
            dll = Path(name) / "SDL3.dll"
            dll.touch()
            package_release.audit_program_libraries([(program, "MP7NativeHost.exe"), (dll, "SDL3.dll")])

    def test_msvc_runtime_is_shipped(self):
        with tempfile.TemporaryDirectory() as name:
            folder = Path(name)
            program = folder / "MP7NativeHost.exe"
            program.write_bytes(b"MZ\0KERNEL32.dll\0VCRUNTIME140.dll\0MSVCP140.dll\0"
                                b"api-ms-win-crt-heap-l1-1-0.dll\0")
            with self.assertRaisesRegex(RuntimeError, "vcruntime140.dll"):
                package_release.audit_program_libraries([(program, "MP7NativeHost.exe")])
            redist = folder / "Microsoft.VC143.CRT"
            redist.mkdir()
            for dll in ("vcruntime140.dll", "vcruntime140_1.dll", "msvcp140.dll", "concrt140.dll"):
                (redist / dll).touch()
            self.assertEqual(package_release.find_msvc_redist(redist), redist)
            with self.assertRaises(FileNotFoundError):
                package_release.find_msvc_redist(folder)
            files = [(program, "MP7NativeHost.exe")]
            runtime = package_release.collect_msvc_runtime(files, redist)
            self.assertEqual([arc for _, arc in runtime], ["msvcp140.dll", "vcruntime140.dll"])
            package_release.audit_program_libraries(files + runtime)

    def test_audit_refuses_game_code(self):
        self.audit("zig/zig", "zig/lib/std/std.zig", "recomp-sdk/overlay_patches.txt")
        for name in ("gGP7E01_overlays.dll", "a/gGP7E01_overlays.so", "gGP7E01_overlays.version", "gGP7E01_overlays_index.dll", "StaticRecompModules/gGP7E01_packs/m701dll.dll",
                     "gGP7E01_recomp.dylib", "gGP7P01_overlays.dll", "gGP7J01_recomp.so", "zig/lib/main.dol", "zig/a.rel", "Game/x"):
            with self.subTest(name), self.assertRaises(RuntimeError):
                self.audit(name)

    def test_zig_folder(self):
        with tempfile.TemporaryDirectory() as name:
            folder = Path(name)
            with self.assertRaises(FileNotFoundError):
                package_release.collect_zig_files(folder)
            program = folder / f"zig{SUFFIX}"
            (folder / "lib" / "std").mkdir(parents=True)
            (folder / "doc").mkdir()
            for file in (program, folder / "lib" / "std" / "std.zig", folder / "doc" / "langref.html"):
                file.touch()
            with self.assertRaisesRegex(FileNotFoundError, "LICENSE"):
                package_release.collect_zig_files(folder)
            for name in package_release.ZIG_LICENSES:
                (folder / name).parent.mkdir(parents=True, exist_ok=True)
                (folder / name).touch()
            for version, works in (("0.14.0\n", True), ("0.15.1\n", False)):
                with mock.patch.object(package_release.subprocess, "run",
                                       return_value=mock.Mock(stdout=version)):
                    if works:
                        names = [arc for _, arc in package_release.collect_zig_files(folder)]
                        self.assertEqual(sorted(names), sorted(
                            [f"zig/{program.name}", "zig/lib/std/std.zig",
                             *("zig/" + name for name in package_release.ZIG_LICENSES),
                             "licenses/zig/zlib-1.3.1-LICENSE.txt",
                             "licenses/zig/zstd-LICENSE.txt"]))
                    else:
                        with self.assertRaises(ValueError):
                            package_release.collect_zig_files(folder)

    def test_programs_stay_runnable_in_tar(self):
        with tempfile.TemporaryDirectory() as name:
            folder = Path(name)
            files = []
            for arc in ("recomplauncher.json", "MP7RecompPrepare", "dolrecomp", "zig/zig", "LICENSE"):
                file = folder / arc.replace("/", "_")
                file.touch(0o644)
                files.append((file, arc))
            with mock.patch.object(package_release, "collect_release_files", return_value=files), \
                    mock.patch.object(package_release, "DIST_DIR", folder / "dist"), \
                    mock.patch.object(package_release.platform, "system", return_value="Linux"), \
                    mock.patch.object(sys, "argv", ["package_release.py", "--version", "1",
                                                    "--no-zig", "--skip-schema"]), \
                    redirect_stdout(io.StringIO()):
                self.assertEqual(package_release.main(), 0)
            archive, = (folder / "dist").iterdir()
            with tarfile.open(archive) as tar:
                modes = {info.name: info.mode & 0o111 for info in tar}
            self.assertEqual(modes["zig/zig"], 0o111)
            self.assertEqual(modes["dolrecomp"], 0o111)
            self.assertEqual(modes["LICENSE"], 0)


class SetupScriptTest(unittest.TestCase):
    """setup.py, without running a compiler and without touching dist/."""
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)

    def test_main_module_gets_the_hook_list(self):
        class Started(Exception):
            pass

        with mock.patch.object(setup, "run_in_build_env", side_effect=Started) as run, \
                mock.patch.object(setup, "BUILD_MOD", self.folder), \
                redirect_stdout(io.StringIO()), self.assertRaises(Started):
            setup.recompile_game(GAME, "clang", 2)
        command = run.call_args[0][0][0]
        self.assertEqual(command[command.index("--hook-list") + 1],
                         str(REPO_ROOT / "config" / "hle_functions.txt"))

    def test_failed_overlays_are_only_a_warning(self):
        native = self.folder / "build" / "overlays" / "native"
        native.mkdir(parents=True)
        library = native / "gGP7E01_overlays_index.dll"
        library.touch()
        (native / "gGP7E01_packs").mkdir()
        for code, expected in ((0, library), (1, None)):
            with mock.patch.object(setup, "REPO_ROOT", self.folder), \
                    mock.patch.object(setup.subprocess, "run",
                                      return_value=mock.Mock(returncode=code)), \
                    redirect_stdout(io.StringIO()) as output:
                self.assertEqual(setup.build_overlays(GAME, 4), expected)
            self.assertEqual("WARNING" in output.getvalue(), code != 0)

    def test_staging_leaves_no_old_library(self):
        build, dist = self.folder / "build", self.folder / "dist"
        (build / "Sys" / "GameSettings").mkdir(parents=True)
        for name in ("MP7NativeHost", "MP7RecompPrepare", "dolrecomp"):
            (build / (name + SUFFIX)).touch()
        redist = self.folder / "redist"
        redist.mkdir()
        (redist / "vcruntime140.dll").touch()
        for name in ("gGP7E01_recomp.dll", "gGP7E01_overlays_index.dll", "gGP7E01_overlays_index.version"):
            (self.folder / name).touch()
        (self.folder / "gGP7E01_packs").mkdir()
        (self.folder / "gGP7E01_packs" / "m701dll.dll").touch()
        overlays = self.folder / "gGP7E01_overlays_index.dll"
        with mock.patch.object(setup, "BUILD_MG", build), \
                mock.patch.object(setup, "MSVC_REDIST", redist), \
                mock.patch.object(setup, "DIST_DIR", dist), redirect_stdout(io.StringIO()):
            for _ in range(2):
                # The second pass replaces the first one's folder.
                setup.stage_portable_dist(self.folder / "gGP7E01_recomp.dll", self.folder, INI, overlays,
                                          stage_to=dist, replace=True, assume_yes=True)
                self.assertTrue((dist / "gGP7E01_recomp.dll").is_file())
                self.assertTrue((dist / "gGP7E01_overlays_index.dll").is_file())
                self.assertTrue((dist / "gGP7E01_overlays_index.version").is_file())
                self.assertTrue((dist / "gGP7E01_packs" / "m701dll.dll").is_file())
            # No overlay library: the host has no JIT, so staging refuses and leaves the folder.
            with self.assertRaises(setup.StageError):
                setup.stage_portable_dist(self.folder / "gGP7E01_recomp.dll", self.folder, INI, None,
                                          stage_to=dist, replace=True, assume_yes=True)
            self.assertTrue((dist / "gGP7E01_overlays_index.dll").is_file())


class ZigHashTest(unittest.TestCase):
    def test_release_and_prepare_agree(self):
        """Both have the official hashes of the same files."""
        source = (REPO_ROOT / "tools" / "mp7_prepare.cpp").read_text(encoding="utf-8")
        known = dict(re.findall(r'"(zig-[a-z0-9_-]+-)"\) \+ kZigVersion;\n'
                                r'\s*const std::string sha256 = "([0-9a-f]{64})"', source))
        self.assertEqual(len(known), 6)
        workflow = (REPO_ROOT / ".github" / "workflows" / "release.yml").read_text(encoding="utf-8")
        used = re.findall(r"zig: (zig-[a-z0-9_-]+-)0\.14\.0\.(?:zip|tar\.xz)\n"
                          r"\s*zig_sha256: ([0-9a-f]{64})\n", workflow)
        self.assertEqual(len(used), 3)  # Windows, Linux, macOS
        for name, sha256 in used:
            self.assertEqual(known[name], sha256)


if __name__ == "__main__":
    unittest.main()
