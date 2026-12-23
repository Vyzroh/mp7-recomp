#!/usr/bin/env python3
"""Package a clean, zero-game-data RecompLauncher release archive.

Produces:
    dist/MP7Recomp-v<version>-Windows-x64.zip  (on Windows)
    dist/MP7Recomp-v<version>-Linux-x64.tar.xz (on Linux)

Every archive places `recomplauncher.json` at the top level alongside the
portable binaries: `MP7NativeHost` (the game's program, which the manifest starts),
`MP7RecompPrepare` and `dolrecomp` (setup), `Sys/` (the host reads `Sys/GC/dsp_coef.bin`),
and on Windows the `MP7RecompPortable` point-and-click setup, which also starts the host.
The old Dolphin-based runner (`MP7RecompRunner`) and its launcher (`MP7Recomp`) are not
shipped: the finished product has no hybrid build and no JIT (owner decision 2026-12-15);
they stay development tools in build/mg.
The C compiler that players' setup needs (Zig) is bundled in `zig/`, so that setup
works offline. Strictly excludes any disc image, DOL/REL, extracted `Game/`, compiled
game code (`gGP7E01_recomp.*`, `gGP7E01_overlays.*`), or `recompdata/`.

Usage:
    python tools/package_release.py --version 0.1.0 --zig path/to/unpacked/zig
    python tools/package_release.py --version 0.1.0 --no-zig --out-dir work/package-test/<new>
"""
from __future__ import annotations

import argparse
import hashlib
import re
import json
import os
import platform
import stat
import subprocess
import sys
import tarfile
import urllib.request
import zipfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
BUILD_DIR = REPO_ROOT / "build" / "mg"
DIST_DIR = REPO_ROOT / "dist"
MANIFEST_PATH = REPO_ROOT / "recomplauncher.json"
SCHEMA_URLS = (
    "https://raw.githubusercontent.com/elripalda/RecompLauncher/main/docs/recomplauncher.schema.json",
    "https://recomplauncher.com/schema/recomplauncher.json",
)

FORBIDDEN_EXTS = {
    ".iso", ".rvz", ".gcm", ".gcz", ".wia", ".wbfs", ".ciso", ".tgc",
    ".dol", ".rel", ".rom", ".bnr", ".thp", ".gci", ".sav", ".profraw", ".profdata",
}
FORBIDDEN_NAMES = {
    "default-game.txt",
    "config.ini",
}
# Compiled game code, with any extension.
FORBIDDEN_STEMS = {f"g{region}_{kind}" for region in ("gp7e01", "gp7p01", "gp7j01")
                   for kind in ("recomp", "overlays", "overlays_index")}
FORBIDDEN_PACK_DIRS = {f"g{region}_packs" for region in ("gp7e01", "gp7p01", "gp7j01")}
# The other supported discs. What the setup needs for them is generated from addresses only.
OTHER_REGIONS = ("GP7P01", "GP7J01")
# Staged installs that packaging must never write into (the owner plays from them).
PROTECTED_DIRS = (DIST_DIR / "MP7Recomp", DIST_DIR / "MP7Recomp-hybrid-2026-12-13")
# The programs of the archive (without .exe), executable in a tar.
PROGRAMS = ("MP7NativeHost", "MP7RecompPrepare", "dolrecomp")
# Libraries a program may load from its own folder; each one it names must be shipped
# next to it. Today's build links all of them statically (MP7NativeHost names none).
LOCAL_DLLS = (b"sdl3.dll", b"cubeb.dll", b"rl_achievements.dll", b"gp7video.dll",
              b"gp7audio.dll", b"zlib1.dll", b"libzstd.dll")
# The Microsoft C++ runtime the MSVC build imports. Windows doesn't always have it, so
# the archive carries the ones the programs name, copied app-local from Visual Studio's
# redistributable folder (Microsoft.VC14x.CRT). The UCRT (api-ms-win-crt-*) is part of
# Windows 10 and later and isn't shipped.
MSVC_RUNTIME_DLLS = (b"vcruntime140.dll", b"vcruntime140_1.dll", b"msvcp140.dll",
                     b"msvcp140_1.dll", b"msvcp140_2.dll", b"msvcp140_atomic_wait.dll",
                     b"msvcp140_codecvt_ids.dll", b"concrt140.dll")
