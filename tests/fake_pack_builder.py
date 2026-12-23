#!/usr/bin/env python3
"""Tiny fake MP7RecompPrepare speaking the --pack-status and --build-packs protocol.

For tests and UI screenshots only (never shipped). Controlled via environment variables:
  FAKE_PACK_READY=59           ready count (default 59)
  FAKE_PACK_TOTAL=129          total count (default 129)
  FAKE_PACK_ETA_FULL=720       eta_full seconds (default 720)
  FAKE_PACK_ETA_BG=2700        eta_background seconds (default 2700)
  FAKE_PACK_ETA_MINI=10        eta_median_minigame seconds (default 10)
  FAKE_PACK_MODE=normal        normal | fail | die | slow_need | copy_on_need
  FAKE_PACK_STEP_MS=400        ms per emitted progress line in --build-packs
  FAKE_PACK_NEED_DELAY_MS=1500 ms before answering `need <rel>`
  FAKE_PACK_SOURCE_DIR=<dir>   optional directory to copy real pack dll+.version from on `need`
  FAKE_PACK_LOG=<file>         optional file to append received commands to
"""
import os
import shutil
import sys
import threading
import time
from pathlib import Path


def env_int(name: str, default: int) -> int:
    try:
        return int(os.environ.get(name, str(default)))
    except ValueError:
        return default


def log_cmd(msg: str) -> None:
    path = os.environ.get("FAKE_PACK_LOG")
    if path:
        with open(path, "a", encoding="utf-8") as f:
            f.write(msg + "\n")


def emit(line: str) -> None:
    sys.stdout.write(line + "\n")
    sys.stdout.flush()


def copy_real_pack(data_dir: Path, rel: str) -> bool:
    src_dir = os.environ.get("FAKE_PACK_SOURCE_DIR")
    if not src_dir:
        return False
    stem = Path(rel).stem.lower()
    src_packs = Path(src_dir)
    ext = ".dll" if os.name == "nt" else (".dylib" if sys.platform == "darwin" else ".so")
    dst_root = data_dir / "StaticRecompModules"
    dst_packs = None
    for d in dst_root.glob("g*_packs"):
        dst_packs = d
        break
    if dst_packs is None:
        dst_packs = dst_root / "gGP7E01_packs"
    dst_packs.mkdir(parents=True, exist_ok=True)
    dll = src_packs / f"{stem}{ext}"
    ver = src_packs / f"{stem}.version"
    if dll.is_file() and ver.is_file():
        shutil.copy2(dll, dst_packs / dll.name)
        shutil.copy2(ver, dst_packs / ver.name)
        return True
    return False


def main() -> int:
    args = sys.argv[1:]
    data_dir = Path(".")
    pack_status = False
    build_packs = False
    first_need = None
    i = 0
    while i < len(args):
        a = args[i]
        if a == "--data" and i + 1 < len(args):
            data_dir = Path(args[i + 1])
            i += 2
        elif a == "--pack-status":
            pack_status = True
            i += 1
        elif a == "--build-packs":
            build_packs = True
            i += 1
        elif a == "--need" and i + 1 < len(args):
            first_need = args[i + 1]
            i += 2
        elif a in ("--jobs",) and i + 1 < len(args):
            i += 2
        else:
            i += 1

    ready = env_int("FAKE_PACK_READY", 59)
    total = env_int("FAKE_PACK_TOTAL", 129)
    eta_full = env_int("FAKE_PACK_ETA_FULL", 720)
    eta_bg = env_int("FAKE_PACK_ETA_BG", 2700)
    eta_mini = env_int("FAKE_PACK_ETA_MINI", 10)
    mode = os.environ.get("FAKE_PACK_MODE", "normal")
    step_ms = env_int("FAKE_PACK_STEP_MS", 400)
    need_delay_ms = env_int("FAKE_PACK_NEED_DELAY_MS", 1500)

    if pack_status:
        emit(f"ready {ready}")
        emit(f"total {total}")
        emit(f"missing_boards 0")
        emit(f"missing_minigames {max(0, total - ready)}")
        emit(f"eta_full {eta_full}")
        emit(f"eta_background {eta_bg}")
        emit(f"eta_median_minigame {eta_mini}")
        emit(f"eta_largest_minigame {eta_mini * 2 if eta_mini >= 0 else -1}")
        return 0

    if not build_packs:
        return 1

    log_cmd(f"start mode={mode} first_need={first_need or ''}")

    if mode == "die":
        time.sleep(0.15)
        return 7

    stop_event = threading.Event()
    need_queue = []
    need_lock = threading.Lock()
    if first_need:
        need_queue.append(first_need)

    def stdin_reader():
        for raw in sys.stdin:
            line = raw.strip()
            log_cmd(f"stdin:{line}")
            if line == "quit":
                stop_event.set()
                return
            if line.startswith("need "):
                rel = line[5:].strip()
                with need_lock:
                    need_queue.append(rel)
            elif line == "background":
                emit(f"eta {eta_bg}")
            elif line == "full":
                emit(f"eta {eta_full}")
        stop_event.set()

    t = threading.Thread(target=stdin_reader, daemon=True)
    t.start()

    if mode == "fail":
        emit(f"pack {ready} {total} m701DLL.rel")
        emit(f"eta {eta_full}")
        time.sleep(max(0.05, step_ms / 1000.0))
        emit("pack-failed m702DLL.rel compiler exited with code 1")
        emit("pack-failed m703DLL.rel out of disk space")
        return 7

    done = ready
    emit(f"pack {done} {total} m700DLL.rel")
    emit(f"eta {eta_full}")

    while not stop_event.is_set():
        rel = None
        with need_lock:
            if need_queue:
                rel = need_queue.pop(0)
        if rel is not None:
            log_cmd(f"handling_need:{rel}")
            if stop_event.wait(need_delay_ms / 1000.0):
                break
            if mode == "fail_need":
                emit(f"pack-failed {rel} simulated failure")
                continue
            if mode == "die_need":
                return 7
            copy_real_pack(data_dir, rel)
            done = min(total, done + 1)
            emit(f"pack {done} {total} {rel}")
            continue

        if mode in ("slow_need", "copy_on_need", "fail_need", "die_need"):
            stop_event.wait(0.05)
            continue

        if stop_event.wait(step_ms / 1000.0):
            break
        if done < total:
            done += 1
            rem = max(0, total - done)
            cur_eta = int(eta_full * rem / max(1, total - ready))
            emit(f"pack {done} {total} m{700 + (done % 90)}DLL.rel")
            emit(f"eta {cur_eta}")
        else:
            emit("packs-ready")
            return 0

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
