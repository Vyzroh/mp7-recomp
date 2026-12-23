"""Run with: python -m unittest discover -s tests

MP7NativeHost startup as a player's program (Phase 4, steps 1-6): the runner's old
flags, game/module lookup from --user-dir, exit codes 2 and 3, config.ini written the
way recomplauncher.json writes it, flags over config.ini, netplay's aspect, exit codes
(1 = usage or could not start, 2 = bad game files, 3 = native code missing) and Logs/host.log. Needs build/mg/MP7NativeHost
(skipped without it). No game files are used: the disc is a fake boot.bin in a temp
folder, and every run ends before the game starts.
"""
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
HOST = REPO_ROOT / "build" / "mg" / ("MP7NativeHost.exe" if os.name == "nt" else "MP7NativeHost")
MANIFEST = REPO_ROOT / "recomplauncher.json"

OLD_RUNNER_FLAGS = ["--allow-interpreter", "--mute", "--no-mic", "--auto-controllers",
                    "--no-mods", "--no-fallback"]


def manifest_config_ini(key: str = "new") -> str:
    """config.ini text as the launcher writes it: "Section/key": value pairs."""
    pairs = json.loads(MANIFEST.read_text(encoding="utf-8"))["config"][0][key]
    sections: dict = {}
    for name, value in pairs.items():
        section, option = name.split("/", 1)
        sections.setdefault(section, []).append(f"{option}={value}")
    return "".join(f"[{section}]\n" + "\n".join(lines) + "\n\n" for section, lines in sections.items())


def fake_disc(root: Path, disc_id: bytes = b"GP7E01", revision: int = 1) -> Path:
    sys_dir = root / "sys"
    sys_dir.mkdir(parents=True, exist_ok=True)
    (sys_dir / "boot.bin").write_bytes(disc_id + bytes([0, revision]) + bytes(0x438))
    return root