ZIG_VERSION = "0.14.0"  # what MP7RecompPrepare expects
# Zig's own license and those of the parts it brings along. All have to stay in the archive.
ZIG_LICENSES = (
    "LICENSE",
    "lib/libcxx/LICENSE.TXT", "lib/libcxxabi/LICENSE.TXT", "lib/libunwind/LICENSE.TXT",
    "lib/libc/glibc/LICENSES", "lib/libc/mingw/COPYING", "lib/libc/musl/COPYRIGHT",
    "lib/libc/wasi/LICENSE",
)


# DLLs a MinGW build needs but the archive does not ship: without them the
# programs fail to start on players' PCs.
MINGW_DLLS = (b"libstdc++-6.dll", b"libgcc_s_seh-1.dll", b"libwinpthread-1.dll")


def validate_manifest(skip_remote_schema: bool = False) -> None:
    manifest = json.loads(MANIFEST_PATH.read_text(encoding="utf-8"))
    if manifest.get("format") != 1:
        raise ValueError("recomplauncher.json must have format=1")
    if not skip_remote_schema:
        try:
            import jsonschema  # type: ignore
        except ImportError:
            print("  (Note: install `jsonschema` to run full JSON Schema validation)")
            return
        schema = None
        last_err: Exception | None = None
        for url in SCHEMA_URLS:
            try:
                req = urllib.request.Request(url, headers={"User-Agent": "MP7Recomp-Packager/1.0"})
                with urllib.request.urlopen(req, timeout=15) as resp:
                    schema = json.loads(resp.read().decode("utf-8"))
                break
            except Exception as exc:
                last_err = exc
        if schema is None:
            raise RuntimeError(f"Could not fetch RecompLauncher schema: {last_err}")
        jsonschema.validate(instance=manifest, schema=schema)
        print("  Schema check: PASS (against official recomplauncher.schema.json)")


def audit_archive_entries(entries: list[str]) -> None:
    if "recomplauncher.json" not in entries:
        raise RuntimeError("Archive is missing top-level recomplauncher.json")
    for entry in entries:
        p = Path(entry)
        parts_lower = [part.lower() for part in p.parts]
        if any(bad in parts_lower for bad in ("game", "recompdata", "user", "work", *FORBIDDEN_PACK_DIRS)):
            raise RuntimeError(f"Forbidden directory in release archive: {entry}")
        if p.name.lower() in FORBIDDEN_NAMES or p.name.lower().split(".")[0] in FORBIDDEN_STEMS:
            raise RuntimeError(f"Forbidden file in release archive: {entry}")
        if p.suffix.lower() in FORBIDDEN_EXTS:
            raise RuntimeError(f"Forbidden game-data extension in release archive: {entry}")
    print(f"  Audit check : PASS ({len(entries)} files, zero game data)")


def collect_zig_files(folder: Path) -> list[tuple[Path, str]]:
    """The compiler, its licenses and lib/ (headers and runtime). The manual is left out."""
    program = folder / ("zig.exe" if platform.system() == "Windows" else "zig")
    for needed in (program.name, "lib/std/std.zig", *ZIG_LICENSES):
        if not (folder / needed).is_file():
            raise FileNotFoundError(f"{folder} isn't an unpacked Zig download: {needed} is missing")
    version = subprocess.run([str(program.resolve()), "version"], capture_output=True, text=True,
                             check=True).stdout.strip()
    if version != ZIG_VERSION:
        raise ValueError(f"{program} is version {version}, expected {ZIG_VERSION}")
    files = [(program, f"zig/{program.name}"), (folder / "LICENSE", "zig/LICENSE")]
    # zig.exe has zlib and zstd built in; Zig's download doesn't carry their licenses.
    for extra in sorted((REPO_ROOT / "licenses" / "zig").glob("*.txt")):
        files.append((extra, f"licenses/zig/{extra.name}"))
    if len(files) < 4:
        raise FileNotFoundError("licenses/zig/ must hold the zlib and zstd licenses")
    files += [(item, "zig/" + item.relative_to(folder).as_posix())
              for item in sorted((folder / "lib").rglob("*")) if item.is_file()]
    return files
