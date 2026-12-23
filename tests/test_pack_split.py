"""Tests for split per-REL overlay packs: stamp logic, resume after kill,
need ordering, pack-status estimates, lock enforcement, old install cleanup,
and damaged-pack handling.

Run with: python -m unittest tests/test_pack_split.py
Tests that compile real packs use folders under work/split/ and cap at 12 threads.
"""
from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
BUILD = REPO_ROOT / "build" / "mg"
SUFFIX = ".exe" if os.name == "nt" else ""
PREPARE = BUILD / f"MP7RecompPrepare{SUFFIX}"
HOST = BUILD / f"MP7NativeHost{SUFFIX}"
DOLRECOMP = BUILD / f"dolrecomp{SUFFIX}"
GAME = REPO_ROOT / "work" / "game"
DOLPHIN = REPO_ROOT / "lib" / "ModernGekko" / "vendor" / "dolphin"
ZIG_DIR = REPO_ROOT / "build" / "zig-download" / "unpacked" / "zig-windows-x86_64-0.14.0"
LIB_EXT = {"win32": ".dll", "darwin": ".dylib"}.get(sys.platform, ".so")


def _stage_install(install_dir: Path) -> None:
    install_dir.mkdir(parents=True, exist_ok=True)
    for exe in (PREPARE, HOST, DOLRECOMP):
        if exe.is_file():
            shutil.copy2(exe, install_dir / exe.name)
    sdk = install_dir / "recomp-sdk"
    shutil.copytree(DOLPHIN / "module-template", sdk / "module-template", dirs_exist_ok=True)
    shutil.copytree(DOLPHIN / "GXRuntime", sdk / "GXRuntime", dirs_exist_ok=True)
    sr_dst = sdk / "StaticRecomp"
    sr_dst.mkdir(parents=True, exist_ok=True)
    for name in ("StaticRecompABI.h", "StaticRecompOverlayABI.h"):
        src = DOLPHIN / "Source" / "Core" / "Core" / "PowerPC" / "StaticRecomp" / name
        if src.is_file():
            shutil.copy2(src, sr_dst / name)
    shutil.copy2(REPO_ROOT / "config" / "overlay_patches.txt", sdk / "overlay_patches.txt")
    shutil.copy2(REPO_ROOT / "config" / "hle_functions.txt", sdk / "hle_functions.txt")


def _env_with_zig() -> dict[str, str]:
    env = {k: v for k, v in os.environ.items()
           if k not in ("RECOMPLAUNCHER_DATA", "MP7_STRICT_SETUP", "STATICRECOMP_MODULE")}
    if ZIG_DIR.is_dir():
        env["PATH"] = str(ZIG_DIR) + os.pathsep + env.get("PATH", "")
    env["MP7_SETUP_SHADERS"] = "0"
    return env


def _parse_kv(stdout: str) -> dict[str, str]:
    out = {}
    for line in stdout.splitlines():
        parts = line.strip().split(None, 1)
        if len(parts) == 2:
            out[parts[0]] = parts[1]
    return out


needs_tools = unittest.skipUnless(
    PREPARE.is_file() and DOLRECOMP.is_file() and (GAME / "files" / "dll").is_dir() and ZIG_DIR.is_dir(),
    "needs built MP7RecompPrepare, dolrecomp, extracted game, and Zig 0.14.0",
)


