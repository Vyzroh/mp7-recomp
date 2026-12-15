#!/usr/bin/env python3
"""Run a replay script on a clean profile, or compare two replay results.

  replay_run.py run <script> <out-folder> [--runner EXE] [--module DLL] [-- extra runner args]
  replay_run.py compare <folder-a> <folder-b>

Results hold screenshots and audio from the game, so keep them under work/.
"""
import argparse
import csv
import hashlib
import shutil
import subprocess
import sys
import wave
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PAGE = 0x10000
CONFIG = """[Video]
resolution=640x528
backend=Vulkan
aspect_ratio=4:3
fullscreen=false
"""


def run(args):
    out = Path(args.out).resolve()
    if out.exists():
        if not (out / "checkpoints.csv").exists() and any(out.iterdir()):
            sys.exit(f"{out} isn't a replay result folder; refusing to replace it")
        shutil.rmtree(out)
    user = out / "user"
    user.mkdir(parents=True)
    (user / "config.ini").write_text(CONFIG)
    exe = ".exe" if sys.platform == "win32" else ""
    runner = Path(args.runner) if args.runner else ROOT / f"build/mg/MP7RecompRunner{exe}"
    module = Path(args.module) if args.module else Path(
        (ROOT / "build/mod/GP7E01/active-module.txt").read_text().strip())
    command = [str(runner), "--game", str(ROOT / "work/game"), "--module", str(module),
               "--user-dir", str(user), "--mute", "--no-mic", "--no-mods",
               "--replay", str(Path(args.script).resolve()), "--replay-out", str(out),
               *args.extra]
    with open(out / "run.log", "w") as log:
        code = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT,
                              timeout=args.timeout).returncode
    text = (out / "run.log").read_text(errors="replace")
    finished = "replay: finished" in text
    print(f"exit={code & 0xFFFFFFFF:#x} finished={finished}")
    for line in text.splitlines():
        if line.startswith(("replay:", "[coverage] distinct", "[staticrecomp] shutdown")):
            print(line)
    return 0 if finished else 1


def rows(folder, name):
    with open(Path(folder) / name, newline="") as f:
        return list(csv.reader(f))


def audio(folder, kind):
    found = sorted(Path(folder).glob(f"user/Dump/Audio/*{kind}*.wav"))
    result = b""
    for path in found:
        with wave.open(str(path)) as w:
            result += w.readframes(w.getnframes())
    return result


def compare(args):
    a, b = rows(args.a, "checkpoints.csv"), rows(args.b, "checkpoints.csv")
    pa, pb = rows(args.a, "pages.csv"), rows(args.b, "pages.csv")
    same = len(a) == len(b)
    if not same:
        print(f"different checkpoint counts: {len(a) - 1} and {len(b) - 1}")
    for i, (x, y) in enumerate(zip(a[1:], b[1:])):
        if x != y:
            same = False
            fields = [n for n, u, v in zip(a[0], x, y) if u != v]
            pages = [k for k, (u, v) in enumerate(zip(pa[i][1:], pb[i][1:])) if u != v]
            print(f"first RAM difference at field {x[0]}: {', '.join(fields)}; "
                  f"{len(pages)} pages, " + " ".join(f"{0x80000000 + p * PAGE:#x}" for p in pages[:12]))
            break
    else:
        print(f"RAM and ARAM match at all {min(len(a), len(b)) - 1} checkpoints")
    names = sorted({p.name for d in (args.a, args.b) for p in Path(d).glob("*.png")})
    differ = []
    for n in names:
        digests = {hashlib.sha1(p.read_bytes()).hexdigest() if (p := Path(d) / n).exists() else None
                   for d in (args.a, args.b)}
        if len(digests) > 1:
            differ.append(n)
    print(f"screenshots: {len(names) - len(differ)} of {len(names)} identical"
          + (f"; differ: {' '.join(differ)}" if differ else ""))
    for kind in ("dsp", "dtk"):
        x, y = audio(args.a, kind), audio(args.b, kind)
        # The game runs on for a moment after the script ends, so only the
        # shared length minus one second counts.
        n = max(0, min(len(x), len(y)) - 32000 * 4)
        if n == 0:
            print(f"audio {kind}: nothing to compare")
            continue
        if x[:n] == y[:n]:
            print(f"audio {kind}: {n / 4:.0f} samples identical")
        else:
            at = next(k for k in range(0, n, 4) if x[k:k + 4] != y[k:k + 4]) // 4
            print(f"audio {kind}: first difference at sample {at}")
            same = False
    return 0 if same and not differ else 1


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="mode", required=True)
    r = sub.add_parser("run")
    r.add_argument("script")
    r.add_argument("out")
    r.add_argument("--runner")
    r.add_argument("--module")
    r.add_argument("--timeout", type=int, default=1800)
    r.add_argument("extra", nargs="*")
    c = sub.add_parser("compare")
    c.add_argument("a")
    c.add_argument("b")
    args = p.parse_args()
    return run(args) if args.mode == "run" else compare(args)


if __name__ == "__main__":
    sys.exit(main())