def audit_windows_binaries(files: list[tuple[Path, str]]) -> None:
    for src, arc in files:
        if arc.lower().endswith(".exe"):
            data = src.read_bytes()
            found = [dll.decode() for dll in MINGW_DLLS if dll in data]
            if found:
                raise RuntimeError(f"{arc} was built with MinGW and needs {', '.join(found)}; build with MSVC")


def imported_dlls(data: bytes) -> set[str]:
    """The DLL names a PE file's import tables list (a byte scan: names are NUL-terminated)."""
    return {m.group(1).decode().lower()
            for m in re.finditer(rb"(?<![\w.\-])([A-Za-z0-9_\-.]{1,60}\.[dD][lL][lL])\x00", data)}


def audit_program_libraries(files: list[tuple[Path, str]]) -> None:
    """Every non-system DLL that a shipped program names must be shipped next to it."""
    shipped = {Path(arc).name.lower() for _, arc in files}
    for src, arc in files:
        if not arc.lower().endswith(".exe"):
            continue
        names = imported_dlls(src.read_bytes())
        missing = sorted(name for name in names
                         if name.encode() in LOCAL_DLLS + MSVC_RUNTIME_DLLS and name not in shipped)
        if missing:
            raise RuntimeError(f"{arc} needs {', '.join(missing)}, which the archive doesn't ship")


def find_msvc_redist(override: Path | None = None) -> Path:
    """Visual Studio's x64 Microsoft.VC14x.CRT folder (the newest one installed)."""
    if override is not None:
        if not (override / "vcruntime140.dll").is_file():
            raise FileNotFoundError(f"{override} has no vcruntime140.dll")
        return override
    candidates: list[Path] = []
    redist_env = os.environ.get("VCToolsRedistDir")
    if redist_env:
        candidates += sorted((Path(redist_env) / "x64").glob("Microsoft.VC14*.CRT"))
    if not candidates:
        roots: list[Path] = []
        vswhere = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / \
            "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
        if vswhere.is_file():
            out = subprocess.run([str(vswhere), "-latest", "-products", "*", "-property",
                                  "installationPath"], capture_output=True, text=True).stdout
            roots += [Path(line.strip()) for line in out.splitlines() if line.strip()]
        for base in (os.environ.get("ProgramFiles"), os.environ.get("ProgramFiles(x86)")):
            if base:
                roots += sorted((Path(base) / "Microsoft Visual Studio").glob("*/*"))
        for root in roots:
            candidates += (root / "VC" / "Redist" / "MSVC").glob("*/x64/Microsoft.VC14*.CRT")
    candidates = [c for c in candidates if (c / "vcruntime140.dll").is_file()]
    if not candidates:
        raise FileNotFoundError("Visual Studio's x64 C++ runtime (VC/Redist/MSVC/<ver>/x64/"
                                "Microsoft.VC14x.CRT) wasn't found; pass --msvc-redist <folder>")
    # Newest redist version: the folder two levels up is named like 14.44.35112.
    def version(c: Path) -> tuple[int, ...]:
        try:
            return tuple(int(x) for x in c.parent.parent.name.split("."))
        except ValueError:
            return ()
    return max(candidates, key=version)


def collect_msvc_runtime(files: list[tuple[Path, str]], redist: Path) -> list[tuple[Path, str]]:
    """The runtime DLLs the shipped programs import, from `redist`, for the archive's top level."""
    needed: set[str] = set()
    for src, arc in files:
        if arc.lower().endswith(".exe") and "/" not in arc:
            needed |= imported_dlls(src.read_bytes()) & {d.decode() for d in MSVC_RUNTIME_DLLS}
    out = []
    for name in sorted(needed):
        p = next((f for f in redist.iterdir() if f.name.lower() == name), None)
        if p is None:
            raise FileNotFoundError(f"{redist} has no {name}")
        out.append((p, p.name))
    return out


def check_output_folder(out_dir: Path) -> Path:
    """The archive's folder: never one of the owner's staged installs."""
    out_dir = out_dir.resolve()
    for protected in PROTECTED_DIRS:
        protected = protected.resolve()
        if out_dir == protected or protected in out_dir.parents:
            raise RuntimeError(f"Refusing to write into {protected}: it is a staged install")
    return out_dir


