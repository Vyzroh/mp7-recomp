#!/usr/bin/env python3
"""Plays the game on recompiled code only, and keeps track of what has run.

Starts the runner with the overlay library and --no-fallback. If the game needs
code that isn't recompiled, it stops and the address is printed. Afterwards this
prints which overlays have never run. docs/play-checklist.md says where to find
them in the game.

Everything goes to work/native-test. The first start can copy the save, the
controller setup and the settings from another user folder, which isn't changed.

Usage:
    python tools/play_native.py --from-user dist/MP7Recomp/user
    python tools/play_native.py              later starts
    python tools/play_native.py --list       only show what is left
    python tools/play_native.py --start-at "Catchy Tunes"   start at a minigame,
                                             board or menu; m701 works too
    python tools/play_native.py --start-at menu             pick it in the game
    python tools/play_native.py --starts     show everything --start-at knows
    python tools/play_native.py --fallback   keep playing after missing code
"""
from __future__ import annotations

import argparse
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
FOLDER = REPO_ROOT / "work" / "native-test"
GAME = REPO_ROOT / "work" / "game"
SUFFIX = ".exe" if sys.platform == "win32" else ""
LIBRARY = {"win32": ".dll", "darwin": ".dylib"}.get(sys.platform, ".so")
# No code path in the normal game loads these.
UNREACHABLE = {"selmenudll", "actmandll", "meschkdll", "motchkdll", "motchk2dll", "mde3dll",
               "resultsdll", "bootdll", "m787dll", "safdll", "sequencedll", "test8dll"}


def starts() -> dict[str, str]:
    """Overlay -> name, read from the play checklist."""
    text = (REPO_ROOT / "docs" / "play-checklist.md").read_text(encoding="utf-8")
    entries = re.findall(r"^- \[.\] \**(\w+?)(?:dll)?\**:? (.+)$", text, re.MULTILINE)
    return {overlay: name for overlay, name in entries
            if overlay not in ("filesel", "bdresult")  # not in the overlay menu
            and (GAME / "files" / "dll" / f"{overlay}dll.rel").is_file()}


def find_start(wanted: str) -> str | None:
    def plain(text: str) -> str:
        return re.sub(r"[^a-z0-9]", "", text.lower())

    if plain(wanted) == "menu":
        return "menu"
    found = []
    for overlay, name in starts().items():
        title = plain(re.sub(r"\(.*?\)", "", name))
        if plain(wanted) in (overlay, f"{overlay}dll", title):
            return overlay
        if plain(wanted) and plain(wanted) in title:
            found.append(overlay)
    return found[0] if len(found) == 1 else None


def copy_user(source: Path, target: Path) -> None:
    """Copies the save, the controller setup and the settings."""
    target.mkdir(parents=True, exist_ok=True)
    for item in ("GC", "Config", "config.ini"):
        if (source / item).is_dir():
            shutil.copytree(source / item, target / item, dirs_exist_ok=True)
        elif (source / item).is_file():
            shutil.copy2(source / item, target / item)


def native_command() -> list | None:
    """The runner with the game, the module and the overlay library."""
    runner = REPO_ROOT / "build" / "mg" / f"MP7RecompRunner{SUFFIX}"
    overlays = REPO_ROOT / "build" / "overlays" / "native" / f"gGP7E01_overlays{LIBRARY}"
    modules = sorted((REPO_ROOT / "build" / "mod" / "GP7E01").glob(f"*/gGP7E01_recomp{LIBRARY}"),
                     key=lambda path: path.stat().st_mtime)
    for path in (runner, overlays, GAME / "sys" / "main.dol"):
        if not path.is_file():
            print(f"error: {path} is missing", file=sys.stderr)
            return None
    if not modules:
        print("error: no recompiled module in build/mod; run setup.py", file=sys.stderr)
        return None
    return [runner, "--game", GAME, "--module", modules[-1], "--native-overlays", overlays]


def show_progress() -> None:
    seen, problems = set(), {}
    for log in sorted([*FOLDER.glob("*.log"), *FOLDER.glob("batch/*.log")]):
        text = log.read_text(encoding="utf-8", errors="replace")
        seen |= {name.lower() for name in
                 re.findall(r"\[overlays\] (\w+)\.rel(?: \(patched\))? linked at", text)}
        for line in re.findall(r"not native: .*|\[overlays\] .* differs; .*", text):
            problems[line] = log.name
    names = {path.stem.lower() for path in (GAME / "files" / "dll").glob("*.rel")} - UNREACHABLE
    left = sorted(names - seen)
    print(f"\nOverlays that have run: {len(names) - len(left)} of {len(names)}")
    if left:
        print("Left: " + ", ".join(name.removesuffix("dll") for name in left))
    for line, log in problems.items():
        print(f"Missing code ({log}): {line}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--from-user", type=Path, metavar="FOLDER",
                        help="copy save, controllers and settings from here, on the first start")
    parser.add_argument("--list", action="store_true", help="only show what is left")
    parser.add_argument("--start-at", metavar="NAME",
                        help="start at a minigame, board or menu, or at the overlay menu (menu)")
    parser.add_argument("--people", type=int, choices=range(9), default=1, metavar="0-8",
                        help="with --start-at: players who aren't computers, default 1")
    parser.add_argument("--starts", action="store_true", help="show what --start-at knows")
    parser.add_argument("--fallback", action="store_true",
                        help="don't stop at missing code; a report of it goes to user/Logs")
    options, extra = parser.parse_known_args()
    if options.list:
        show_progress()
        return 0
    if options.starts:
        for overlay, name in starts().items():
            print(f"{overlay:10} {name}")
        return 0
    start = find_start(options.start_at) if options.start_at else None
    if options.start_at and not start:
        print(f"error: '{options.start_at}' isn't one entry; see --starts", file=sys.stderr)
        return 1

    command = native_command()
    if not command:
        return 1

    user = FOLDER / "user"
    if options.from_user and user.exists():
        print(f"{user} already exists, so nothing was copied")
    elif options.from_user:
        if not options.from_user.is_dir():
            print(f"error: no folder {options.from_user}", file=sys.stderr)
            return 1
        copy_user(options.from_user, user)
    if start:
        # A direct start never loads a save file, so keep it away from the real one.
        # It doesn't create that folder either: --from-user only fills a new one.
        copy_user(user, FOLDER / "start-user")
        user = FOLDER / "start-user"
    user.mkdir(parents=True, exist_ok=True)

    name = time.strftime("%Y-%m-%d_%H%M%S")
    command = [*command, "--user-dir", user,
               *(["--coverage-report", f"{name}.csv"] if options.fallback else ["--no-fallback"]),
               *(["--start-at", start, "--start-players", str(options.people)] if start else []),
               *extra]
    with open(FOLDER / f"{name}.log", "w", encoding="utf-8") as log:
        code = subprocess.run(command, stdout=log, stderr=log).returncode
    if start and code == 5:
        print("The game was closed before it got there.")
    elif code == 4:
        misses = sorted((user / "Logs").glob("native-miss-*.txt"))
        print(f"The game reached code that isn't recompiled: {misses[-1] if misses else user / 'Logs'}")
    elif code not in (0, 4):
        print(f"The game ended with code {code:#x}. Log: {FOLDER / (name + '.log')}")
    show_progress()
    return code


if __name__ == "__main__":
    sys.exit(main())
