#!/usr/bin/env python3
"""Starts every minigame, board and menu by itself and checks that it runs natively.

Each entry gets its own hidden game with computers as all players, at full speed
and with --no-fallback. It ends when the game is back in the overlay menu, or at
the time limit. Nothing is pressed, so menus are only loaded, not used.

Results go to work/native-test/batch: summary.csv, and a log and pictures per
entry. play_native.py --list counts them too.

Usage:
    python tools/run_coverage_batch.py                 everything
    python tools/run_coverage_batch.py m701 w01        only these
    python tools/run_coverage_batch.py --jobs 4        fewer at once
    python tools/run_coverage_batch.py --native-io disc m701   with native disc reads
    python tools/run_coverage_batch.py --host native m701      on the native host (MP7NativeHost)
"""
from __future__ import annotations

import argparse
import csv
import os
import re
import shutil
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import play_native

FOLDER = play_native.FOLDER / "batch"
# Only in the overlay menu, not on the play checklist.
EXTRA = ["actman", "mde3", "meschk", "motchk", "results"]
FIELDS_PER_SECOND = 60
SETTINGS = "[Video]\nresolution=640x528\nbackend=Vulkan\nfullscreen=false\naspect_ratio={}\n"


def limit_for(entry: str) -> int:
    """Game seconds an entry may take."""
    if re.fullmatch(r"m7\d\d", entry):
        return 420
    return 900 if re.fullmatch(r"w\d\d", entry) else 60


NATIVE_HOST = False  # --host native
KEEP_CACHES = False  # --keep-caches
VIDEO_CACHE = play_native.FOLDER / "video-cache"  # shader caches copied into each entry