@unittest.skipUnless(HOST.is_file(), "MP7NativeHost is not built")
class NativeHostStartupTest(unittest.TestCase):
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

    def test_old_runner_flags_are_accepted(self):
        result = self.run_host(*OLD_RUNNER_FLAGS, "--user-dir", self.user)
        self.assertNotIn("unknown option", result.stderr)
        self.assertEqual(result.returncode, 1)  # no game configured, not a flag error
        self.assertIn("no game configured", result.stderr)

    def test_unknown_flag_still_fails(self):
        result = self.run_host("--no-such-flag")
        self.assertEqual(result.returncode, 1)
        self.assertIn("unknown option --no-such-flag", result.stderr)

    def test_help_prints_the_usage_and_exits_0(self):
        for flag in ("--help", "-h"):
            with self.subTest(flag=flag):
                result = self.run_host(flag)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("usage: MP7NativeHost", result.stdout)
                self.assertNotIn("unknown option", result.stderr)
        for flag in ("--helpme", "-x"):  # still an error, with the usage on stderr
            with self.subTest(flag=flag):
                result = self.run_host(flag)
                self.assertEqual(result.returncode, 1)
                self.assertIn(f"unknown option {flag}", result.stderr)
                self.assertIn("usage: MP7NativeHost", result.stderr)

    def test_netplay_host_port_is_optional(self):
        for extra in ([], ["--netplay-delay", "2"], ["2700"]):
            with self.subTest(extra=extra):
                result = self.run_host("--netplay-host", *extra, "--user-dir", self.user)
                self.assertNotIn("needs a value", result.stderr)
                self.assertNotIn("error:", result.stderr)  # no std::stoi failure
                self.assertNotIn("unknown option", result.stderr)
                self.assertIn("no game configured", result.stderr)  # it got past the flags
                self.assertEqual(result.returncode, 1)

    def test_game_found_from_user_dir_then_module_missing_is_exit_3(self):
        fake_disc(self.user / "Game")
        result = self.run_host("--user-dir", self.user, "--seconds", "1")
        self.assertEqual(result.returncode, 3, result.stderr)
        self.assertIn("native code", result.stderr)

    def test_default_game_txt_is_used(self):
        game = fake_disc(self.root / "elsewhere")
        (self.user / "default-game.txt").write_text(str(game) + "\n", encoding="utf-8")
        result = self.run_host("--user-dir", self.user)
        self.assertEqual(result.returncode, 3, result.stderr)

    def test_overlay_library_missing_is_exit_3(self):
        fake_disc(self.user / "Game")
        modules = self.user / "StaticRecompModules"
        modules.mkdir()
        (modules / "gGP7E01_recomp.dll").write_bytes(b"not a module")
        (modules / "gGP7E01_recomp.so").write_bytes(b"not a module")
        (modules / "gGP7E01_recomp.dylib").write_bytes(b"not a module")
        result = self.run_host("--user-dir", self.user)
        self.assertEqual(result.returncode, 3, result.stderr)
        self.assertIn("overlay library", result.stderr)

    def test_wrong_disc_is_exit_2(self):
        fake_disc(self.user / "Game", disc_id=b"GALE01")
        result = self.run_host("--user-dir", self.user)
        self.assertEqual(result.returncode, 2)
        self.assertIn("unsupported disc: found GALE01 Rev 1; supported Mario Party 7 discs: "
                      "USA (GP7E01) Rev 1, Europe (GP7P01) Rev 0, Japan (GP7J01) Rev 0", result.stderr)

    def test_other_regions_use_their_own_module(self):
        """A USA module isn't used for the European or Japanese disc, and Rev 1 of those isn't known."""
        modules = self.user / "StaticRecompModules"
        modules.mkdir()
        for suffix in ("dll", "so", "dylib"):
            (modules / f"gGP7E01_recomp.{suffix}").write_bytes(b"not a module")
        for disc_id, region in ((b"GP7P01", "Europe"), (b"GP7J01", "Japan")):
            with self.subTest(region):
                fake_disc(self.user / "Game", disc_id=disc_id, revision=0)
                result = self.run_host("--user-dir", self.user)
                self.assertEqual(result.returncode, 3, result.stderr)
                self.assertIn(f"g{disc_id.decode()}_recomp", result.stderr)
                fake_disc(self.user / "Game", disc_id=disc_id, revision=1)
                self.assertEqual(self.run_host("--user-dir", self.user).returncode, 2)

    def test_language_is_checked(self):
        fake_disc(self.user / "Game", disc_id=b"GP7P01", revision=0)
        self.assertEqual(self.run_host("--user-dir", self.user, "--language", "klingon").returncode, 1)
        self.assertEqual(self.run_host("--user-dir", self.user, "--language", "german").returncode, 3)

    def test_rev_0_is_exit_2(self):
        fake_disc(self.user / "Game", revision=0)
        result = self.run_host("--user-dir", self.user)
        self.assertEqual(result.returncode, 2)
        self.assertIn("unsupported disc: found GP7E01 Rev 0; supported", result.stderr)

    def test_folder_without_boot_bin_is_exit_2(self):
        (self.user / "Game").mkdir()
        result = self.run_host("--game", self.user / "Game", "--user-dir", self.user)
        self.assertEqual(result.returncode, 2)
        self.assertIn("invalid game", result.stderr)

    def test_manifest_config_ini_parses(self):
        fake_disc(self.user / "Game")
        for key in ("new", "ensure"):
            with self.subTest(key=key):
                (self.user / "config.ini").write_text(manifest_config_ini(key), encoding="utf-8")
                result = self.run_host("--user-dir", self.user)
                self.assertEqual(result.returncode, 3, result.stderr)  # past config.ini
                self.assertIn("[native] config.ini: backend=Vulkan fullscreen=1 aspect_ratio=auto "
                              "show_fps_in_title=0 netplay_port=2626", result.stdout)

    def test_config_values_are_read(self):
        fake_disc(self.user / "Game")
        text = manifest_config_ini().replace("fullscreen=true", "fullscreen=false") \
            .replace("backend=Vulkan", "backend=D3D12").replace("aspect_ratio=auto", "aspect_ratio=16:9") \
            .replace("show_fps_in_title=false", "show_fps_in_title=true").replace("port=2626", "port=2700")
        (self.user / "config.ini").write_text(text, encoding="utf-8")
        result = self.run_host("--user-dir", self.user)
        self.assertIn("backend=D3D12 fullscreen=0 aspect_ratio=16:9 show_fps_in_title=1 netplay_port=2700",
                      result.stdout)

    def test_graphics_options_map_to_dolphin_settings(self):
        """Every [Video] graphics choice of recomplauncher.json reaches the renderer's settings."""
        fake_disc(self.user / "Game")
        cases = [
            ({}, ["resolution=1280x720 -> GFX_EFB_SCALE=2", "antialiasing=none -> GFX_MSAA=1 GFX_SSAA=0",
                  "anisotropic_filtering=default -> GFX_ENHANCE_MAX_ANISOTROPY=-1",
                  "scaling_filter=default -> GFX_ENHANCE_OUTPUT_RESAMPLING=Default", "vsync=false -> GFX_VSYNC=0",
                  "shader_mode=hybrid -> GFX_SHADER_COMPILATION_MODE=AsynchronousUberShaders"]),
            ({"resolution": "auto", "antialiasing": "ssaa8", "anisotropic_filtering": "16x",
              "scaling_filter": "sharp_bilinear", "vsync": "true", "shader_mode": "async_skip"},
             ["resolution=auto -> GFX_EFB_SCALE=0", "antialiasing=ssaa8 -> GFX_MSAA=8 GFX_SSAA=1",
              "anisotropic_filtering=16x -> GFX_ENHANCE_MAX_ANISOTROPY=4",
              "scaling_filter=sharp_bilinear -> GFX_ENHANCE_OUTPUT_RESAMPLING=SharpBilinear",
              "vsync=true -> GFX_VSYNC=1",
              "shader_mode=async_skip -> GFX_SHADER_COMPILATION_MODE=AsynchronousSkipRendering"]),
            ({"resolution": "5120x2880", "antialiasing": "msaa4", "anisotropic_filtering": "2x",
              "scaling_filter": "area"},
             ["resolution=5120x2880 -> GFX_EFB_SCALE=8", "antialiasing=msaa4 -> GFX_MSAA=4 GFX_SSAA=0",
              "anisotropic_filtering=2x -> GFX_ENHANCE_MAX_ANISOTROPY=1",
              "scaling_filter=area -> GFX_ENHANCE_OUTPUT_RESAMPLING=AreaSampling"]),
            ({"resolution": "640x528", "scaling_filter": "bicubic"},
             ["resolution=640x528 -> GFX_EFB_SCALE=1", "scaling_filter=bicubic -> GFX_ENHANCE_OUTPUT_RESAMPLING=CatmullRom"]),
        ]
        for changes, expected in cases:
            with self.subTest(changes=changes):
                text = manifest_config_ini()
                for key, value in changes.items():
                    default = json.loads(MANIFEST.read_text(encoding="utf-8"))["config"][0]["new"][f"Video/{key}"]
                    text = text.replace(f"{key}={default}\n", f"{key}={value}\n")
                (self.user / "config.ini").write_text(text, encoding="utf-8")
                result = self.run_host("--user-dir", self.user)
                self.assertEqual(result.returncode, 3, result.stderr)  # past config.ini
                for line in expected:
                    self.assertIn(f"[native] video: {line}", result.stdout)
                self.assertNotIn("not supported", result.stdout)

    def test_bad_config_ini_is_exit_1(self):
        fake_disc(self.user / "Game")
        (self.user / "config.ini").write_text("[Video]\nresolution=1280x720\nfullscreen=maybe\n")
        result = self.run_host("--user-dir", self.user)
        self.assertEqual(result.returncode, 1)
        self.assertIn("invalid config.ini", result.stderr)

    def test_host_log_has_command_line_output_and_exit_code(self):
        fake_disc(self.user / "Game")
        result = self.run_host("--user-dir", self.user, "--mute", "--seconds", "1")
        self.assertEqual(result.returncode, 3)
        self.assertIn("native code", result.stderr)  # still reaches the real stderr
        log = (self.user / "Logs" / "host.log").read_text(encoding="utf-8", errors="replace")
        self.assertIn("MP7NativeHost log, ", log)
        self.assertIn("command line: --user-dir", log)
        self.assertIn("--mute --seconds 1", log)
        self.assertIn("is missing; run setup again", log)  # the program's own output
        self.assertTrue(log.rstrip().endswith("host: exit code 3"), log[-200:])

    def test_second_process_on_one_user_folder_gets_its_own_log(self):
        fake_disc(self.user / "Game")
        logs = self.user / "Logs"
        logs.mkdir()
        if os.name == "nt":
            held = open(logs / "host.log", "wb")  # Windows: the host's open is denied while this is open
        else:
            import fcntl  # POSIX: the host takes flock(LOCK_EX | LOCK_NB) on the file
            held = open(logs / "host.log", "wb")
            fcntl.flock(held, fcntl.LOCK_EX)
        with held:
            result = self.run_host("--user-dir", self.user)
        self.assertEqual(result.returncode, 3)
        others = list(logs.glob("host-*.log"))
        self.assertEqual(len(others), 1, others)
        self.assertIn("host: exit code 3", others[0].read_text(encoding="utf-8", errors="replace"))

    def settings(self, *args, config: str = None):
        """The effective-settings lines of a run that stops at exit 3 (no module)."""
        fake_disc(self.user / "Game")
        base = manifest_config_ini()
        if config is not None:
            self.fill_config(config)
        else:
            (self.user / "config.ini").write_text(base, encoding="utf-8")
        result = self.run_host("--user-dir", self.user, *args)
        self.assertEqual(result.returncode, 3, result.stderr)
        return result.stdout

    def fill_config(self, text: str):
        (self.user / "config.ini").write_text(text, encoding="utf-8")

    def test_flags_win_over_config_ini(self):
        text = manifest_config_ini().replace("aspect_ratio=auto", "aspect_ratio=16:9")
        out = self.settings(config=text)
        self.assertIn("[native] aspect: 16:9 (config.ini)", out)
        out = self.settings("--aspect", "4:3", config=text)
        self.assertIn("[native] aspect: 4:3 (--aspect)", out)
        # fullscreen=true and port 2626 in the file; flags override them
        out = self.settings("--no-fullscreen", "--show-fps", "--netplay-port", "2700", config=manifest_config_ini())
        self.assertIn("fullscreen=0 show_fps=1 netplay_port=2700", out)
        out = self.settings(config=manifest_config_ini())
        self.assertIn("fullscreen=1 show_fps=0 netplay_port=2626", out)
        out = self.settings("--window", "--skip-settings", "--video", "D3D12", config=manifest_config_ini())
        self.assertIn("video=D3D12 audio=cubeb", out)
        out = self.settings("--window", "--skip-settings", "--mute", config=manifest_config_ini())
        self.assertIn("audio=none", out)
        out = self.settings("--window", "--skip-settings", config=manifest_config_ini())
        self.assertIn("video=Vulkan audio=cubeb", out)

    def test_netplay_ignores_config_aspect_so_the_handshake_can_not_differ(self):
        for value in ("auto", "4:3", "16:9", "stretch"):
            with self.subTest(config=value):
                text = manifest_config_ini().replace("aspect_ratio=auto", f"aspect_ratio={value}")
                out = self.settings("--netplay-host", config=text)
                self.assertIn("[native] aspect: auto (netplay default)", out)
        # an explicit --aspect still counts (and the handshake compares it)
        out = self.settings("--netplay-join", "127.0.0.1:2626", "--aspect", "16:9")
        self.assertIn("[native] aspect: 16:9 (--aspect)", out)

    def test_usage_errors_are_exit_1_not_2(self):
        fake_disc(self.user / "Game")
        for extra, text in ((["--seconds", "soon"], "error:"), (["--aspect", "5:4"], "--aspect:"),
                            (["--start-players", "x"], "error:")):
            with self.subTest(extra=extra):
                result = self.run_host("--user-dir", self.user, *extra)
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn(text, result.stderr)

    def test_netplay_menu_is_a_known_flag(self):
        # the lobby needs a window, so only the parsing is checked here: an unknown flag
        # would exit 1 with "unknown option" before anything else happens
        result = self.run_host("--netplay-menu", "--netplay-nickname")
        self.assertEqual(result.returncode, 1)
        self.assertIn("--netplay-nickname needs a value", result.stderr)
        self.assertNotIn("unknown option", result.stderr)
        self.assertNotIn("not supported yet", result.stderr)

    def netplay_line(self, *args, config: str = None):
        out = self.settings(*args, config=config)
        return next(line for line in out.splitlines() if line.startswith("[native] netplay:"))

    def config_with(self, **netplay):
        text = manifest_config_ini()
        for key, value in netplay.items():
            text = text.replace(f"{key}=" + {"nickname": "Player", "address": "127.0.0.1", "port": "2626",
                                             "buffer": "auto"}[key], f"{key}={value}")
        return text

    def test_netplay_settings_come_from_config_ini(self):
        text = self.config_with(nickname="Luigi", address="10.0.0.7", port=2700, buffer=4)
        self.assertEqual(self.netplay_line("--netplay-join", config=text),
                         "[native] netplay: join address=10.0.0.7 port=2700 nickname=Luigi delay=4")
        self.assertEqual(self.netplay_line("--netplay-host", config=text),
                         "[native] netplay: host address=10.0.0.7 port=2700 nickname=Luigi delay=4")
        # the manifest's own defaults: buffer auto, nickname Player
        self.assertEqual(self.netplay_line("--netplay-join", config=manifest_config_ini()),
                         "[native] netplay: join address=127.0.0.1 port=2626 nickname=Player delay=auto")

    def test_netplay_flags_win_over_config_ini(self):
        text = self.config_with(nickname="Luigi", address="10.0.0.7", port=2700, buffer=4)
        line = self.netplay_line("--netplay-join", "192.168.1.5:2800", "--netplay-nickname", "Wario",
                                 "--netplay-delay", "6", config=text)
        self.assertEqual(line, "[native] netplay: join address=192.168.1.5 port=2800 nickname=Wario delay=6")
        line = self.netplay_line("--netplay-host", "2900", "--netplay-delay", "auto", config=text)
        self.assertEqual(line, "[native] netplay: host address=10.0.0.7 port=2900 nickname=Luigi delay=auto")

    def test_netplay_buffer_range_is_checked_by_config_ini(self):
        fake_disc(self.user / "Game")
        for value in ("0", "21", "fast"):
            with self.subTest(buffer=value):
                self.fill_config(self.config_with(buffer=value))
                result = self.run_host("--user-dir", self.user, "--netplay-host")
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn("buffer", result.stderr)

    def test_netplay_nickname_is_not_in_the_fingerprint_source(self):
        # the handshake text is built from the description lambda; the nickname must not be in it
        main = (REPO_ROOT / "tools" / "gp7runtime" / "src" / "main.cpp").read_text(encoding="utf-8")
        start = main.index("const auto describe = [&] {")
        lam = main[start:main.index("return text;", start)]
        self.assertNotIn("nickname", lam)
        self.assertNotIn("address", lam)

    def test_netplay_ports_must_be_1_to_65535(self):
        for args in (["--netplay-host", "0"], ["--netplay-host", "70000"], ["--netplay-port", "-1"],
                     ["--netplay-port", "abc"], ["--netplay-join", "127.0.0.1:99999"],
                     ["--netplay-join", "127.0.0.1:0"]):
            with self.subTest(args=args):
                result = self.run_host(*args, "--user-dir", self.user)
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn("the port must be a number from 1 to 65535", result.stderr)
        for args in (["--netplay-host", "65535"], ["--netplay-join", "127.0.0.1:1"]):
            with self.subTest(args=args):
                result = self.run_host(*args, "--user-dir", self.user)
                self.assertNotIn("the port must be", result.stderr)

    def test_empty_module_environment_variable_counts_as_unset(self):
        fake_disc(self.user / "Game")
        modules = self.user / "StaticRecompModules"
        modules.mkdir()
        name = "gGP7E01_recomp" + (".dll" if os.name == "nt" else ".dylib" if sys.platform == "darwin" else ".so")
        (modules / name).write_bytes(b"not a module")
        self.env["STATICRECOMP_MODULE"] = ""
        result = self.run_host("--user-dir", self.user)
        # found the module, then stopped at the missing overlay library (not "module missing")
        self.assertEqual(result.returncode, 3)
        self.assertIn("overlay library", result.stderr)

    def test_module_lookup_uses_the_program_folder_not_the_working_folder(self):
        fake_disc(self.user / "Game")
        elsewhere = self.root / "elsewhere"
        elsewhere.mkdir()
        # Started with a bare argv[0] from another folder, a module next to the program must
        # still be found. A copy of the host in a temp folder with a fake module.
        import shutil
        program = self.root / "program"
        program.mkdir()
        shutil.copy2(HOST, program / HOST.name)
        name = "gGP7E01_recomp" + (".dll" if os.name == "nt" else ".dylib" if sys.platform == "darwin" else ".so")
        (program / name).write_bytes(b"not a module")
        # argv[0] is the bare name, as with a program found through PATH.
        result = subprocess.run([HOST.name, "--user-dir", str(self.user)], executable=str(program / HOST.name),
                                capture_output=True, text=True, timeout=60, env=self.env, cwd=elsewhere)
        self.assertIn("overlay library", result.stderr)  # module found next to the program

    def test_user_static_recomp_modules_beats_program_folder(self):
        """A module compiled into {user}/StaticRecompModules must win over a stale copy next to the program."""
        fake_disc(self.user / "Game")
        import shutil
        program = self.root / "program"
        program.mkdir()
        shutil.copy2(HOST, program / HOST.name)
        suffix = ".dll" if os.name == "nt" else ".dylib" if sys.platform == "darwin" else ".so"
        mod_name = "gGP7E01_recomp" + suffix
        ovl_name = "gGP7E01_overlays_index" + suffix
        (program / mod_name).write_bytes(b"stale module next to exe")
        modules = self.user / "StaticRecompModules"
        modules.mkdir()
        (modules / mod_name).write_bytes(b"fresh module in user dir")
        (modules / ovl_name).write_bytes(b"fresh overlays in user dir")
        result = subprocess.run([str(program / HOST.name), "--user-dir", str(self.user)],
                                capture_output=True, text=True, timeout=60, env=self.env)
        self.assertEqual(result.returncode, 3, result.stderr)
        self.assertIn(str(modules / mod_name), result.stderr)
        self.assertNotIn(str(program / mod_name), result.stderr)


