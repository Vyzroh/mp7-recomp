"""Run with: python -m unittest discover -s tests

Checks the runner's and setup's error handling without a full build or a person:
exit codes in recomplauncher.json, strict setup (MP7_STRICT_SETUP=1), the Rev 0
rejection, the runner's Logs/runner.log, and the opt-in netplay key.
Tests that need the built tools or the extracted game are skipped without them.
With MP7_GAME_TESTS=1, one test also starts the game for about 15 seconds.
"""
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path[:0] = [str(REPO_ROOT / "tools"), str(REPO_ROOT)]
import package_release  # noqa: E402

GAME = REPO_ROOT / "work" / "game"
SUFFIX = ".exe" if os.name == "nt" else ""
BUILD = REPO_ROOT / "build" / "mg"
PREPARE = BUILD / f"MP7RecompPrepare{SUFFIX}"
RUNNER = BUILD / f"MP7RecompRunner{SUFFIX}"
MANIFEST = json.loads((REPO_ROOT / "recomplauncher.json").read_text(encoding="utf-8"))

needs_game_sys = unittest.skipUnless((GAME / "sys" / "main.dol").is_file(), "needs the extracted game")


def clean_env(**extra: str) -> dict:
    env = {key: value for key, value in os.environ.items()
           if key not in ("RECOMPLAUNCHER_DATA", "MP7_STRICT_SETUP", "STATICRECOMP_MODULE")}
    env.update(extra)
    return env


def run(command: list, timeout: int = 120, **extra: str) -> subprocess.CompletedProcess:
    return subprocess.run([str(part) for part in command], capture_output=True, text=True,
                          errors="replace", timeout=timeout, env=clean_env(**extra))


class ManifestTest(unittest.TestCase):
    def test_local_schema_check(self):
        package_release.validate_manifest(skip_remote_schema=True)

    def test_every_started_program_exit_code_is_explained(self):
        # The launcher starts MP7NativeHost (the runner is a development tool now), so the
        # host's table counts: every code but 0 and 9 (headless alert) has a message.
        codes = MANIFEST["exit_codes"]
        self.assertEqual(MANIFEST["start"]["program"][0], "MP7NativeHost.exe")
        header = (REPO_ROOT / "tools" / "gp7runtime" / "src" / "exit_codes.hpp").read_text(encoding="utf-8")
        found = {int(n) for n in re.findall(r"\bkExit\w+\s*=\s*(\d+)", header)} - {0, 9}
        self.assertTrue({1, 2, 3, 4, 5, 10, 17} <= found, found)
        for code in found:
            self.assertIn(str(code), codes)
            self.assertTrue(codes[str(code)].strip())

    def test_netplay_overlays_stay_off_by_default(self):
        for block in MANIFEST["config"]:
            for part in ("ensure", "new"):
                self.assertNotIn("Core/netplay_native_overlays", block.get(part, {}))

    def test_setup_exit_codes_are_distinct(self):
        source = (REPO_ROOT / "tools" / "mp7_prepare.cpp").read_text(encoding="utf-8")
        codes = dict(re.findall(r"constexpr int (kExit\w+) = (\d+);", source))
        self.assertEqual(codes, {"kExitNoCompiler": "6", "kExitCompileFailed": "7",
                                 "kExitNoSpace": "8", "kExitAlreadyRunning": "9"})