def run_entry(base: list, entry: str, seconds: int, aspect: str) -> dict:
    folder = FOLDER / entry
    shutil.rmtree(folder, ignore_errors=True)
    commands = folder / "control" / "commands"
    commands.mkdir(parents=True)
    user = folder / "user"
    (user / "GameSettings").mkdir(parents=True)
    (user / "config.ini").write_text(SETTINGS.format(aspect), encoding="utf-8")
    # The shader wait draws its progress, which crashes without a window.
    (user / "GameSettings" / "GP7E01.ini").write_text(
        "[Core]\nEmulationSpeed = 0\n[Video_Settings]\nWaitForShadersBeforeStarting = False\n",
        encoding="utf-8")
    (user / "Config").mkdir()
    # Otherwise an emulator warning waits for a click nobody can make.
    (user / "Config" / "Dolphin.ini").write_text(
        "[Interface]\nUsePanicHandlers = False\n", encoding="utf-8")
    # Bound to a device that doesn't exist, so keys pressed in other windows don't
    # reach the game (the headless window counts as focused).
    (user / "Config" / "GCPadNew.ini").write_text(
        "".join(f"[GCPad{n}]\nDevice = DInput/99/None\nMicrophone/Button = \n" for n in range(1, 5)),
        encoding="utf-8")
    (user / "Config" / "Logger.ini").write_text(
        "[Options]\nVerbosity = 2\nWriteToFile = True\n[Logs]\nMASTER_LOG = True\nMI = True\n"
        "POWERPC = True\nCORE = True\n", encoding="utf-8")
    (user / "Logs").mkdir()
    # The native host keeps its shader caches in <user>/Cache (as the runner and the
    # launcher's "Clear Shader Cache"; it was <user>/Video/Cache). A fresh folder
    # per entry would compile every shader again in all games at once, so each
    # starts from a copy of VIDEO_CACHE (fill it from any finished run's
    # user/Cache; nothing is written back).
    if NATIVE_HOST and VIDEO_CACHE.is_dir():
        shutil.copytree(VIDEO_CACHE, user / "Cache")

    log = FOLDER / f"{entry}.log"
    count = 0

    def send(text: str) -> None:
        nonlocal count
        count += 1
        part = commands / f"{count:04d}.part"
        part.write_text(text, encoding="utf-8")
        for attempt in range(40):
            try:
                os.replace(part, part.with_suffix(".txt"))
                return
            except PermissionError:  # a virus scanner has it open
                time.sleep(0.05)
            except FileNotFoundError:  # the game took the file away; skip the command
                return

    def fields() -> int:
        try:
            status = (folder / "control" / "status.txt").read_text(encoding="utf-8")
        except OSError:
            return 0
        found = re.search(r"^present_count=(\d+)", status, re.MULTILINE)
        return int(found[1]) if found else 0

    began = time.monotonic()
    with open(log, "w", encoding="utf-8") as output:
        if NATIVE_HOST:
            arguments = [*base, "--user-dir", user, "--start-at", entry, "--start-players", "0",
                         "--automation-dir", folder / "control", "--aspect", aspect]
        else:
            arguments = [*base, "--user-dir", user, "--headless", "--audio", "Null", "--no-mic",
                         "--no-fallback", "--start-at", entry, "--start-players", "0",
                         "--automation-dir", folder / "control"]
        process = subprocess.Popen(arguments, stdout=output, stderr=output)
        start = last = None
        changed = time.monotonic()
        pictures = 0
        result = ""
        while process.poll() is None:
            time.sleep(0.25)
            text = log.read_text(encoding="utf-8", errors="replace")
            now = fields()
            if now != last:
                last, changed = now, time.monotonic()
            if start is None and "start-at: " in text:
                start = now
            if time.monotonic() - changed > 120:
                result = "stuck"
                process.kill()
                break
            if start is None:
                if now > 150 * FIELDS_PER_SECOND:
                    result = "not started"
                    break
                continue
            played = (now - start) / FIELDS_PER_SECOND
            if played >= (pictures + 1) * max(5, seconds // 12):
                pictures += 1
                send(f"command=screenshot\npath={(folder / f'{pictures:02d}.png').as_posix()}\n")
            if len(re.findall(r"selmenudll\.rel.* linked at", text, re.IGNORECASE)) > 1:
                result = "finished"
                break
            if played >= seconds:
                result = "time limit"
                break
        if process.poll() is None:
            send("command=stop\n")
        try:
            code = process.wait(30)
        except subprocess.TimeoutExpired:
            process.kill()
            code = process.wait()
            result += ", didn't close"

    text = log.read_text(encoding="utf-8", errors="replace")
    missing = re.findall(r"not native: .*|\[overlays\] .* differs; .*", text)
    if missing:
        result = "missing code"
    elif not result or (result in ("finished", "time limit") and code != 0):
        result = f"ended with code {code}"
    overlays = [name.lower() for name in re.findall(r"\[overlays\] (\w+)\.rel.* linked at", text)]
    if result in ("finished", "time limit") and f"{entry}dll" not in overlays[2:]:
        result = "wrong overlay"
    counters = re.search(r"fallback=(\d+) .*jit_blocks=(\d+) hook_interp=(\d+)", text)
    warnings = 0
    for path in (user / "Logs").glob("*.log"):
        warnings += len(re.findall(r"Invalid (?:read|write)", path.read_text(errors="replace")))
    native = bool(counters) and counters.groups() == ("0", "0", "0")
    if NATIVE_HOST:
        # The native host has no interpreter: code without a native version ends
        # the run (exit code 3 or 4); an emulator alert is exit code 9.
        native = code == 0 and "[alert]" not in text and "no native code" not in text
        if "[alert]" in text:
            result = "alert"
    if KEEP_CACHES and NATIVE_HOST:
        # For tools/merge_shader_seed.py: the pipeline lists this entry recorded.
        for name in ("GP7E01.uidcache", "GP7E01.uberuidcache"):
            if (user / "Cache" / name).is_file():
                (folder / "Cache").mkdir(exist_ok=True)
                shutil.copy2(user / "Cache" / name, folder / "Cache" / name)
    if native and result in ("finished", "time limit"):
        # Only the log and the pictures are worth keeping.
        shutil.rmtree(user, ignore_errors=True)
        shutil.rmtree(folder / "control", ignore_errors=True)
    return {"entry": entry, "result": result,
            "native": "yes" if native else "no",
            "game_seconds": round(((last or 0) - (start or last or 0)) / FIELDS_PER_SECOND),
            "real_seconds": round(time.monotonic() - began), "bad_addresses": warnings,
            "overlays": " ".join(overlays[2:]), "missing": " | ".join(missing)}


def run_safely(base: list, entry: str, seconds: int, aspect: str) -> dict:
    try:
        return run_entry(base, entry, seconds, aspect)
    except OSError as error:
        return {"entry": entry, "result": f"script error: {error}", "native": "no",
                "game_seconds": 0, "real_seconds": 0, "bad_addresses": 0,
                "overlays": "", "missing": ""}


def main() -> int:
    global FOLDER
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("entries", nargs="*", help="overlay names; default: all")
    parser.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 4) * 3 // 8),
                        help="games at the same time, default %(default)s")
    parser.add_argument("--seconds", type=int, help="game time per entry, instead of the default")
    parser.add_argument("--board-seconds", type=int,
                        help="game time per board (w01-w10) only, instead of 900")
    parser.add_argument("--widescreen", action="store_true", help="run in 16:9")
    parser.add_argument("--native-io", metavar="PARTS",
                        help="replace console hardware too, as in the runner's option")
    parser.add_argument("--host", choices=("runner", "native"), default="runner",
                        help="runner (default) or native: MP7NativeHost with its renderer")
    parser.add_argument("--video", default="Vulkan",
                        help="renderer for --host native, default %(default)s")
    parser.add_argument("--keep-caches", action="store_true",
                        help="native host: keep each entry's pipeline lists in <folder>/<entry>/Cache "
                             "(input for tools/merge_shader_seed.py)")
    parser.add_argument("--folder", type=Path, help="for the results, default %(default)s",
                        default=FOLDER)
    options = parser.parse_args()
    FOLDER = options.folder.resolve()

    entries = options.entries or [*play_native.starts(), *EXTRA]
    global NATIVE_HOST, KEEP_CACHES
    KEEP_CACHES = options.keep_caches
    base = play_native.native_command()
    if not base:
        return 1
    if options.host == "native":
        NATIVE_HOST = True
        host = Path(base[0]).with_name("MP7NativeHost" + Path(base[0]).suffix)
        if not host.is_file():
            print(f"error: {host} is missing; build the target gp7-native", file=sys.stderr)
            return 1
        base = [host, *base[1:], "--video", options.video]
        base += ["--native-io", options.native_io or "all,audio", "--mute", "--no-mic"]
    elif options.native_io:
        base += ["--native-io", options.native_io]
    FOLDER.mkdir(parents=True, exist_ok=True)
    # Boards take longest, so they go first.
    entries.sort(key=lambda entry: -limit_for(entry))
    rows = []
    with ThreadPoolExecutor(options.jobs) as pool:
        def seconds_for(entry: str) -> int:
            if options.seconds:
                return options.seconds
            if options.board_seconds and re.fullmatch(r"w\d\d", entry):
                return options.board_seconds
            return limit_for(entry)

        runs = [pool.submit(run_safely, base, entry, seconds_for(entry),
                            "16:9" if options.widescreen else "4:3")
                for entry in entries]
        for run in runs:
            row = run.result()
            rows.append(row)
            print(f"{row['entry']:10} {row['result']:14} native={row['native']:3} "
                  f"{row['game_seconds']:4} s  {row['overlays']}"
                  + (f"  bad addresses: {row['bad_addresses']}" if row["bad_addresses"] else "")
                  + (f"\n           {row['missing']}" if row["missing"] else ""), flush=True)

    summary = FOLDER / ("summary.csv" if not options.entries else "summary-part.csv")
    with open(summary, "w", newline="", encoding="utf-8") as output:
        writer = csv.DictWriter(output, rows[0].keys())
        writer.writeheader()
        writer.writerows(rows)
    failed = [row["entry"] for row in rows
              if row["native"] != "yes" or row["result"] not in ("finished", "time limit")]
    print(f"\n{len(rows) - len(failed)} of {len(rows)} ran natively. Details: {summary}")
    if failed:
        print("Look at: " + " ".join(failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
