#!/usr/bin/env python3
"""Launch Mario Party 7 Recompiled (GUI launcher or direct runner).

Usage:
    python play.py              # Opens the MP7Recomp GUI launcher
    python play.py --direct     # Boots Mario Party 7 directly with Vulkan + Cubeb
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
    ap.add_argument("--direct", action="store_true", help="Skip GUI launcher and boot game directly")
    ap.add_argument("--graphics", default="Vulkan", help="Graphics backend for --direct (Vulkan, OpenGL, D3D, Null)")
    ap.add_argument("--audio", default="Cubeb", help="Audio backend for --direct (Cubeb, Null)")
    args, extra = ap.parse_known_args()

    exe = ".exe" if platform.system() == "Windows" else ""
    if not DIST_DIR.is_dir():
        print("dist/MP7Recomp not found. Run `python setup.py --disc path/to/mp7.iso` first.", file=sys.stderr)
        return 1

    (DIST_DIR / "user" / "Cache" / "Shaders").mkdir(parents=True, exist_ok=True)

    if args.direct:
        runner = DIST_DIR / f"MP7RecompRunner{exe}"
        mod_ext = ".dll" if platform.system() == "Windows" else (".dylib" if platform.system() == "Darwin" else ".so")
        cmd = [
            str(runner),
            "--module",
            str(DIST_DIR / f"gGP7E01_recomp{mod_ext}"),
            "--user-dir",
            str(DIST_DIR / "user"),
            "--graphics",
            args.graphics,
            "--audio",
            args.audio,
            *extra,
        ]
    else:
        cmd = [str(DIST_DIR / f"MP7Recomp{exe}"), *extra]

    return subprocess.call(cmd, cwd=DIST_DIR)


if __name__ == "__main__":
    raise SystemExit(main())