def collect_release_files() -> list[tuple[Path, str]]:
    exe = ".exe" if platform.system() == "Windows" else ""
    files: list[tuple[Path, str]] = [
        (MANIFEST_PATH, "recomplauncher.json"),
        (REPO_ROOT / "LICENSE", "LICENSE"),
        (REPO_ROOT / "docs" / "NETPLAY.md", "NETPLAY.md"),
    ]
    for name in (f"{program}{exe}" for program in PROGRAMS):
        p = BUILD_DIR / name
        if not p.is_file():
            raise FileNotFoundError(
                f"Missing built binary: {p}. Build the gp7-native, mp7-prepare and dolrecomp targets first."
            )
        files.append((p, name))
    # Libraries the host loads from its folder (none today: everything is linked in).
    for dll in LOCAL_DLLS:
        p = BUILD_DIR / dll.decode()
        if exe and p.is_file():
            files.append((p, p.name))

    # Point-and-click portable setup (Windows only).
    if exe:
        gui = BUILD_DIR / "MP7RecompPortable.exe"
        if not gui.is_file():
            raise FileNotFoundError(f"Missing built binary: {gui}. Build the mp7-setup-gui target.")
        files.append((gui, gui.name))

    # Bundle portable open-source static-recomp module SDK (zero game data) so
    # MP7RecompPrepare can compile gGP7E01_recomp and gGP7E01_overlays locally.
    dolphin_dir = REPO_ROOT / "lib" / "ModernGekko" / "vendor" / "dolphin"
    sdk_roots = [
        (dolphin_dir / "module-template", "recomp-sdk/module-template"),
        (dolphin_dir / "GXRuntime" / "include", "recomp-sdk/GXRuntime/include"),
        (dolphin_dir / "GXRuntime" / "src" / "core", "recomp-sdk/GXRuntime/src/core"),
        (dolphin_dir / "Source" / "Core" / "Core" / "PowerPC" / "StaticRecomp", "recomp-sdk/StaticRecomp"),
    ]
    for src_root, arc_prefix in sdk_roots:
        if not src_root.is_dir():
            raise FileNotFoundError(f"Missing recomp-sdk source directory: {src_root}")
        for item in sorted(src_root.rglob("*")):
            if item.is_file() and item.suffix.lower() in (".c", ".h", ".hpp", ".py", ".txt", ".cmake", ".in", ".exports"):
                rel = f"{arc_prefix}/{item.relative_to(src_root).as_posix()}"
                files.append((item, rel))

    files.append((REPO_ROOT / "config" / "overlay_patches.txt", "recomp-sdk/overlay_patches.txt"))
    # The shader seed: the game's GX pipeline states (no driver binaries, no game assets).
    # MP7NativeHost --precompile-shaders (run at the end of setup) compiles them so scenes
    # don't stutter the first time; the host looks in <exe dir>/ShaderSeed.
    # Windows only: the lists hold MSVC's struct layout, which GCC and Clang builds can't read.
    if platform.system() == "Windows":
        seed = sorted((REPO_ROOT / "config" / "ShaderSeed").glob("GP7E01.*uidcache"))
        if len(seed) != 2:
            raise FileNotFoundError("config/ShaderSeed must hold GP7E01.uidcache and GP7E01.uberuidcache")
        files += [(item, f"ShaderSeed/{item.name}") for item in seed]
    hook_list = REPO_ROOT / "config" / "hle_functions.txt"
    if hook_list.is_file():
        files.append((hook_list, "recomp-sdk/hle_functions.txt"))
    for region in OTHER_REGIONS:
        for name in (f"{region}_hle_functions.txt", f"{region}_overlay_patches.txt"):
            source = REPO_ROOT / "config" / "regions" / name
            if not source.is_file():
                raise FileNotFoundError(f"Missing {source}: run tools/generate_regions.py")
            files.append((source, f"recomp-sdk/regions/{name}"))

    sys_dir = BUILD_DIR / "Sys"
    if not sys_dir.is_dir():
        raise FileNotFoundError(f"Missing Sys/ directory: {sys_dir}")
    for item in sorted(sys_dir.rglob("*")):
        if item.is_file():
            rel = "Sys/" + item.relative_to(sys_dir).as_posix()
            files.append((item, rel))

    # Ensure our repo's settings files are the ones packaged in Sys/GameSettings/.
    for region in ("GP7E01", *OTHER_REGIONS):
        arc_name = f"Sys/GameSettings/{region}.ini"
        files = [(src, arc) for src, arc in files if arc != arc_name]
        files.append((REPO_ROOT / "config" / "GameSettings" / f"{region}.ini", arc_name))
    return files


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while chunk := f.read(1024 * 1024):
            h.update(chunk)
    return h.hexdigest()


