#!/usr/bin/env python3
"""Package a clean, zero-game-data RecompLauncher release archive.

Produces:
    dist/MP7Recomp-v<version>-Windows-x64.zip  (on Windows)
    dist/MP7Recomp-v<version>-Linux-x64.tar.xz (on Linux)

Every archive places `recomplauncher.json` at the top level alongside the
portable binaries (`MP7Recomp`, `MP7RecompRunner`, `MP7RecompPrepare`, `Sys/`,
and on Windows the `MP7RecompPortable` point-and-click setup).
The C compiler that players' setup needs (Zig) is bundled in `zig/`, so that setup
works offline. Strictly excludes any disc image, DOL/REL, extracted `Game/`, compiled
game code (`gGP7E01_recomp.*`, `gGP7E01_overlays.*`), or `recompdata/`.

Usage:
    python tools/package_release.py --version 0.1.0 --zig path/to/unpacked/zig
"""
from __future__ import annotations

import argparse
import hashlib
import json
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
FORBIDDEN_STEMS = {"ggp7e01_recomp", "ggp7e01_overlays"}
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
        if any(bad in parts_lower for bad in ("game", "recompdata", "user", "work")):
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


def collect_release_files() -> list[tuple[Path, str]]:
    exe = ".exe" if platform.system() == "Windows" else ""
    files: list[tuple[Path, str]] = [
        (MANIFEST_PATH, "recomplauncher.json"),
        (REPO_ROOT / "LICENSE", "LICENSE"),
    ]
    for name in (
        f"MP7Recomp{exe}",
        f"MP7RecompRunner{exe}",
        f"MP7RecompPrepare{exe}",
        f"dolrecomp{exe}",
    ):
        p = BUILD_DIR / name
        if not p.is_file():
            raise FileNotFoundError(
                f"Missing built binary: {p}. Run `python setup.py` first."
            )
        files.append((p, name))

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
    hook_list = REPO_ROOT / "config" / "hle_functions.txt"
    if hook_list.is_file():
        files.append((hook_list, "recomp-sdk/hle_functions.txt"))

    sys_dir = BUILD_DIR / "Sys"
    if not sys_dir.is_dir():
        raise FileNotFoundError(f"Missing Sys/ directory: {sys_dir}")
    for item in sorted(sys_dir.rglob("*")):
        if item.is_file():
            rel = "Sys/" + item.relative_to(sys_dir).as_posix()
            files.append((item, rel))

    # Ensure our repo's GP7E01.ini is the one packaged in Sys/GameSettings/.
    ini_override = REPO_ROOT / "config" / "GameSettings" / "GP7E01.ini"
    files = [(src, arc) for src, arc in files if arc != "Sys/GameSettings/GP7E01.ini"]
    files.append((ini_override, "Sys/GameSettings/GP7E01.ini"))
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
    args = ap.parse_args()

    print("==> Validating recomplauncher.json")
    validate_manifest(skip_remote_schema=args.skip_schema)

    files = collect_release_files()
    if args.zig:
        files += collect_zig_files(args.zig)
    audit_archive_entries([arc for _, arc in files])
    audit_windows_binaries(files)

    DIST_DIR.mkdir(parents=True, exist_ok=True)
    ver = args.version.lstrip("v")
    sys_name = platform.system()
    arch = "arm64" if platform.machine().lower() in ("arm64", "aarch64") else "x64"

    if sys_name == "Windows":
        out_path = DIST_DIR / f"MP7Recomp-v{ver}-Windows-{arch}.zip"
        with zipfile.ZipFile(out_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
            for src, arc in files:
                zf.write(src, arc)
        with zipfile.ZipFile(out_path, "r") as zf:
            audit_archive_entries(zf.namelist())
    else:
        os_tag = "macOS" if sys_name == "Darwin" else "Linux"
        out_path = DIST_DIR / f"MP7Recomp-v{ver}-{os_tag}-{arch}.tar.xz"
        programs = {"MP7Recomp", "MP7RecompRunner", "MP7RecompPrepare", "dolrecomp", "zig/zig"}

        def keep_runnable(info: tarfile.TarInfo) -> tarfile.TarInfo:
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
