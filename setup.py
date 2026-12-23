#!/usr/bin/env python3
"""One-command setup for Mario Party 7 Recompiled (USA GP7E01, Europe GP7P01, Japan GP7J01).

This script builds the ModernGekko runtime + DolRecomp static recompiler,
extracts your legally owned Mario Party 7 disc image (.iso or .rvz), detects
the exact OSThread::SelectThread idle loop address for your disc revision,
recompiles sys/main.dol into a native x86-64 module (gGP7E01_recomp.dll) and the
129 overlays into gGP7E01_overlays_index.dll and one library each in gGP7E01_packs/, and stages a ready-to-play portable folder in a NEW folder dist/MP7Recomp-native-<date>/
(--no-stage builds only; replacing an existing install needs --stage-to <folder> --replace,
which backs up the old program files first and never touches user/).
For the other discs the library names have GP7P01 or GP7J01 in them.

No game files are included in or downloaded by this repository.

Usage:
    python setup.py --disc "path/to/Mario Party 7 (USA).iso"
    python setup.py --disc "path/to/Mario Party 7 (USA).rvz"
    python setup.py --game-dir "work/game" --skip-extract
"""
from __future__ import annotations

import argparse
import datetime
import hashlib
import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent
MODERNGEKKO_SRC = REPO_ROOT / "lib" / "ModernGekko"
BUILD_MG = REPO_ROOT / "build" / "mg"
BUILD_MOD = REPO_ROOT / "build" / "mod"
WORK_GAME = REPO_ROOT / "work" / "game"
DIST_DIR = REPO_ROOT / "dist" / "MP7Recomp"
GAME_SETTINGS = REPO_ROOT / "config" / "GameSettings"

# Disc ID -> (name, supported revision)
SUPPORTED_DISCS = {"GP7E01": ("USA", 1), "GP7P01": ("Europe", 0), "GP7J01": ("Japan", 0)}

# Known retail USA main.dol SHA-256 hashes (informational only; other revisions
# with Disc ID GP7E01 are still allowed with a warning).
KNOWN_DOLS = {
    "57946fbbc2f24907dca8d77690c05150a0eb014e87f0335e51e4d978a2361a74": "GP7E01 (USA Rev 1)",
    "5e3316a7468398e8ac16c1cd163db6bf3c1367c651720b913c5d001f8f5ccee4": "GP7P01 (Europe Rev 0)",
    "f24da56cadf836ac1b7afd1f1ed89b0ca0ae2c4a6089a012d826e30b39b8c0c1": "GP7J01 (Japan Rev 0)",
}


def step(msg: str) -> None:
    print(f"\n==> {msg}", flush=True)


def find_vs_vcvars64() -> Path | None:
    """Locate Visual Studio 2022/2026 vcvars64.bat on Windows."""
    if platform.system() != "Windows":
        return None
    vswhere = Path(
        r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe"
    )
    if vswhere.is_file():
        try:
            out = subprocess.check_output(
                [
                    str(vswhere),
                    "-latest",
                    "-products",
                    "*",
                    "-requires",
                    "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                    "-property",
                    "installationPath",
                ],
                text=True,
                stderr=subprocess.DEVNULL,
            ).strip()
            if out:
                cand = Path(out) / "VC" / "Auxiliary" / "Build" / "vcvars64.bat"
                if cand.is_file():
                    return cand
        except Exception:
            pass

    for base in [
        Path(r"C:\Program Files\Microsoft Visual Studio"),
        Path(r"C:\Program Files (x86)\Microsoft Visual Studio"),
    ]:
        if not base.is_dir():
            continue
        for cand in sorted(base.glob("*/*/VC/Auxiliary/Build/vcvars64.bat"), reverse=True):
            if cand.is_file():
                return cand
    return None


def extra_tool_paths() -> list[str]:
    """Return common user-level tool directories (Scoop, LLVM, CMake, Ninja)."""
    paths: list[str] = []
    home = Path.home()
    candidates = [
        home / "scoop" / "apps" / "llvm" / "current" / "bin",
        home / "scoop" / "shims",
        Path(r"C:\Program Files\LLVM\bin"),
        Path(r"C:\Program Files\CMake\bin"),
    ]
    for p in candidates:
        if p.is_dir():
            paths.append(str(p))
    return paths