class AchievementsWiringTest(unittest.TestCase):
    """Recomp Achievements in the host (Phase 4 step 10): same calls and memory mapping as
    tools/mp7_run.cpp, nothing without RL_SESSION, not in netplay. Source checks: a real
    session needs the launcher, so the no-session and RL_ACH_TEST runs are in the log."""

    SRC = REPO_ROOT / "tools" / "gp7runtime" / "src"

    def text(self, path: Path) -> str:
        return path.read_text(encoding="utf-8")

    def test_reads_guest_memory_like_the_runner(self):
        runner = self.text(REPO_ROOT / "tools" / "mp7_run.cpp")
        host = self.text(self.SRC / "achievements.cpp")
        for line in ("address & 0x1FFFFFFFu", "phys >= ", "num_bytes > "):
            self.assertIn(line, runner)
            self.assertIn(line, host)
        self.assertIn('rl_ach_init("gc", ReadGuestRam, nullptr)', host)
        self.assertIn('rl_ach_init("gc", ReadGameCubeRam, nullptr)', runner)

    def test_does_nothing_without_a_session(self):
        host = self.text(self.SRC / "achievements.cpp")
        start = host.index("bool Achievements::Start")
        gate = host.index("return false", start)
        self.assertLess(gate, host.index("rl_ach_init", start))
        self.assertIn('getenv("RL_SESSION")', host)

    def test_polled_per_field_and_off_in_netplay(self):
        self.assertIn("m_achievements.Frame()", self.text(self.SRC / "native_host.cpp"))
        main = self.text(self.SRC / "main.cpp")
        # Their conditions are addresses of the USA version.
        self.assertRegex(main, r'const bool usa = std::string_view\(region\.id\) == "GP7E01";')
        self.assertRegex(main, r"if \(usa && !netplay_on\)\s+host\.StartAchievements\(\)")
        self.assertEqual(main.count("host.StartAchievements()"), 1)
        self.assertIn("host.ShutdownAchievements()", main)