@needs_game_sys
@unittest.skipUnless(PREPARE.is_file(), "needs build/mg/MP7RecompPrepare")
class StrictSetupTest(unittest.TestCase):
    """Uses a tiny game folder: only sys/boot.bin and sys/main.dol are real."""

    def setUp(self):
        self.folder = Path(tempfile.mkdtemp(prefix="mp7-setup-test-"))
        self.addCleanup(shutil.rmtree, self.folder, ignore_errors=True)
        sys_dir = self.folder / "game" / "sys"
        sys_dir.mkdir(parents=True)
        for name in ("boot.bin", "main.dol"):
            shutil.copy2(GAME / "sys" / name, sys_dir / name)
        (self.folder / "game" / "files").mkdir()
        (self.folder / "game" / "files" / "placeholder.txt").write_text("x")
        self.data = self.folder / "data"

    def prepare(self, program: Path = PREPARE, *args: str, strict: bool = True):
        return run([program, "--data", self.data, f"--game={self.folder / 'game'}", *args],
                   MP7_STRICT_SETUP="1" if strict else "0")

    def setup_log(self) -> str:
        return (self.data / "Logs" / "setup.log").read_text(encoding="utf-8")

    def test_without_strict_mode_nothing_changes(self):
        # MP7_STRICT_SETUP=0 (development only): build/mg has no recomp-sdk, so nothing can be
        # compiled, and the old JIT fallback still writes setup.ok (but never module.ok).
        result = self.prepare(strict=False)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual((self.data / "setup.ok").read_text().strip(), "main=jit overlays=jit")
        self.assertFalse((self.data / "Logs" / "setup.log").exists())
        self.assertFalse((self.data / "StaticRecompModules" / "module.ok").exists())

    def test_strict_is_the_default(self):
        # The launcher sets no MP7_STRICT_SETUP: the native host has no JIT, so missing tools fail.
        result = run([PREPARE, "--data", self.data, f"--game={self.folder / 'game'}"])
        self.assertEqual(result.returncode, 6, result.stderr)
        self.assertFalse((self.data / "setup.ok").exists())
        self.assertFalse((self.data / "StaticRecompModules" / "module.ok").exists())

    def test_missing_tools_is_exit_6(self):
        result = self.prepare()
        self.assertEqual(result.returncode, 6, result.stderr)
        self.assertFalse((self.data / "setup.ok").exists())
        self.assertIn("progress", result.stdout)
        self.assertNotIn("progress 1.000", result.stdout)
        self.assertIn("exit code 6", self.setup_log())

    def test_failed_recompile_is_exit_7(self):
        # A complete-looking toolkit whose recompiler fails at once.
        bin_dir = self.folder / "bin"
        for part in ("module-template", "GXRuntime", "StaticRecomp"):
            (bin_dir / "recomp-sdk" / part).mkdir(parents=True)
        shutil.copy2(PREPARE, bin_dir / PREPARE.name)
        shutil.copy2(PREPARE, bin_dir / f"dolrecomp{SUFFIX}")  # rejects dolrecomp's options
        result = self.prepare(bin_dir / PREPARE.name)
        self.assertEqual(result.returncode, 7, result.stderr)
        self.assertFalse((self.data / "setup.ok").exists())
        self.assertIn("static_recomp_build.log", result.stderr)
        self.assertIn("exit code 7", self.setup_log())

    def test_unwritable_data_folder_is_exit_8(self):
        self.data = self.folder / "a-file"
        self.data.write_text("x")
        self.assertEqual(self.prepare().returncode, 8)

    def test_skip_options_are_refused(self):
        self.assertEqual(self.prepare(PREPARE, "--skip-overlays").returncode, 2)
        self.assertFalse((self.data / "setup.ok").exists())

    def test_wrong_input_is_logged(self):
        result = run([PREPARE, "--data", self.data, f"--game={REPO_ROOT / 'README.md'}"],
                     MP7_STRICT_SETUP="1")
        self.assertEqual(result.returncode, 1)
        self.assertIn("wrong-input game ", result.stdout)
        self.assertIn("wrong input: ", self.setup_log())


@needs_game_sys
@unittest.skipUnless(PREPARE.is_file(), "needs build/mg/MP7RecompPrepare")
class RevisionTest(unittest.TestCase):
    """Only USA Rev 1 is supported for now. Byte 7 of boot.bin is the revision."""

    def setUp(self):
        self.folder = Path(tempfile.mkdtemp(prefix="mp7-rev-test-"))
        self.addCleanup(shutil.rmtree, self.folder, ignore_errors=True)
        self.game = self.folder / "game"
        (self.game / "sys").mkdir(parents=True)
        boot = bytearray((GAME / "sys" / "boot.bin").read_bytes())
        self.assertEqual(boot[7], 1, "the extracted game should be Rev 1")
        boot[7] = 0
        (self.game / "sys" / "boot.bin").write_bytes(bytes(boot))
        shutil.copy2(GAME / "sys" / "main.dol", self.game / "sys" / "main.dol")
        (self.game / "files").mkdir()
        (self.game / "files" / "placeholder.txt").write_text("x")
        self.data = self.folder / "data"

    def test_rev0_folder_is_wrong_input(self):
        for strict in ({}, {"MP7_STRICT_SETUP": "1"}):
            result = run([PREPARE, "--data", self.data, f"--game={self.game}"], **strict)
            self.assertEqual(result.returncode, 1)
            self.assertIn("wrong-input game Expected USA Mario Party 7 (GP7E01) Rev 1, found Rev 0. Supported discs: ",
                          result.stdout)
            self.assertFalse((self.data / "Game").exists())
            self.assertFalse((self.data / "setup.ok").exists())

    def test_installed_rev0_is_rejected_on_update(self):
        # A copy set up by an older release, re-run without --game after an update.
        shutil.copytree(self.game, self.data / "Game")
        result = run([PREPARE, "--data", self.data])
        self.assertEqual(result.returncode, 1)
        self.assertIn("found Rev 0", result.stdout)
        self.assertFalse((self.data / "setup.ok").exists())