def augmented_env() -> dict[str, str]:
    env = os.environ.copy()
    extras = extra_tool_paths()
    if extras:
        env["PATH"] = os.pathsep.join(extras + [env.get("PATH", "")])
    return env


def run_in_build_env(commands: list[list[str]], cwd: Path = REPO_ROOT) -> None:
    """Run commands, initializing MSVC x64 environment on Windows."""
    env = augmented_env()
    if platform.system() == "Windows":
        vcvars = find_vs_vcvars64()
        if not vcvars:
            raise RuntimeError(
                "Visual Studio 2022 (or Build Tools) with the 'Desktop development with C++' "
                "workload was not found. Install it and re-run setup.py."
            )
        extra_path = ";".join(extra_tool_paths())
        lines = [
            "@echo off",
            f'call "{vcvars}" >nul',
            "if errorlevel 1 exit /b 1",
        ]
        if extra_path:
            lines.append(f'set "PATH=%PATH%;{extra_path}"')
        for argv in commands:
            lines.append(subprocess.list2cmdline(argv))
            lines.append("if errorlevel 1 exit /b 1")
        with tempfile.NamedTemporaryFile(
            mode="w", suffix=".cmd", delete=False, encoding="utf-8"
        ) as tf:
            tf.write("\r\n".join(lines) + "\r\n")
            bat_path = Path(tf.name)
        try:
            res = subprocess.run(["cmd.exe", "/c", str(bat_path)], cwd=cwd, env=env)
            if res.returncode != 0:
                raise RuntimeError(f"Build step failed with exit code {res.returncode}")
        finally:
            bat_path.unlink(missing_ok=True)
    else:
        for argv in commands:
            res = subprocess.run(argv, cwd=cwd, env=env)
            if res.returncode != 0:
                raise RuntimeError(f"Build step failed with exit code {res.returncode}")


def check_prereqs(requested_toolchain: str) -> str:
    step("Checking build prerequisites")
    env = augmented_env()
    for tool in ("git", "cmake", "ninja"):
        found = shutil.which(tool, path=env["PATH"])
        if not found:
            raise RuntimeError(
                f"Required tool '{tool}' was not found on PATH.\n"
                "On Windows you can install them with Scoop: `scoop install cmake ninja llvm`"
            )
        print(f"  {tool:8s}: {found}")

    clang = shutil.which("clang", path=env["PATH"])
    if requested_toolchain == "auto":
        if clang:
            print(f"  clang   : {clang} (selected for fast -O3 static module)")
            return "clang"
        print("  clang   : not found (falling back to default compiler; install LLVM/Clang for best FPS)")
        return "auto"
    if requested_toolchain == "clang" and not clang:
        raise RuntimeError(
            "Requested --toolchain clang, but clang was not found on PATH.\n"
            "Install LLVM (e.g. `scoop install llvm`) or pass `--toolchain auto`."
        )
    return requested_toolchain


def ensure_submodules() -> None:
    step("Ensuring ModernGekko / RecompCore / DolRecomp / RecompAchievements submodules")
    if (
        (MODERNGEKKO_SRC / "CMakeLists.txt").is_file()
        and (MODERNGEKKO_SRC / "vendor" / "dolphin" / "CMakeLists.txt").is_file()
        and (REPO_ROOT / "lib" / "RecompAchievements" / "sdk" / "CMakeLists.txt").is_file()
    ):
        print("  Submodules already initialized.")
        return
    res = subprocess.run(
        ["git", "submodule", "update", "--init", "--recursive", "--depth", "1"],
        cwd=REPO_ROOT,
    )
    if res.returncode != 0:
        res = subprocess.run(
            ["git", "submodule", "update", "--init", "--recursive"], cwd=REPO_ROOT
        )
        if res.returncode != 0:
            raise RuntimeError("Failed to initialize git submodules.")


