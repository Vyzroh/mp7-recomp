"""Run with: python -m unittest tests/test_player_logs.py

Tests player-facing diagnostic logging in MP7NativeHost:
- Startup [report] header (version, OS, arch, UTC offset, mode, free disk space)
- Crash reports (--test-crash segv|abort|terminate|thread) on stderr and Logs/crash-*.txt/.dmp
- Previous unexpected session detection with crash file name and last 40 lines prefixed with "| "
- Clean exit does not report an unexpected end
- Log rotation keeps host-1.log..host-5.log, 5 newest host-<pid>.log, and 5 newest crash files
- Second instance holding host.log uses host-<pid>.log without rotating host.log
- Home directory redaction (~) in new [report] lines
"""
import os
import re
import subprocess
import tempfile
import time
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
HOST = REPO_ROOT / "build" / "mg" / ("MP7NativeHost.exe" if os.name == "nt" else "MP7NativeHost")


def fake_disc(root: Path, disc_id: bytes = b"GP7E01", revision: int = 1) -> Path:
    sys_dir = root / "sys"
    sys_dir.mkdir(parents=True, exist_ok=True)
    (sys_dir / "boot.bin").write_bytes(disc_id + bytes([0, revision]) + bytes(0x438))
    return root


@unittest.skipUnless(HOST.is_file(), "MP7NativeHost is not built")
class PlayerLogsTest(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.root = Path(self._tmp.name)
        self.user = self.root / "data"
        self.user.mkdir()
        self.env = {k: v for k, v in os.environ.items() if k not in ("STATICRECOMP_MODULE", "RECOMPLAUNCHER")}

    def run_host(self, *args, env=None, timeout=30):
        return subprocess.run(
            [str(HOST), *map(str, args)],
            capture_output=True,
            text=True,
            timeout=timeout,
            env=self.env if env is None else env,
        )

    def test_header_lines_portable_and_recomp_launcher(self):
        fake_disc(self.user / "Game")
        res = self.run_host("--user-dir", self.user, "--mute")
        self.assertEqual(res.returncode, 3, res.stderr)
        out = res.stdout
        self.assertRegex(out, r"\[report\] Mario Party 7 Recompiled .+ \((Windows|Linux|macOS), (x64|arm64|x86)\)")
        self.assertRegex(out, r"\[report\] started: \d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2} [+-]\d{2}:\d{2}")
        self.assertIn("[report] os: ", out)
        self.assertIn("[report] mode: portable", out)
        self.assertRegex(out, r"\[report\] free disk space: \d+\.\d+ GiB")
        self.assertIn("[report] exit: ", res.stderr)

        rl_env = dict(self.env, RECOMPLAUNCHER="1")
        res2 = self.run_host("--user-dir", self.user, "--mute", env=rl_env)
        self.assertIn("[report] mode: RecompLauncher", res2.stdout)

    def test_usage_documents_test_flags(self):
        res = self.run_host("--help")
        self.assertEqual(res.returncode, 0)
        self.assertIn("--test-crash", res.stdout)
        self.assertIn("--test-freeze", res.stdout)
        self.assertIn("for tests", res.stdout)

    def test_crash_modes_write_stderr_and_file(self):
        for kind in ("segv", "abort", "terminate", "thread", "stack"):
            with self.subTest(kind=kind):
                user = self.root / f"crash_{kind}"
                user.mkdir()
                res = self.run_host("--user-dir", user, "--test-crash", kind)
                self.assertNotEqual(res.returncode, 0, f"{kind} should fail with nonzero code")
                self.assertIn("[crash] Mario Party 7 Recompiled ", res.stderr)
                self.assertIn("[crash] backtrace:", res.stderr)
                self.assertIn("[crash] uptime:", res.stderr)
                self.assertIn("+", res.stderr)  # module+offset
                self.assertIn("[crash] last output lines:", res.stderr)
                self.assertIn(f"triggering crash: {kind}", res.stderr)
                if os.name == "nt" and kind == "segv":
                    self.assertIn("[crash] access violation: write at 0x0", res.stderr)
                if os.name == "nt" and kind == "stack":
                    self.assertIn("EXCEPTION_STACK_OVERFLOW", res.stderr)

                logs = user / "Logs"
                txts = list(logs.glob("crash-*.txt"))
                self.assertEqual(len(txts), 1, list(logs.iterdir()))
                text = txts[0].read_text(encoding="utf-8", errors="replace")
                self.assertIn("[crash] backtrace:", text)
                self.assertIn(f"triggering crash: {kind}", text)
                if os.name == "nt":
                    dmps = list(logs.glob("crash-*.dmp"))
                    self.assertEqual(len(dmps), 1, list(logs.iterdir()))
                    self.assertGreater(dmps[0].stat().st_size, 0)

    def test_unicode_user_dir_and_log_file_do_not_throw(self):
        uni_user = self.root / "ユーザー_αβγ"
        uni_logs = uni_user / "Logs"
        uni_logs.mkdir(parents=True)
        (uni_logs / "テスト_ωλ.txt").write_text("stray unicode file\n", encoding="utf-8")
        (uni_logs / "crash-2026-01-01_テスト_α.txt").write_text("stray crash\n", encoding="utf-8")
        fake_disc(uni_user / "Game")
        res = self.run_host("--user-dir", uni_user, "--mute")
        self.assertEqual(res.returncode, 3, res.stderr)
        self.assertIn("[report] Mario Party 7 Recompiled ", res.stdout)
        self.assertIn("[report] free disk space:", res.stdout)
        self.assertTrue((uni_logs / "host.log").is_file())

    def test_precompile_shaders_uses_shaders_log_and_preserves_host_log(self):
        fake_disc(self.user / "Game")
        logs = self.user / "Logs"
        logs.mkdir()
        (logs / "host.log").write_text("previous crashed session line\n", encoding="utf-8")

        pre = self.run_host("--user-dir", self.user, "--precompile-shaders", "--video", "Null")
        # Whether Null precompile succeeds or exits 1, it must use shaders.log and leave host.log intact.
        self.assertTrue((logs / "shaders.log").is_file(), list(logs.iterdir()))
        self.assertFalse((logs / "host-1.log").exists())
        self.assertNotIn("the previous session ended unexpectedly", pre.stdout)

        # The next normal start must STILL see and report the previous unexpected host.log.
        after = self.run_host("--user-dir", self.user, "--mute")
        self.assertEqual(after.returncode, 3, after.stderr)
        self.assertIn("[report] the previous session ended unexpectedly", after.stdout)
        self.assertIn("| previous crashed session line", after.stdout)

    def test_previous_unexpected_session_reported_and_clean_exit_not(self):
        fake_disc(self.user / "Game")
        # Trigger a crash so host.log lacks "host: exit code" and a crash file exists.
        crash_res = self.run_host("--user-dir", self.user, "--test-crash", "segv")
        self.assertNotEqual(crash_res.returncode, 0)
        crash_files = list((self.user / "Logs").glob("crash-*.txt"))
        self.assertEqual(len(crash_files), 1)
        crash_name = crash_files[0].name

        # Next start should report the previous session and name its crash file.
        next_res = self.run_host("--user-dir", self.user, "--mute")
        self.assertEqual(next_res.returncode, 3)
        self.assertIn("[report] the previous session ended unexpectedly", next_res.stdout)
        self.assertIn(f"[report] crash file: {crash_name}", next_res.stdout)
        self.assertTrue(any(line.startswith("| ") for line in next_res.stdout.splitlines()),
                        next_res.stdout)

        # Following start after clean exit 3 must NOT report unexpected end.
        clean_res = self.run_host("--user-dir", self.user, "--mute")
        self.assertEqual(clean_res.returncode, 3)
        self.assertNotIn("the previous session ended unexpectedly", clean_res.stdout)

    def test_log_rotation_keeps_five(self):
        fake_disc(self.user / "Game")
        logs = self.user / "Logs"
        logs.mkdir()
        for i in range(7):
            res = self.run_host("--user-dir", self.user, "--mute")
            self.assertEqual(res.returncode, 3)
        self.assertTrue((logs / "host.log").is_file())
        for i in range(1, 6):
            self.assertTrue((logs / f"host-{i}.log").is_file(), f"missing host-{i}.log")
        self.assertFalse((logs / "host-6.log").exists())

    def test_crash_file_pruning_keeps_five(self):
        logs = self.user / "Logs"
        logs.mkdir()
        for i in range(8):
            txt = logs / f"crash-2026-01-01_00000{i}.txt"
            dmp = logs / f"crash-2026-01-01_00000{i}.dmp"
            txt.write_text(f"crash {i}\n", encoding="utf-8")
            dmp.write_bytes(b"dmp")
            os.utime(txt, (1700000000 + i * 10, 1700000000 + i * 10))
            os.utime(dmp, (1700000000 + i * 10, 1700000000 + i * 10))
        fake_disc(self.user / "Game")
        res = self.run_host("--user-dir", self.user, "--mute")
        self.assertEqual(res.returncode, 3)
        remaining_txts = sorted(p.name for p in logs.glob("crash-*.txt"))
        self.assertEqual(len(remaining_txts), 5, remaining_txts)
        self.assertEqual(remaining_txts[0], "crash-2026-01-01_000003.txt")
        self.assertEqual(remaining_txts[-1], "crash-2026-01-01_000007.txt")

    def test_second_instance_and_pid_log_pruning(self):
        fake_disc(self.user / "Game")
        logs = self.user / "Logs"
        logs.mkdir()
        for i in range(7):
            p = logs / f"host-{10000 + i}.log"
            p.write_text(f"old {i}\n", encoding="utf-8")
            os.utime(p, (1700000000 + i * 10, 1700000000 + i * 10))
        primary = logs / "host.log"
        primary.write_text("primary running without exit code\n", encoding="utf-8")
        if os.name == "nt":
            held = open(primary, "r+b")
        else:
            import fcntl
            held = open(primary, "r+b")
            fcntl.flock(held, fcntl.LOCK_EX)
        with held:
            res = self.run_host("--user-dir", self.user, "--mute")
        self.assertEqual(res.returncode, 3)
        # Primary was NOT rotated and no unexpected-end report was printed by secondary.
        self.assertFalse((logs / "host-1.log").exists())
        self.assertNotIn("the previous session ended unexpectedly", res.stdout)
        pid_logs = [p for p in logs.glob("host-*.log")
                    if p.name not in {f"host-{i}.log" for i in range(1, 6)}]
        self.assertEqual(len(pid_logs), 5, pid_logs)

    def test_home_dir_is_redacted_in_new_report_lines(self):
        home = Path.home()
        if not str(home) or len(str(home)) < 4:
            self.skipTest("no usable home directory")
        # Use a temp dir inside home if possible, otherwise just verify no raw home leaks in [report].
        res = self.run_host("--user-dir", self.user, "--mute")
        for line in res.stdout.splitlines():
            if line.startswith("[report]"):
                self.assertNotIn(str(home), line)
                self.assertNotIn(str(home).replace("\\", "/"), line)


if __name__ == "__main__":
    unittest.main()