@needs_tools
class PackSplitTest(unittest.TestCase):
    """Uses a small subset of RELs (1 menu, 2 boards, 2 minigames) in work/split/
    so the whole suite runs quickly while exercising real DolRecomp + Zig compilation."""

    SMALL_RELS = ("bootDll.rel", "w01Dll.rel", "w02dll.rel", "m701DLL.rel", "m702DLL.rel")

    @classmethod
    def setUpClass(cls) -> None:
        base = REPO_ROOT / "work" / "split" / "unit-test"
        shutil.rmtree(base, ignore_errors=True)
        base.mkdir(parents=True, exist_ok=True)
        cls.base = base
        cls.install = base / "install"
        _stage_install(cls.install)
        cls.prepare_exe = cls.install / PREPARE.name
        cls.host_exe = cls.install / HOST.name
        cls.env = _env_with_zig()

        # Build a minimal game folder with sys/ + 5 RELs (no 16:9 patches needed for
        # this tiny game subset; patch_table has an empty-patch-list copy for tiny tests).
        cls.tiny_game = base / "tiny_game"
        shutil.copytree(GAME / "sys", cls.tiny_game / "sys")
        dll_dir = cls.tiny_game / "files" / "dll"
        dll_dir.mkdir(parents=True)
        for name in cls.SMALL_RELS:
            shutil.copy2(GAME / "files" / "dll" / name, dll_dir / name)
        # Empty valid patch table so tiny_game doesn't require all 6 patched RELs.
        (cls.install / "recomp-sdk" / "overlay_patches.txt").write_text(
            "format 1\ncodes 0000000000000000000000000000000000000000\n",
            encoding="ascii",
            newline="\n",
        )
        # Warm up the copied executable once so AV first-launch scan doesn't skew timing tests.
        subprocess.run([str(cls.prepare_exe), "--help"], capture_output=True, timeout=60)

    @classmethod
    def tearDownClass(cls) -> None:
        shutil.rmtree(cls.base, ignore_errors=True)

    def _new_data_dir(self, name: str) -> Path:
        data = self.base / name
        shutil.rmtree(data, ignore_errors=True)
        (data / "Game").mkdir(parents=True)
        shutil.copytree(self.tiny_game / "sys", data / "Game" / "sys")
        shutil.copytree(self.tiny_game / "files", data / "Game" / "files")
        return data

    def test_01_pack_status_fast_and_estimates_refine(self) -> None:
        data = self._new_data_dir("status")
        t0 = time.monotonic()
        res = subprocess.run(
            [str(self.prepare_exe), "--data", str(data), "--pack-status", "--jobs", "8"],
            capture_output=True, text=True, env=self.env, timeout=15,
        )
        elapsed = time.monotonic() - t0
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertLess(elapsed, 1.0, f"--pack-status took {elapsed:.2f}s (must be <1s)")
        kv = _parse_kv(res.stdout)
        self.assertEqual(kv["ready"], "0")
        self.assertEqual(kv["total"], str(len(self.SMALL_RELS)))
        self.assertEqual(kv["missing_boards"], "2")
        self.assertEqual(kv["missing_minigames"], "2")
        self.assertGreater(int(kv["eta_full"]), 0)
        self.assertGreaterEqual(int(kv["eta_background"]), int(kv["eta_full"]))
        self.assertGreater(int(kv["eta_median_minigame"]), 0)
        self.assertGreaterEqual(int(kv["eta_largest_minigame"]), int(kv["eta_median_minigame"]))

        # Seed compile_rate.txt with a measured main.dol rate and verify estimate updates.
        rate_file = data / "Cache" / "compile_rate.txt"
        rate_file.parent.mkdir(parents=True, exist_ok=True)
        rate_file.write_text(
            "format=1\nmain_bytes=5000000\nmain_code_bytes=1000000\n"
            "main_seconds=10.000\nmain_workers=8\n"
            "pack_bytes=0\npack_code_bytes=0\npack_worker_seconds=0.000\npack_seconds=0.000\npack_count=0\n",
            encoding="ascii",
        )
        res2 = subprocess.run(
            [str(self.prepare_exe), "--data", str(data), "--pack-status", "--jobs", "8"],
            capture_output=True, text=True, env=self.env, timeout=15,
        )
        self.assertEqual(res2.returncode, 0, res2.stderr)
        kv2 = _parse_kv(res2.stdout)
        self.assertLess(int(kv2["eta_full"]), int(kv["eta_full"]))

    def test_02_need_ordering_resume_after_kill_and_lock(self) -> None:
        data = self._new_data_dir("need_and_resume")

        # Start --build-packs and immediately ask for m702DLL.rel (which would otherwise be last).
        proc = subprocess.Popen(
            [str(self.prepare_exe), "--data", str(data), "--build-packs", "--jobs", "8"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, env=self.env,
        )
        assert proc.stdin and proc.stdout
        proc.stdin.write("need m702DLL.rel\n")
        proc.stdin.flush()

        # Wait for initial `eta` line so we know proc has started and holds the lock.
        first_line = proc.stdout.readline().strip()
        self.assertTrue(first_line.startswith("eta "), f"unexpected first line: {first_line!r}")

        # While first instance holds the lock, a second instance must exit with a clear message.
        second = subprocess.run(
            [str(self.prepare_exe), "--data", str(data), "--build-packs", "--jobs", "4"],
            stdin=subprocess.DEVNULL, capture_output=True, text=True, env=self.env, timeout=30,
        )
        self.assertNotEqual(second.returncode, 0)
        self.assertIn("already running", second.stderr)

        # Wait for the first two completed pack lines: first must be m702DLL.rel!
        built_order = []
        for line in proc.stdout:
            line = line.strip()
            if line.startswith("pack-failed "):
                proc.kill()
                self.fail(f"pack build failed: {line}")
            if line.startswith("pack "):
                parts = line.split()
                built_order.append(parts[3])
                if len(built_order) == 2:
                    # Kill abruptly after 2 packs to test crash/kill safety + resume.
                    proc.kill()
                    break
        proc.wait(timeout=15)
        self.assertGreaterEqual(len(built_order), 1)
        self.assertEqual(built_order[0], "m702DLL.rel", f"need did not jump to front: {built_order}")

        # Verify no half-written loadable pack was left behind.
        packs_dir = data / "StaticRecompModules" / "gGP7E01_packs"
        dlls = {p.stem for p in packs_dir.glob(f"*{LIB_EXT}")}
        stamps = {p.stem for p in packs_dir.glob("*.version")}
        self.assertEqual(dlls, stamps, "every installed pack DLL must have a matching .version stamp")
        self.assertIn("m702dll", dlls)
        self.assertTrue((data / "Cache" / "compile_rate.txt").is_file())

        # Record mtime of m702dll so we can prove resume skips it without rebuilding.
        m702_mtime = (packs_dir / f"m702dll{LIB_EXT}").stat().st_mtime_ns

        # Resume --build-packs until packs-ready.
        proc2 = subprocess.Popen(
            [str(self.prepare_exe), "--data", str(data), "--build-packs", "--jobs", "8"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, env=self.env,
        )
        assert proc2.stdin and proc2.stdout
        resumed_packs = []
        saw_ready = False
        for line in proc2.stdout:
            line = line.strip()
            if line.startswith("pack-failed "):
                proc2.kill()
                self.fail(f"resumed pack build failed: {line}")
            if line.startswith("pack "):
                resumed_packs.append(line.split()[3])
            elif line == "packs-ready":
                saw_ready = True
                break
        proc2.stdin.close()
        proc2.wait(timeout=15)
        self.assertTrue(saw_ready, f"did not see packs-ready; resumed={resumed_packs}")
        self.assertNotIn("m702DLL.rel", resumed_packs, "already-stamped pack was rebuilt")
        self.assertEqual((packs_dir / f"m702dll{LIB_EXT}").stat().st_mtime_ns, m702_mtime)
        # Every pack's temp C folder must be deleted.
        building = data / "Cache" / "recomp.building"
        if building.is_dir():
            self.assertEqual(list(building.glob("pack_*")), [])

        # Check stamp invariance: --pack-status reports all ready and 0 ETA.
        st = subprocess.run(
            [str(self.prepare_exe), "--data", str(data), "--pack-status", "--jobs", "8"],
            capture_output=True, text=True, env=self.env, timeout=15,
        )
        self.assertEqual(st.returncode, 0, st.stderr)
        kv = _parse_kv(st.stdout)
        self.assertEqual(kv["ready"], str(len(self.SMALL_RELS)))
        self.assertEqual(kv["eta_full"], "0")
        self.assertEqual(kv["eta_background"], "0")

    def test_03_damaged_pack_rebuilt_on_need(self) -> None:
        data = self._new_data_dir("damaged")
        # Build just m701DLL.rel via need, then quit.
        proc = subprocess.Popen(
            [str(self.prepare_exe), "--data", str(data), "--build-packs", "--jobs", "8"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, env=self.env,
        )
        assert proc.stdin and proc.stdout
        proc.stdin.write("need m701DLL.rel\n")
        proc.stdin.flush()
        for line in proc.stdout:
            if line.strip().startswith("pack ") and "m701DLL.rel" in line:
                proc.stdin.write("quit\n")
                proc.stdin.flush()
                break
        proc.wait(timeout=30)

        packs_dir = data / "StaticRecompModules" / "gGP7E01_packs"
        m701_dll = packs_dir / f"m701dll{LIB_EXT}"
        self.assertTrue(m701_dll.is_file())
        good_size = m701_dll.stat().st_size
        self.assertGreater(good_size, 4096)

        # Corrupt the pack DLL while keeping its .version stamp intact.
        m701_dll.write_bytes(b"NOT_A_VALID_DLL_CORRUPTED")

        # Requesting need m701DLL.rel must detect the damage and rebuild a valid pack.
        proc2 = subprocess.Popen(
            [str(self.prepare_exe), "--data", str(data), "--build-packs", "--jobs", "8"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, env=self.env,
        )
        assert proc2.stdin and proc2.stdout
        proc2.stdin.write("need m701DLL.rel\n")
        proc2.stdin.flush()
        rebuilt = False
        for line in proc2.stdout:
            if line.strip().startswith("pack ") and "m701DLL.rel" in line:
                rebuilt = True
                proc2.stdin.write("quit\n")
                proc2.stdin.flush()
                break
        proc2.wait(timeout=60)
        self.assertTrue(rebuilt)
        self.assertGreater(m701_dll.stat().st_size, 4096)

    def test_04_damaged_pack_with_everything_built(self) -> None:
        # The game starts the builder with --need; without it the builder would find every
        # stamp in place and end before it reads a "need" line.
        data = self._new_data_dir("damaged_complete")
        for name in self.SMALL_RELS[1:]:
            (data / "Game" / "files" / "dll" / name).unlink()
        cmd = [str(self.prepare_exe), "--data", str(data), "--build-packs", "--jobs", "8"]

        def run(extra: list[str]) -> list[str]:
            proc = subprocess.Popen(cmd + extra, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                    stderr=subprocess.PIPE, text=True, env=self.env)
            assert proc.stdin and proc.stdout
            lines = [line.strip() for line in proc.stdout]  # stdin stays open, as in the game
            self.assertEqual(proc.wait(timeout=30), 0)
            proc.stdin.close()
            return [line for line in lines if not line.startswith("eta ")]

        built = ["pack 1 1 bootDll.rel", "packs-ready"]
        self.assertEqual(run([]), built)
        self.assertFalse((data / "Cache" / "recomp.building").exists())
        dll = data / "StaticRecompModules" / "gGP7E01_packs" / f"bootdll{LIB_EXT}"
        good = dll.read_bytes()
        dll.write_bytes(b"damaged")
        self.assertEqual(run([]), ["packs-ready"])
        self.assertEqual(run(["--need", "bootDll.rel"]), built)
        self.assertEqual(len(dll.read_bytes()), len(good))


if __name__ == "__main__":
    unittest.main()