def apply_patches() -> None:
    step("Ensuring ModernGekko & Dolphin performance patches are applied")
    patches = [
        (MODERNGEKKO_SRC, REPO_ROOT / "patches" / "moderngekko-perf.patch"),
        (MODERNGEKKO_SRC / "vendor" / "dolphin", REPO_ROOT / "patches" / "dolphin-perf.patch"),
        (MODERNGEKKO_SRC / "vendor" / "dolphin" / "DolRecomp",
         REPO_ROOT / "patches" / "dolrecomp-rel.patch"),
    ]
    # --ignore-whitespace tolerates CRLF checkouts (Git for Windows' default
    # core.autocrlf=true) of the submodule sources.
    apply_flags = ["--ignore-whitespace"]
    for target_dir, patch_file in patches:
        if not patch_file.is_file():
            raise RuntimeError(
                f"Missing required patch {patch_file}.\n"
                "Re-download or re-clone the repository; this file is part of the source tree."
            )
        rev = subprocess.run(
            ["git", "-C", str(target_dir), "apply", "--check", "--reverse", *apply_flags, str(patch_file)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        if rev.returncode == 0:
            print(f"  {patch_file.name}: already applied")
            continue
        res = subprocess.run(
            ["git", "-C", str(target_dir), "apply", *apply_flags, str(patch_file)],
            cwd=REPO_ROOT,
        )
        if res.returncode != 0:
            raise RuntimeError(
                f"Failed to apply patch {patch_file.name} to {target_dir}.\n"
                "The submodule is probably at a different commit or has local edits. Reset it with:\n"
                "  git submodule foreach --recursive git checkout -- .\n"
                "  git submodule update --init --recursive\n"
                "then re-run setup.py."
            )
        print(f"  {patch_file.name}: applied")


def detect_idle_pc(main_dol: Path) -> int | None:
    sys.path.insert(0, str(REPO_ROOT / "tools"))
    import find_idle_loops

    loops = find_idle_loops.find_idle_loops(main_dol.read_bytes(), include_all=False)
    if not loops:
        return None
    # OSThread::SelectThread is the first SDK-IDLE loop with the double-check shape
    # (in Mario Party 7 USA Rev 1 this is 0x800A5248).
    return loops[0][2]


def write_game_ini(idle_pc: int | None, game_id: str = "GP7E01") -> Path:
    """Create a local game INI in build/ with the detected StaticRecompIdlePC."""
    out_ini = REPO_ROOT / "build" / f"{game_id}.ini"
    out_ini.parent.mkdir(parents=True, exist_ok=True)
    text = (GAME_SETTINGS / f"{game_id}.ini").read_text(encoding="utf-8")
    if idle_pc is not None:
        text = re.sub(
            r"StaticRecompIdlePC\s*=\s*0x[0-9A-Fa-f]+",
            f"StaticRecompIdlePC = 0x{idle_pc:08X}",
            text,
        )
    out_ini.write_text(text, encoding="utf-8")
    return out_ini


def extract_disc(disc_path: Path, game_dir: Path) -> None:
    step(f"Extracting {disc_path.name} -> {game_dir}")
    if not disc_path.is_file():
        raise FileNotFoundError(f"Disc image not found: {disc_path}")

    with disc_path.open("rb") as f:
        magic = f.read(4)

    use_gcdisc = True
    if magic == b"RVZ\x01":
        try:
            __import__("zstandard")
        except ImportError:
            use_gcdisc = False

    if use_gcdisc:
        res = subprocess.run(
            [sys.executable, str(REPO_ROOT / "tools" / "gcdisc.py"), "extract", str(disc_path), str(game_dir)],
            cwd=REPO_ROOT,
        )
        if res.returncode != 0:
            raise RuntimeError("Disc extraction failed.")
    else:
        # Fall back to the built ModernGekko launcher's built-in Dolphin DiscIO RVZ extractor.
        launcher = BUILD_MG / ("MP7Recomp.exe" if platform.system() == "Windows" else "MP7Recomp")
        if not launcher.is_file():
            raise RuntimeError(
                "Extracting .rvz before building requires `pip install zstandard`, "
                "or convert to .iso first."
            )
        res = subprocess.run([str(launcher), "--extract", str(disc_path), str(game_dir)], cwd=REPO_ROOT)
        if res.returncode != 0:
            raise RuntimeError("RVZ extraction via MP7Recomp --extract failed.")


def verify_extracted_game(game_dir: Path) -> tuple[str, str, int | None]:
    step("Verifying extracted Mario Party 7 files")
    boot_bin = game_dir / "sys" / "boot.bin"
    main_dol = game_dir / "sys" / "main.dol"
    if not boot_bin.is_file() or not main_dol.is_file():
        raise RuntimeError(
            f"Extracted game directory is incomplete: expected {main_dol} and {boot_bin}"
        )
    hdr = boot_bin.read_bytes()
    disc_id = hdr[0:6].decode("ascii", errors="replace")
    rev = hdr[7]
    title = hdr[0x20:0x60].split(b"\x00")[0].decode("shift_jis", errors="replace")
    dol_sha = hashlib.sha256(main_dol.read_bytes()).hexdigest()

    print(f"  Title      : {title}")
    print(f"  Disc ID    : {disc_id} (Rev {rev})")
    print(f"  DOL SHA-256: {dol_sha}")
    if dol_sha in KNOWN_DOLS:
        print(f"  Verified   : {KNOWN_DOLS[dol_sha]}")
    if disc_id not in SUPPORTED_DISCS:
        supported = ", ".join(f"{name} ({game_id}) Rev {number}"
                              for game_id, (name, number) in SUPPORTED_DISCS.items())
        raise RuntimeError(f"Unexpected Disc ID '{disc_id}'. Supported Mario Party 7 discs: {supported}.")
    region_name, supported_rev = SUPPORTED_DISCS[disc_id]
    if rev != supported_rev:
        raise RuntimeError(
            f"Expected {region_name} Mario Party 7 ({disc_id}) Rev {supported_rev}, found Rev {rev}. "
            f"Only Rev {supported_rev} is supported for now."
        )

    idle_pc = detect_idle_pc(main_dol)
    if idle_pc is not None:
        print(f"  Idle PC    : 0x{idle_pc:08X} (OSThread::SelectThread)")
    else:
        print("  Idle PC    : not auto-detected (using default from config/GameSettings/" f"{disc_id}.ini)")
    return disc_id, dol_sha, idle_pc


def build_runtime(game_ini: Path, jobs: int) -> None:
    step("Building ModernGekko runtime, launcher, preparer, and DolRecomp")
    configure_argv = [
        "cmake",
        "-S",
        str(REPO_ROOT),
        "-B",
        str(BUILD_MG),
        "-G",
        "Ninja",
        "-DCMAKE_BUILD_TYPE=Release",
        "-DBUILD_TESTING=OFF",
        "-DMODERNGEKKO_ENABLE_DOLPHIN_RUNTIME=ON",
        "-DMODERNGEKKO_FRONTEND_NAME=Mario Party 7 Recompiled",
        "-DMODERNGEKKO_LAUNCHER_OUTPUT_NAME=MP7Recomp",
        "-DMODERNGEKKO_RUNNER_OUTPUT_NAME=MP7RecompRunner",
        "-DMODERNGEKKO_USER_DIRECTORY_NAME=MP7Recomp",
        "-DMODERNGEKKO_DEFAULT_WINDOW_TITLE=Mario Party 7",
        "-DMODERNGEKKO_REQUIRED_DISC_ID=GP7E01",
        "-DMODERNGEKKO_PORTABLE_DEFAULT_GAME=ON",
        "-DMODERNGEKKO_GAMECUBE_CONTROLLERS=ON",
        f"-DMODERNGEKKO_GAME_SETTINGS_OVERRIDE={game_ini.as_posix()}",
    ]
    if platform.system() == "Windows":
        configure_argv.extend(["-DCMAKE_C_COMPILER=cl", "-DCMAKE_CXX_COMPILER=cl"])
    elif platform.system() == "Darwin":
        # Apple Clang gates some C++20/23 library features (used by Dolphin) behind
        # -fexperimental-library; the release workflow passes the same flag.
        configure_argv.append("-DCMAKE_CXX_FLAGS=-fexperimental-library")

    build_argv = [
        "cmake",
        "--build",
        str(BUILD_MG),
        "--target",
        "dolrecomp",
        "moderngekko-port",
        "moderngekko-launcher",
        "mp7-runner",
        "gp7-native",
        "mp7-prepare",
        *(["mp7-setup-gui"] if platform.system() == "Windows" else []),
        "-j",
        str(jobs),
    ]
    run_in_build_env([configure_argv, build_argv])


def recompile_game(game_dir: Path, toolchain: str, opt_level: int, game_id: str = "GP7E01") -> Path:
    step(f"Recompiling Mario Party 7 main.dol -> native module (toolchain={toolchain}, -O{opt_level})")
    exe = ".exe" if platform.system() == "Windows" else ""
    port_bin = BUILD_MG / f"moderngekko-port{exe}"
    BUILD_MOD.mkdir(parents=True, exist_ok=True)
    argv = [
        str(port_bin),
        "build",
        str(game_dir),
        "--backend",
        "c",
        "--toolchain",
        toolchain,
        "--opt-level",
        str(opt_level),
        "--output",
        str(BUILD_MOD),
    ]
    hook_list = REPO_ROOT / "config" / "hle_functions.txt"
    if game_id != "GP7E01":
        hook_list = REPO_ROOT / "config" / "regions" / f"{game_id}_hle_functions.txt"
    if hook_list.is_file():
        argv += ["--hook-list", str(hook_list)]
    run_in_build_env([argv])

    ext = ".dll" if platform.system() == "Windows" else (".dylib" if platform.system() == "Darwin" else ".so")
    candidates = sorted(
        BUILD_MOD.glob(f"{game_id}/*/g{game_id}_recomp{ext}"),
        key=lambda p: p.stat().st_mtime,
        reverse=True,
    )
    if not candidates:
        raise RuntimeError(f"Recompiled module g{game_id}_recomp{ext} was not found under {BUILD_MOD}")
    print(f"  Built module: {candidates[0]}")
    return candidates[0]


def link_or_copy_tree(src: Path, dst: Path) -> None:
    """Mirror src into dst, hard-linking files (falling back to copies)."""
    if dst.exists():
        shutil.rmtree(dst)
    linked = True
    for path in sorted(src.rglob("*")):
        target = dst / path.relative_to(src)
        if path.is_dir():
            target.mkdir(parents=True, exist_ok=True)
            continue
        target.parent.mkdir(parents=True, exist_ok=True)
        if linked:
            try:
                os.link(path, target)
                continue
            except OSError:
                linked = False  # e.g. different drive; copy the rest
        shutil.copy2(path, target)
    print(f"  Game files  : {dst} ({'hard-linked' if linked else 'copied'})")


def _packs_folder(index_library: Path) -> Path:
    """The folder with one library per overlay that belongs to an index library."""
    return index_library.with_name(index_library.stem.replace("_overlays_index", "_packs"))


def build_overlays(game_dir: Path, jobs: int, game_id: str = "GP7E01") -> Path | None:
    """The index library of the recompiled overlays, next to its g<ID>_packs folder, or None."""
    step("Recompiling the overlays (129 RELs) -> native library; this can take 20 minutes")
    folder = REPO_ROOT / "build" / "overlays" / "native"
    result = subprocess.run([sys.executable, str(REPO_ROOT / "tools" / "build_overlays.py"),
                             "--all", "--game-dir", str(game_dir.resolve()),
                             "--jobs", str(jobs)], cwd=REPO_ROOT)
    library = next((p for p in folder.glob(f"g{game_id}_overlays_index.*")
                    if p.suffix in (".dll", ".so", ".dylib")), None)
    if result.returncode == 0 and library and _packs_folder(library).is_dir():
        return library
    print("  WARNING: the overlays couldn't be recompiled (see above). The game can't run "
          "without them, so nothing is staged.")
    return None


PROGRAM_SUFFIXES = (".exe", ".dll", ".so", ".dylib")
MSVC_REDIST: Path | None = None  # override for the MSVC runtime folder (tests)


class StageError(RuntimeError):
    """Staging refused or failed; the message says why."""


def _git_commit() -> str:
    try:
        out = subprocess.run(["git", "rev-parse", "--short", "HEAD"], cwd=REPO_ROOT,
                             capture_output=True, text=True, timeout=20)
        return out.stdout.strip() or "unknown"
    except (OSError, subprocess.SubprocessError):
        return "unknown"


def _file_sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def new_stage_folder(dist_root: Path, today: str | None = None) -> Path:
    """dist/MP7Recomp-native-<date>, or -2, -3... if that exists. Never an existing folder."""
    day = today or datetime.date.today().isoformat()
    base = dist_root / f"MP7Recomp-native-{day}"
    candidate, number = base, 1
    while candidate.exists():
        number += 1
        candidate = dist_root / f"{base.name}-{number}"
    return candidate


def _populate_stage(stage: Path, module_path: Path, game_dir: Path, game_ini: Path,
                    overlays: Path | None, build_mg: Path, with_user: bool) -> None:
    """Fill `stage` with the program files (and, for a fresh stage, user/ and default-game.txt)."""
    exe = ".exe" if platform.system() == "Windows" else ""
    stage.mkdir(parents=True, exist_ok=True)
    for name in (
        f"MP7NativeHost{exe}",
        f"MP7RecompPrepare{exe}",
        f"dolrecomp{exe}",
    ):
        src = build_mg / name
        if not src.is_file():
            raise RuntimeError(f"Expected binary missing: {src}")
        shutil.copy2(src, stage / name)

    if exe:
        # The Microsoft C++ runtime the programs import, app-local, found and picked
        # the same way tools/package_release.py does it for the archive.
        sys.path.insert(0, str(REPO_ROOT / "tools"))
        try:
            import package_release
        finally:
            sys.path.pop(0)
        programs = [(stage / name, name) for name in (f"MP7NativeHost{exe}", f"MP7RecompPrepare{exe}",
                                                      f"dolrecomp{exe}")]
        for src, name in package_release.collect_msvc_runtime(
                programs, package_release.find_msvc_redist(MSVC_REDIST)):
            shutil.copy2(src, stage / name)
        # Same text as WritePlayBat in tools/mp7_setup_gui.cpp.
        (stage / "Play.bat").write_bytes(
            b'@echo off\r\nstart "" "%~dp0MP7NativeHost.exe" --game "%~dp0user\\Game" '
            b'--user-dir "%~dp0user" --window %*\r\n')

    # Point-and-click portable setup (Windows only).
    gui = build_mg / "MP7RecompPortable.exe"
    if gui.is_file():
        shutil.copy2(gui, stage / gui.name)

    manifest = REPO_ROOT / "recomplauncher.json"
    if manifest.is_file():
        shutil.copy2(manifest, stage / "recomplauncher.json")

    shutil.copy2(module_path, stage / module_path.name)
    if overlays:
        shutil.copy2(overlays, stage / overlays.name)
        stamp = overlays.with_suffix(".version")
        if stamp.is_file():
            shutil.copy2(stamp, stage / stamp.name)
        shutil.copytree(_packs_folder(overlays), stage / _packs_folder(overlays).name)

    # The shader seed, as in the release archive (tools/package_release.py).
    seed_src = REPO_ROOT / "config" / "ShaderSeed"
    if seed_src.is_dir():
        shutil.copytree(seed_src, stage / "ShaderSeed")

    sys_dst = stage / "Sys"
    shutil.copytree(build_mg / "Sys", sys_dst)
    shutil.copy2(game_ini, sys_dst / "GameSettings" / game_ini.name)

    if with_user:
        # Keep the extracted game inside the build (user/Game) and point
        # default-game.txt at it with a relative path, so the folder still works
        # after it is copied elsewhere and the source folder is deleted. Files are
        # hard-linked when possible, so this costs no extra disk space.
        link_or_copy_tree(game_dir, stage / "user" / "Game")
        (stage / "default-game.txt").write_text("user/Game\n", encoding="utf-8")
        # Pre-create shader cache directory so Vulkan pipeline caching works on first boot.
        (stage / "user" / "Cache" / "Shaders").mkdir(parents=True, exist_ok=True)

    (stage / "staged-by.txt").write_text(
        f"commit: {_git_commit()}\n"
        f"date: {datetime.datetime.now().isoformat(timespec='seconds')}\n"
        f"module: {module_path.name} sha256 {_file_sha256(module_path)}\n"
        f"overlays: {overlays.name + ' sha256 ' + _file_sha256(overlays) if overlays else 'none'}\n",
        encoding="utf-8")


def _program_entries(folder: Path) -> list[Path]:
    """The program files of an install: exes, libraries, Sys/, ShaderSeed/, the manifest, staged-by.txt.
    Never user/ and never default-game.txt."""
    entries = []
    for item in sorted(folder.iterdir()):
        if item.name in ("user", "default-game.txt"):
            continue
        if item.is_dir():
            if item.name in ("Sys", "ShaderSeed") or (item.name.startswith("g") and item.name.endswith("_packs")):
                entries.append(item)
        elif (item.suffix.lower() in PROGRAM_SUFFIXES
              or item.name in ("recomplauncher.json", "staged-by.txt", "Play.bat")
              or (not item.suffix and item.name.startswith(("MP7Recomp", "MP7Native", "dolrecomp", "moderngekko")))):
            entries.append(item)
    return entries


def stage_portable_dist(module_path: Path, game_dir: Path, game_ini: Path,
                        overlays: Path | None = None, *, stage_to: Path | None = None,
                        replace: bool = False, assume_yes: bool = False,
                        build_mg: Path | None = None, ask=None, today: str | None = None) -> Path:
    """Stage the playable folder. Returns the folder.

    A new folder is built under a temporary name and renamed at the end. An existing
    folder is never merged into; replacing one needs replace=True and a yes. A replace
    first copies the old program files to <folder>.bak-<date>/ and never touches user/.
    """
    if overlays is None:
        # MP7NativeHost has no JIT: without the overlay library the folder can't start.
        raise StageError("the overlay library (g<game ID>_overlays_index) wasn't built, and the game "
                         "can't run without it; fix the overlay build and run setup again")
    build_mg = build_mg or BUILD_MG
    target = Path(stage_to) if stage_to else new_stage_folder(DIST_DIR.parent, today)
    step(f"Staging portable play directory -> {target}")
    day = today or datetime.date.today().isoformat()
    tmp = target.with_name(f".{target.name}.staging")

    if target.exists() and not replace:
        raise StageError(f"{target} already exists. Staging never merges into an existing folder. "
                         "Pass --replace (with --yes if not interactive) to replace its program "
                         "files, or choose another --stage-to.")
    if replace and target.exists():
        if not assume_yes:
            if ask is None:
                ask = input if sys.stdin is not None and sys.stdin.isatty() else None
            if ask is None:
                raise StageError("--replace needs a yes: run it in a terminal, or add --yes.")
            answer = ask(f"Replace {target}? Saves and settings under user/ are kept. [y/N] ")
            if answer.strip().lower() not in ("y", "yes"):
                raise StageError("Not replaced (answer was not y).")
        backup = target.with_name(f"{target.name}.bak-{day}")
        number = 1
        while backup.exists():
            number += 1
            backup = target.with_name(f"{target.name}.bak-{day}-{number}")

    if tmp.exists():
        shutil.rmtree(tmp)  # a half-written stage of an earlier run; ours alone
    try:
        _populate_stage(tmp, module_path, game_dir, game_ini, overlays, build_mg,
                        with_user=not target.exists())
    except BaseException:
        shutil.rmtree(tmp, ignore_errors=True)
        raise

    if not target.exists():
        target.parent.mkdir(parents=True, exist_ok=True)
        tmp.rename(target)
    else:
        old = _program_entries(target)
        backup.mkdir(parents=True)
        for item in old:
            if item.is_dir():
                shutil.copytree(item, backup / item.name)
            else:
                shutil.copy2(item, backup / item.name)
        print(f"  Old program files copied to {backup}")
        for item in old:
            shutil.rmtree(item) if item.is_dir() else item.unlink()
        for item in sorted(tmp.iterdir()):
            os.replace(item, target / item.name)
        tmp.rmdir()
    exe = ".exe" if platform.system() == "Windows" else ""
    print(f"  Ready: {target / ('MP7NativeHost' + exe)}")
    return target


def main() -> int:
    ap = argparse.ArgumentParser(description="Build and set up Mario Party 7 Recompiled from your own disc dump.")
    ap.add_argument("--disc", type=Path, help="Path to your Mario Party 7 (USA) .iso or .rvz disc image")
    ap.add_argument("--game-dir", type=Path, default=WORK_GAME, help="Directory for extracted sys/ + files/ (default: work/game)")
    ap.add_argument("--skip-extract", action="store_true", help="Reuse an already extracted --game-dir")
    ap.add_argument("--toolchain", choices=("auto", "clang", "gcc", "msvc"), default="auto", help="Compiler for the static C module (default: auto, prefers clang)")
    ap.add_argument("--opt-level", type=int, choices=(0, 1, 2, 3), default=3, help="Module optimization level (default: 3)")
    ap.add_argument("--no-overlays", action="store_true", help="Don't recompile the overlays (boards, minigames, menus); build only, nothing is staged")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 8, help="Parallel build jobs")
    ap.add_argument("--no-stage", action="store_true", help="Build only; don't stage a playable folder")
    ap.add_argument("--stage-to", type=Path, help="Folder to stage into (default: a new dist/MP7Recomp-native-<date>/; an existing folder is refused)")
    ap.add_argument("--replace", action="store_true", help="With --stage-to <existing folder>: replace its program files (old ones are copied to <folder>.bak-<date>/; user/ is never touched)")
    ap.add_argument("--yes", action="store_true", help="Answer yes to the --replace question (needed without a terminal)")
    args = ap.parse_args()
    if args.replace and not args.stage_to:
        ap.error("--replace needs --stage-to <existing folder>")
    if args.no_stage and (args.stage_to or args.replace):
        ap.error("--no-stage can't be combined with --stage-to or --replace")

    if not args.skip_extract and not args.disc:
        # Auto-detect a local ISO/RVZ in repo root or iso/ if present.
        discovered = list(REPO_ROOT.glob("*.iso")) + list((REPO_ROOT / "iso").glob("*.iso"))
        if not discovered:
            discovered = list(REPO_ROOT.glob("*.rvz")) + list((REPO_ROOT / "iso").glob("*.rvz"))
        if discovered:
            args.disc = discovered[0]
            print(f"Auto-detected local disc image: {args.disc.name}")
        elif (args.game_dir / "sys" / "main.dol").is_file():
            args.skip_extract = True
            print(f"Reusing existing extracted game at: {args.game_dir}")
        else:
            ap.error(
                "Please pass --disc path/to/MarioParty7.iso (or place your ISO in iso/)."
            )

    toolchain = check_prereqs(args.toolchain)
    ensure_submodules()
    apply_patches()

    # If extracting an RVZ without Python zstandard, build the runtime first so
    # MP7Recomp --extract can unpack the RVZ natively.
    needs_runtime_for_rvz = False
    if not args.skip_extract and args.disc is not None:
        with args.disc.open("rb") as f:
            if f.read(4) == b"RVZ\x01":
                try:
                    __import__("zstandard")
                except ImportError:
                    needs_runtime_for_rvz = True

    if needs_runtime_for_rvz:
        game_ini = write_game_ini(None)
        build_runtime(game_ini, args.jobs)
        extract_disc(args.disc, args.game_dir)
        disc_id, _dol_sha, idle_pc = verify_extracted_game(args.game_dir)
        game_ini = write_game_ini(idle_pc, disc_id)
    else:
        if not args.skip_extract and args.disc is not None:
            extract_disc(args.disc, args.game_dir)
        disc_id, _dol_sha, idle_pc = verify_extracted_game(args.game_dir)
        game_ini = write_game_ini(idle_pc, disc_id)
        build_runtime(game_ini, args.jobs)

    module_path = recompile_game(args.game_dir, toolchain, args.opt_level, disc_id)
    overlays = None if args.no_overlays else build_overlays(args.game_dir, args.jobs, disc_id)
    staged = None
    if not args.no_stage:
        try:
            staged = stage_portable_dist(module_path, args.game_dir, game_ini, overlays,
                                         stage_to=args.stage_to, replace=args.replace,
                                         assume_yes=args.yes)
        except StageError as error:
            print(f"\nBuilt, but not staged: {error}", file=sys.stderr)
            return 3

    print("\n============================================================")
    print("Mario Party 7 Recompiled is ready!")
    if staged:
        win = platform.system() == "Windows"
        print(f"  Game     : {staged / ('MP7NativeHost.exe' if win else 'MP7NativeHost')}")
        if win:
            print(f"  Play     : {staged / 'Play.bat'}")
    else:
        print(f"  Built only (--no-stage); module: {module_path}")
    print("============================================================")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