class ExitCodeTableTest(unittest.TestCase):
    """exit_codes.hpp against recomplauncher.json, so the two can't drift (no host needed)."""

    SRC = REPO_ROOT / "tools" / "gp7runtime" / "src"
    # name in exit_codes.hpp -> code, for every code the launcher explains.
    LAUNCHER_CODES = {"kExitCouldNotStart": 1, "kExitBadGame": 2, "kExitNativeCodeMissing": 3,
                      "kExitNativeMiss": 4, "kExitStartAtNotReached": 5, "kExitNetUnreachable": 10,
                      "kExitNetMismatch": 12, "kExitNetDesync": 17, "kExitNetConnection": 18}
    HOST_ONLY = {"kExitOk": 0, "kExitAlert": 9}  # no launcher message

    def header_codes(self) -> dict:
        import re
        text = (self.SRC / "exit_codes.hpp").read_text(encoding="utf-8")
        return {m[0]: int(m[1]) for m in re.findall(r"\b(kExit\w+)\s*=\s*(\d+)", text)}

    def test_table_matches_the_manifest(self):
        header = self.header_codes()
        manifest = json.loads(MANIFEST.read_text(encoding="utf-8"))["exit_codes"]
        self.assertEqual(header, {**self.LAUNCHER_CODES, **self.HOST_ONLY})
        for name, code in self.LAUNCHER_CODES.items():
            self.assertIn(str(code), manifest, name)
        for code in self.HOST_ONLY.values():
            if code:
                self.assertNotIn(str(code), manifest)
        # The manifest explains exactly the host's codes: none of the old runner's extra ones.
        self.assertEqual(sorted(manifest, key=int), [str(c) for c in sorted(self.LAUNCHER_CODES.values())])
        # the native-miss message is the one about reporting the native-miss file
        self.assertIn("native-miss", manifest["4"])

    def test_alert_exits_0_in_a_window(self):
        # A player's session (--window) never ends in an error just for an alert; 9 is headless only.
        import re
        main = (self.SRC / "main.cpp").read_text(encoding="utf-8")
        self.assertRegex(main, r"if \(s_alerted && result == 0\) \{\s+if \(windowed\) \{[^}]*return gp7::kExitOk;")

    def test_host_sources_use_the_names_not_numbers(self):
        import re
        for name in ("main.cpp", "core.cpp", "native_host.cpp", "netplay.cpp"):
            text = (self.SRC / name).read_text(encoding="utf-8")
            self.assertNotRegex(text, r"\b(result|code|\*exit_code|m_exit)\s*=\s*[1-9]\d*;", name)
            if name != "native_host.cpp":  # (its returns are not exit codes)
                self.assertNotRegex(text, r"\breturn\s+[1-9]\d*;", name)
        netplay = (self.SRC / "netplay.hpp").read_text(encoding="utf-8")
        for m in re.findall(r"constexpr int k\w+ = (.+?);", netplay):
            self.assertTrue(m.startswith("kExit"), m)


