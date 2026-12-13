#!/usr/bin/env python3
"""Launch Mario Party 7 Recompiled (GUI launcher, direct local 1-4P/8P, or Online Netplay).

Usage:
    python play.py                              # Opens the MP7Recomp GUI launcher
    python play.py --direct                     # Boots directly (local 1-4P / 8P)
    python play.py --host [--port 2626]         # Host an online Netplay lobby
    python play.py --join <ip> [--port 2626]    # Join an online Netplay lobby
"""
from __future__ import annotations

import argparse
import platform
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent
DIST_DIR = REPO_ROOT / "dist" / "MP7Recomp"


def main() -> int:
    ap = argparse.ArgumentParser(description="Launch Mario Party 7 Recompiled.")
    ap.add_argument("--direct", action="store_true", help="Skip GUI launcher and boot directly (local 1-4P/8P)")
    ap.add_argument("--host", action="store_true", help="Host an online Mario Party 7 Netplay lobby")
    ap.add_argument("--join", metavar="HOST_IP", help="Join an online Mario Party 7 Netplay lobby")
    ap.add_argument("--port", type=int, default=2626, help="Netplay UDP port (default: 2626)")
    ap.add_argument("--name", default="Player", help="Netplay display nickname")
    ap.add_argument("--buffer", default="auto", help="Netplay input buffer: auto or 1-20 (default: auto)")
    ap.add_argument("--graphics", default="Vulkan", help="Graphics backend for direct/netplay (Vulkan, OpenGL, Null)")
    ap.add_argument("--audio", default="Cubeb", help="Audio backend for direct/netplay (Cubeb, Null)")
    args, extra = ap.parse_known_args()

    exe = ".exe" if platform.system() == "Windows" else ""
    if not DIST_DIR.is_dir():
        print("dist/MP7Recomp not found. Run `python setup.py --disc path/to/mp7.iso` first.", file=sys.stderr)
        return 1

    (DIST_DIR / "user" / "Cache" / "Shaders").mkdir(parents=True, exist_ok=True)
    runner = DIST_DIR / f"MP7RecompRunner{exe}"
    mod_ext = ".dll" if platform.system() == "Windows" else (".dylib" if platform.system() == "Darwin" else ".so")
    module = DIST_DIR / f"gGP7E01_recomp{mod_ext}"

    if args.host or args.join:
        cmd = [
            str(runner),
            "--user-dir",
            str(DIST_DIR / "user"),
            "--graphics",
            args.graphics,
            "--audio",
            args.audio,
            "--netplay-port",
            str(args.port),
            "--nickname",
            args.name,
            "--buffer",
            args.buffer,
        ]
        if module.is_file():
            cmd.extend(["--module", str(module)])
        else:
            cmd.append("--allow-interpreter")
        if args.host:
            cmd.append("--netplay-host")
        else:
            cmd.extend(["--netplay-join", args.join])
        cmd.extend(extra)
    elif args.direct:
        cmd = [
            str(runner),
            "--user-dir",
            str(DIST_DIR / "user"),
            "--graphics",
            args.graphics,
            "--audio",
            args.audio,
        ]
        if module.is_file():
            cmd.extend(["--module", str(module)])
        else:
            cmd.append("--allow-interpreter")
        cmd.extend(extra)
    else:
        cmd = [str(DIST_DIR / f"MP7Recomp{exe}"), *extra]

    return subprocess.call(cmd, cwd=DIST_DIR)


if __name__ == "__main__":
    raise SystemExit(main())