@needs_game_sys
@unittest.skipUnless(RUNNER.is_file(), "needs build/mg/MP7RecompRunner")
class RunnerLogTest(unittest.TestCase):
    def setUp(self):
        self.folder = Path(tempfile.mkdtemp(prefix="mp7-runner-test-"))
        self.addCleanup(shutil.rmtree, self.folder, ignore_errors=True)
        self.user = self.folder / "user"
        self.user.mkdir()

    def start(self, *args: str) -> subprocess.CompletedProcess:
        # Stops before any window: the module doesn't exist.
        return run([RUNNER, "--game", GAME, "--user-dir", self.user, "--module",
                    self.folder / "missing.dll", "--no-fallback", "--headless", *args])

    def test_missing_module_is_exit_3_and_logged(self):
        result = self.start()
        self.assertEqual(result.returncode, 3)
        self.assertIn("needs a recompiled module", result.stderr)  # still reaches the console
        log = (self.user / "Logs" / "runner.log").read_text(encoding="utf-8")
        self.assertIn("needs a recompiled module", log)
        self.assertIn("runner: exit code 3", log)
        self.assertEqual(list((self.user / "Logs").glob("native-miss-*.txt")), [])

    def test_netplay_key_is_not_written_by_default(self):
        (self.user / "config.ini").write_text("[Video]\nresolution=1920x1080\n")
        self.assertEqual(self.start("--reset-graphics").returncode, 3)
        self.assertNotIn("netplay_native_overlays", (self.user / "config.ini").read_text())

    @unittest.skipUnless(os.name == "nt", "the file lock test is written for Windows")
    def test_second_instance_gets_its_own_log(self):
        logs = self.user / "Logs"
        logs.mkdir()
        with open(logs / "runner.log", "a", encoding="utf-8") as held:  # another game writes it
            held.write("first game\n")
            held.flush()
            self.assertEqual(self.start().returncode, 3)
        self.assertEqual((logs / "runner.log").read_text(encoding="utf-8"), "first game\n")
        others = list(logs.glob("runner-*.log"))
        self.assertEqual(len(others), 1)
        self.assertIn("runner: exit code 3", others[0].read_text(encoding="utf-8"))

    def test_netplay_key_survives_a_settings_reset(self):
        (self.user / "config.ini").write_text(
            "[Video]\nresolution=1920x1080\n[Core]\nnetplay_native_overlays=true\n")
        self.assertEqual(self.start("--reset-graphics").returncode, 3)
        text = (self.user / "config.ini").read_text()
        self.assertIn("resolution=1280x720", text)
        self.assertIn("netplay_native_overlays=true", text)


@needs_game_sys
@unittest.skipUnless(os.environ.get("MP7_GAME_TESTS") == "1", "set MP7_GAME_TESTS=1 to start the game")
class NativeMissTest(unittest.TestCase):
    """Without the overlay library, the first overlay is a certain miss."""

    def test_miss_writes_a_report(self):
        import play_native
        base = play_native.native_command()
        self.assertTrue(base, "needs the runner and the main module")
        if "--native-overlays" in base:
            index = base.index("--native-overlays")
            base = base[:index] + base[index + 2:]
        folder = Path(tempfile.mkdtemp(prefix="mp7-miss-test-"))
        self.addCleanup(shutil.rmtree, folder, ignore_errors=True)
        user = folder / "user"
        for sub in ("GameSettings", "Config"):
            (user / sub).mkdir(parents=True)
        (user / "config.ini").write_text(
            "[Video]\nresolution=640x528\nfullscreen=false\n[Core]\nnative_overlays=false\n")
        (user / "GameSettings" / "GP7E01.ini").write_text(
            "[Video_Settings]\nWaitForShadersBeforeStarting = False\n")
        (user / "Config" / "Dolphin.ini").write_text("[Interface]\nUsePanicHandlers = False\n")
        (user / "Config" / "GCPadNew.ini").write_text("".join(
            f"[GCPad{n}]\nDevice = DInput/99/None\nMicrophone/Button = \n" for n in range(1, 5)))
        result = run([*base, "--user-dir", user, "--headless", "--audio", "Null", "--no-mic",
                      "--no-fallback"], timeout=180)
        self.assertEqual(result.returncode, 4, result.stderr[-2000:])
        reports = list((user / "Logs").glob("native-miss-*.txt"))
        self.assertEqual(len(reports), 1)
        self.assertRegex(reports[0].read_text(encoding="utf-8"),
                         r"\[staticrecomp\] not native: 0x[0-9A-F]{8}")


if __name__ == "__main__":
    unittest.main()