def main() -> int:
    ap = argparse.ArgumentParser(description="Package a clean RecompLauncher release archive.")
    ap.add_argument("--version", required=True, help="Release version (e.g. 0.1.0)")
    zig = ap.add_mutually_exclusive_group(required=True)
    zig.add_argument("--zig", type=Path, metavar="FOLDER",
                     help=f"unpacked Zig {ZIG_VERSION} download for this system, to bundle")
    zig.add_argument("--no-zig", action="store_true",
                     help="leave the compiler out; players' setup then has to download it")
    ap.add_argument("--skip-schema", action="store_true", help="Skip online JSON schema check")
    ap.add_argument("--out-dir", type=Path, metavar="FOLDER",
                    help="where the archive goes (default dist/; never a staged install in dist/)")
    ap.add_argument("--msvc-redist", type=Path, metavar="FOLDER",
                    help="Windows: the x64 Microsoft.VC14x.CRT folder to take the C++ runtime from "
                         "(default: the newest Visual Studio install)")
    args = ap.parse_args()

    print("==> Validating recomplauncher.json")
    validate_manifest(skip_remote_schema=args.skip_schema)

    files = collect_release_files()
    if args.zig:
        files += collect_zig_files(args.zig)
    if platform.system() == "Windows":
        redist = find_msvc_redist(args.msvc_redist)
        runtime = collect_msvc_runtime(files, redist)
        print(f"  C++ runtime : {', '.join(arc for _, arc in runtime)} from {redist}")
        files += runtime
    audit_archive_entries([arc for _, arc in files])
    audit_windows_binaries(files)
    audit_program_libraries(files)

    out_dir = check_output_folder(args.out_dir or DIST_DIR)
    out_dir.mkdir(parents=True, exist_ok=True)
    ver = args.version.lstrip("v")
    sys_name = platform.system()
    arch = "arm64" if platform.machine().lower() in ("arm64", "aarch64") else "x64"

    if sys_name == "Windows":
        out_path = out_dir / f"MP7Recomp-v{ver}-Windows-{arch}.zip"
        with zipfile.ZipFile(out_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
            for src, arc in files:
                zf.write(src, arc)
        with zipfile.ZipFile(out_path, "r") as zf:
            audit_archive_entries(zf.namelist())
    else:
        os_tag = "macOS" if sys_name == "Darwin" else "Linux"
        out_path = out_dir / f"MP7Recomp-v{ver}-{os_tag}-{arch}.tar.xz"
        programs = {*PROGRAMS, "zig/zig"}

        def keep_runnable(info: tarfile.TarInfo) -> tarfile.TarInfo:
            info.uid = info.gid = 0  # not the build machine's account
            info.uname = info.gname = ""
            if info.isfile():  # not the checkout's modes either
                info.mode = 0o644
            if info.name in programs:
                info.mode |= stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH
            return info

        with tarfile.open(out_path, "w:xz") as tf:
            for src, arc in files:
                tf.add(src, arcname=arc, filter=keep_runnable)
        with tarfile.open(out_path, "r:xz") as tf:
            audit_archive_entries(tf.getnames())
            for info in tf:
                if info.name in programs and not info.mode & stat.S_IXUSR:
                    raise RuntimeError(f"{info.name} isn't executable in the archive")

    print(f"\n==> Packaged: {out_path}")
    print(f"    Size    : {out_path.stat().st_size:,} bytes")
    print(f"    SHA-256 : {sha256_file(out_path)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