class ManifestStartsTheNativeHostTest(unittest.TestCase):
    """recomplauncher.json starts MP7NativeHost the way main.cpp's lookup mode expects."""

    def setUp(self):
        self.manifest = json.loads(MANIFEST.read_text(encoding="utf-8"))

    def test_start_program_and_args(self):
        start = self.manifest["start"]
        self.assertEqual(start["program"], ["MP7NativeHost.exe", "MP7NativeHost"])
        self.assertEqual(
            start["args"],
            ["--game", "{data}/Game", "--user-dir", "{data}", "--save-dir", "{data}", "--window", "--skip-settings"],
        )
        # no --module: the host finds both libraries in {data}/StaticRecompModules (exit 3 if missing)
        self.assertNotIn("--module", start["args"])
        self.assertNotIn("--allow-interpreter", start["args"])

    def test_every_setting_arg_is_a_host_flag(self):
        main = (REPO_ROOT / "tools" / "gp7runtime" / "src" / "main.cpp").read_text(encoding="utf-8")
        args = set(self.manifest["start"]["args"])
        for setting in self.manifest["settings"]:
            for choice in setting.get("choices", []):
                args.update(choice.get("args", []))
        for arg in sorted(a for a in args if a.startswith("--")):
            self.assertIn(f'arg == "{arg}"', main, arg)

    def test_prepare_done_needs_both_libraries(self):
        self.assertIn("{data}/StaticRecompModules/module.ok", self.manifest["prepare"]["done"])

    def test_netplay_help_says_tcp(self):
        play_mode = next(s for s in self.manifest["settings"] if s["id"] == "play_mode")
        self.assertIn("TCP", play_mode["help"])
        self.assertNotIn("UDP", play_mode["help"])

    def test_auto_show_settings_skips_automated_runs(self):
        import re
        main = (REPO_ROOT / "tools" / "gp7runtime" / "src" / "main.cpp").read_text(encoding="utf-8")
        m = re.search(r"const bool auto_show_settings\s*=\s*([^;]+);", main)
        self.assertIsNotNone(m)
        expr = m.group(1)
        for guard in ("script.empty()", "start_at.empty()", "!deterministic_flag",
                      "automation.empty()", "!seconds_set", "!headless_set"):
            self.assertIn(guard, expr, guard)


if __name__ == "__main__":
    unittest.main()
