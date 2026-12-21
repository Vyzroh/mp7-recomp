#!/usr/bin/env python3
"""Performance matrix for MP7NativeHost: scenes x GPU/backend x resolution x CPU/power profile.

Method copied from the PS2 port's AMD notes: CPU affinity + Windows "maximum processor state"
approximate a laptop/low-end CPU, the Ryzen's 2-CU RDNA2 iGPU (--gpu radeon) stands in for a weak AMD GPU.

usage: python tools/perf_matrix.py run [--budget-min 150] [--only PHASE,...] [--reps 2] [--list]
       python tools/perf_matrix.py report            # rebuild summary.csv, cells.csv, tables.md from runs.jsonl
       python tools/perf_matrix.py restore           # put the original power scheme back by hand

Each run writes work/perf/matrix/<run>.log and one line of runs.jsonl. Power settings are applied to a
COPY of the active power scheme only for the run (never to the user's scheme); the original GUID is in
work/perf/matrix/ORIGINAL_SCHEME.txt. Measures only after the scene was reached (start-at line)
plus one profile window; the host prints [profile] windows (GP7_PROFILE) every 5 s.
"""
import argparse
import atexit
import csv
import ctypes
import json
import os
import re
import signal
import statistics
import subprocess
import sys
import time
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(Path(__file__).resolve().parent))
from profile_summary import parse_profile_lines  # noqa: E402

OUT = REPO / "work" / "perf" / "matrix"
HOST = REPO / "build" / "mg" / "MP7NativeHost.exe"
OVERLAYS = REPO / "build" / "overlays" / "native" / "gGP7E01_overlays.dll"
GAME = REPO / "work" / "game"
ROUTE = Path.home() / ".claude" / "orca-route.mjs"
RES = {"1x": "640x528", "2x": "1280x720", "3x": "1920x1080"}
BACKENDS = {"vulkan": "Vulkan", "d3d12": "D3D12", "d3d11": "D3D"}

# name: (affinity mask or None, {powercfg alias: AC value}, pass --allow-power-throttling, force EcoQoS)
BATTERY = {"PROCTHROTTLEMIN": 5, "PROCTHROTTLEMAX": 35, "PERFEPP": 100, "CPMINCORES": 10, "PERFBOOSTMODE": 0}
PROFILES = {
    "full": (None, {}, False, False),
    "laptop6c": (0xFFF, {"PROCTHROTTLEMIN": 5, "PROCTHROTTLEMAX": 55}, False, False),
    "lowend4c": (0xF0, {"PROCTHROTTLEMIN": 5, "PROCTHROTTLEMAX": 55}, False, False),
    "battery_saver": (0xFFF, BATTERY, False, False),
    "ecoqos": (0xFFF, BATTERY, True, True),
    "ecoqos_optout": (0xFFF, BATTERY, False, False),
}
# scene: (--start-at or None, host --seconds, windows skipped after the scene is reached / after start)
SCENES = {
    "boot": (None, 45, 2),
    "w01": ("w01", 90, 1),
    "m701": ("m701", 75, 1),
    "m751": ("m751", 75, 1),
    "m789": ("m789", 75, 1),
}


def module_dll():
    active = (REPO / "build/mod/GP7E01/active-module.txt").read_text().strip()
    newest = max((REPO / "build/mod/GP7E01").glob("*/gGP7E01_recomp.dll"), key=lambda p: p.stat().st_mtime)
    return newest if newest.exists() else Path(active)


def cell(scene, gpu, backend, res, profile="full", shader="hybrid", cap=60):
    return dict(scene=scene, gpu=gpu, backend=backend, res=res, profile=profile, shader=shader, cap=cap)


def build_trim():
    """Owner's trimmed plan (2026-12-20): w01 and m751 only, one run per cell, everything on the iGPU."""
    sc = ("w01", "m751")
    profs = ("laptop6c", "lowend4c", "battery_saver", "ecoqos", "ecoqos_optout")
    return [
        ("T1_profiles", [cell(s, "radeon", "vulkan", "1x", p) for s in sc for p in profs]),
        ("T2_d3d12", [cell(s, "radeon", "d3d12", "1x") for s in sc]),
        ("T3_res2x", [cell(s, "radeon", "vulkan", "2x") for s in sc]),
        ("T4_async_cap", [cell("w01", "radeon", "vulkan", "1x", "lowend4c", "async_skip"),
                          cell("w01", "radeon", "vulkan", "1x", "lowend4c", "hybrid", 30)]),
    ]


def build_matrix():
    """Phases in priority order; if the budget runs out the later ones are dropped."""
    scenes = list(SCENES)
    phases = []
    phases.append(("P1_ref", [cell(s, g, "vulkan", "1x") for g in ("nvidia", "radeon") for s in scenes]))
    p2 = [cell(s, "radeon", "vulkan", "1x", p) for s in ("w01", "m751")
          for p in ("laptop6c", "lowend4c", "battery_saver", "ecoqos", "ecoqos_optout")]
    p2 += [cell(s, "radeon", "vulkan", "1x", "laptop6c") for s in ("boot", "m701", "m789")]
    phases.append(("P2_profiles", p2))
    phases.append(("P3_res", [cell(s, "radeon", "vulkan", "2x") for s in scenes]))
    p4 = [cell(s, "radeon", "d3d12", "1x") for s in scenes]
    p4 += [cell(s, "radeon", "d3d12", "2x") for s in ("w01", "m751")]
    phases.append(("P4_d3d12", p4))
    phases.append(("P5_d3d11", [cell(s, "radeon", "d3d11", "1x") for s in ("boot", "w01", "m751")]))
    phases.append(("P6_async", [cell("m751", "radeon", "vulkan", "1x", "full", "async_skip")]))
    return phases


def cell_id(c):
    return "{scene}_{gpu}-{backend}-{res}-{profile}-{shader}".format(**c) + ("-cap30" if c.get("cap") == 30 else "")


def user_dir(c):
    name = "user-nvidia" if c["gpu"] == "nvidia" else "user-radeon"
    if c["gpu"] == "radeon" and c["backend"] != "vulkan":
        name += "-" + c["backend"]
    return REPO / "work" / "perf" / name


# ---------------------------------------------------------------------------------- power plan

ORIGINAL = None
COPIES = []


def powercfg(*args):
    r = subprocess.run(["powercfg", *args], capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError(f"powercfg {' '.join(args)}: {r.stdout}{r.stderr}")
    return r.stdout


GUID = re.compile(r"[0-9a-fA-F]{8}-(?:[0-9a-fA-F]{4}-){3}[0-9a-fA-F]{12}")


def active_guid():
    return GUID.search(powercfg("/getactivescheme")).group(0).lower()


def restore_power():
    for guid in list(COPIES):
        try:
            if ORIGINAL and active_guid() == guid:
                powercfg("/setactive", ORIGINAL)
        except Exception as e:  # noqa: BLE001
            print("restore: setactive failed:", e)
        try:
            powercfg("/delete", guid)
            COPIES.remove(guid)
        except Exception as e:  # noqa: BLE001
            print("restore: delete failed:", e)
    try:
        if ORIGINAL and active_guid() != ORIGINAL:
            powercfg("/setactive", ORIGINAL)
    except Exception as e:  # noqa: BLE001
        print("restore: final setactive failed:", e)


def apply_power(settings):
    """Duplicate the active scheme, set AC values on the copy, activate it. Returns the copy's GUID."""
    out = powercfg("/duplicatescheme", ORIGINAL)
    guid = GUID.search(out).group(0).lower()
    COPIES.append(guid)
    (OUT / "ACTIVE_COPY.txt").write_text(guid)
    for alias, value in settings.items():
        powercfg("/setacvalueindex", guid, "SUB_PROCESSOR", alias, str(value))
    powercfg("/setactive", guid)
    return guid


def drop_power(guid):
    powercfg("/setactive", ORIGINAL)
    powercfg("/delete", guid)
    COPIES.remove(guid)


# ---------------------------------------------------------------------------------- windows api

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
ntdll = ctypes.WinDLL("ntdll")


class FILETIME(ctypes.Structure):
    _fields_ = [("lo", ctypes.c_uint32), ("hi", ctypes.c_uint32)]


def ft(x):
    return ((x.hi << 32) | x.lo) / 1e7


def system_times():
    i, k, u = FILETIME(), FILETIME(), FILETIME()
    k32.GetSystemTimes(ctypes.byref(i), ctypes.byref(k), ctypes.byref(u))
    return ft(i), ft(k) + ft(u)  # idle, total (kernel includes idle)


def process_cpu_seconds(handle):
    c, e, k, u = FILETIME(), FILETIME(), FILETIME(), FILETIME()
    k32.GetProcessTimes(ctypes.c_void_p(handle), ctypes.byref(c), ctypes.byref(e), ctypes.byref(k), ctypes.byref(u))
    return ft(k) + ft(u)


class PPT(ctypes.Structure):
    _fields_ = [("Version", ctypes.c_ulong), ("ControlMask", ctypes.c_ulong), ("StateMask", ctypes.c_ulong)]


def force_ecoqos(handle):
    s = PPT(1, 1, 1)  # PROCESS_POWER_THROTTLING_EXECUTION_SPEED on
    ok = k32.SetProcessInformation(ctypes.c_void_p(handle), 4, ctypes.byref(s), ctypes.sizeof(s))
    return bool(ok)


# ---------------------------------------------------------------------------------- one run

def builds_none():
    try:
        out = subprocess.run(["node", str(ROUTE), "status"], capture_output=True, text=True, timeout=60).stdout
    except Exception:  # noqa: BLE001
        return True, "status unavailable"
    m = re.search(r"^builds\s+(.*)$", out, re.M)
    return (m is None or m.group(1).strip().startswith("none")), (m.group(1).strip() if m else "?")


def wait_for_no_build(log):
    waited = 0
    while True:
        ok, what = builds_none()
        if ok:
            return waited
        if waited == 0:
            print(f"  build running ({what}); waiting", flush=True)
        time.sleep(20)
        waited += 20
        if waited > 3600:
            return waited


def write_config(c, user):
    user.mkdir(parents=True, exist_ok=True)
    ini = user / "config.ini"
    keys = {"resolution": RES[c["res"]], "backend": BACKENDS[c["backend"]], "fullscreen": "false",
            "shader_mode": c["shader"], "vsync": "false"}  # frame_rate_cap comes from the flag
    lines = ini.read_text().splitlines() if ini.exists() else ["[Video]"]
    seen = set()
    for i, line in enumerate(lines):
        key = line.split("=", 1)[0].strip()
        if "=" in line and key in keys:
            lines[i] = f"{key}={keys[key]}"
            seen.add(key)
    at = lines.index("[Video]") + 1 if "[Video]" in lines else 0
    for key, value in keys.items():
        if key not in seen:
            lines.insert(at, f"{key}={value}")
    ini.write_text("\n".join(lines) + "\n")


def run_one(c, run_name, extra=(), measured=True):
    scene_arg, seconds, _skip = SCENES[c["scene"]]
    aff, power, allow, force = PROFILES[c["profile"]]
    user = user_dir(c)
    write_config(c, user)
    log = OUT / f"{run_name}.log"
    waited = wait_for_no_build(log)
    cmd = [str(HOST), "--game", str(GAME), "--module", str(module_dll()), "--native-overlays", str(OVERLAYS),
           "--user-dir", str(user), "--video", BACKENDS[c["backend"]],
           "--gpu", "0" if c["gpu"] == "nvidia" else "radeon", "--mute", "--no-mic", "--window", "--no-fullscreen",
           "--seconds", str(seconds)]
    if scene_arg:
        cmd += ["--start-at", scene_arg, "--start-players", "0"]
    if allow:
        cmd.append("--allow-power-throttling")
    if c.get("cap") == 30:
        cmd += ["--frame-rate-cap", "30"]
    cmd += list(extra)
    env = dict(os.environ, GP7_PROFILE="1", GP7_PROFILE_SLOW_MS="20", GP7_PROFILE_WINDOW="5")
    guid = apply_power(power) if power else None
    t0 = time.time()
    rec = dict(run=run_name, cmd=" ".join(cmd), waited_for_build_s=waited, forced_ecoqos=False)
    try:
        idle0, tot0 = system_times()
        with open(log, "w", encoding="utf-8", errors="replace") as f:
            f.write(f"# {rec['cmd']}\n# profile={c['profile']} affinity={aff and hex(aff)} power={power}\n")
            f.flush()
            # Start suspended so affinity / EcoQoS are in place before the host's first instruction.
            proc = subprocess.Popen(cmd, stdout=f, stderr=subprocess.STDOUT, env=env, cwd=REPO,
                                    creationflags=0x4 | 0x08000000)  # CREATE_SUSPENDED | CREATE_NO_WINDOW
            h = int(proc._handle)  # noqa: SLF001
            if aff:
                k32.SetProcessAffinityMask(ctypes.c_void_p(h), ctypes.c_size_t(aff))
            if force:
                rec["forced_ecoqos"] = force_ecoqos(h)
            ntdll.NtResumeProcess(ctypes.c_void_p(h))
            try:
                code = proc.wait(timeout=seconds + 240)
            except subprocess.TimeoutExpired:
                proc.kill()
                code = "timeout"
            cpu = process_cpu_seconds(h)
        idle1, tot1 = system_times()
    finally:
        if guid:
            drop_power(guid)
    wall = time.time() - t0
    rec.update(exit=code, wall_s=round(wall, 1), host_cpu_pct=round(100 * cpu / (wall * (os.cpu_count() or 16)), 1),
               sys_cpu_pct=round(100 * (1 - (idle1 - idle0) / max(tot1 - tot0, 1e-9)), 1))
    if measured:
        rec.update(analyse(log, c))
    return rec


# ---------------------------------------------------------------------------------- analysis

SLOW = re.compile(r"^\[profile\] slow field \d+ at ([0-9.]+) guest s: ([0-9.]+) ms")
ERR = re.compile(r"\[alert\]|error|failed|device.?lost|exception|crash|validation|underrun|assert", re.I)


def analyse(log, c):
    lines = Path(log).read_text(encoding="utf-8", errors="replace").splitlines()
    skip = SCENES[c["scene"]][2]
    reach = None
    windows = []
    for line in lines:
        if line.startswith("start-at:") and "can't" not in line and reach is None:
            reach = len(parse_profile_lines(lines[: lines.index(line)]))
    windows = parse_profile_lines(lines)
    first = (reach if reach is not None else 0) + skip
    meas = [w for w in windows[first:] if w["fields_per_s"]]
    out = dict(scene_reached=reach is not None, windows_total=len(windows), windows_measured=len(meas))
    errs = [l.strip()[:200] for l in lines if ERR.search(l) and not l.startswith("[profile]")
            and "slow field" not in l]
    out["error_lines"] = len(errs)
    out["error_sample"] = errs[:6]
    for l in lines:
        m = re.search(r"max processor state: AC (\d+)%", l)
        if m:
            out["max_state_ac"] = int(m.group(1))
        m = re.search(r"process affinity: (0x[0-9A-F]+)", l)
        if m:
            out["affinity_seen"] = m.group(1)
        m = re.search(r"power throttling: (.*)", l)
        if m and "power_throttling" not in out:
            out["power_throttling"] = m.group(1)[:60]
        m = re.search(r"gpu in use: (.*?) vendor", l)
        if m:
            out["gpu_in_use"] = m.group(1)
    if not meas:
        return out
    fps = [float(w["fields_per_s"]) for w in meas]
    fields = sum(float(w["fields_per_s"]) * float(w["window_s"]) for w in meas)
    start_guest = float(meas[0]["guest_s"]) - float(meas[0]["window_s"])
    slow = [float(m.group(2)) for l in lines if (m := SLOW.match(l)) and float(m.group(1)) >= start_guest]
    slow.sort(reverse=True)
    n99 = max(1, int(fields * 0.01))
    p99 = slow[n99 - 1] if len(slow) >= n99 else "<20"
    num = lambda k: [float(w[k]) for w in meas if w[k] != ""]  # noqa: E731
    over = sum(num("fields_over_20ms"))
    out.update(
        avg_fps=round(statistics.mean(fps), 2), min_window_fps=round(min(fps), 1),
        pct_windows_lt55=round(100 * sum(f < 55 for f in fps) / len(fps), 1),
        pct_fields_over20ms=round(100 * over / max(fields, 1), 2), p99_ms=p99,
        worst_ms=round(max(num("worst_ms")), 1), guest_code_pct=round(statistics.mean(num("guest_code_pct")), 1),
        pacing_sleep_pct=round(statistics.mean(num("pacing_sleep_pct")), 1),
        shaders_made=int(sum(num("shaders_made"))), shaders_made_total=int(sum(float(w["shaders_made"] or 0) for w in windows)),
        presented_per_vi=round(sum(num("new_frames")) / max(sum(num("vi_fields")), 1), 2))
    # GPU waits are two separate columns in the host line; profile_summary does not parse them.
    idle = [float(m.group(1)) for l in lines if l.startswith("[profile]") and (m := re.search(r"wait GPU at idle ([0-9.]+)%", l))]
    frame = [float(m.group(1)) for l in lines if l.startswith("[profile]") and (m := re.search(r"wait GPU at frame ([0-9.]+)%", l))]
    sel = slice(first, first + len(meas))
    out["gpu_wait_pct"] = round(statistics.mean(i + f for i, f in zip(idle[sel], frame[sel])), 1) if idle[sel] else ""
    return out


# ---------------------------------------------------------------------------------- reports

COLS = ["run", "scene", "gpu", "backend", "res", "shader", "profile", "rep", "avg_fps", "pct_windows_lt55",
        "min_window_fps", "pct_fields_over20ms", "p99_ms", "worst_ms", "guest_code_pct", "gpu_wait_pct",
        "pacing_sleep_pct", "presented_per_vi", "shaders_made", "shaders_made_total", "windows_measured",
        "scene_reached", "exit", "error_lines", "host_cpu_pct", "sys_cpu_pct", "waited_for_build_s", "max_state_ac"]


def load_runs():
    p = OUT / "runs.jsonl"
    return [json.loads(l) for l in p.read_text().splitlines() if l.strip()] if p.exists() else []


def report():
    runs = [r for r in load_runs() if r.get("rep")]
    with open(OUT / "summary.csv", "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=COLS, extrasaction="ignore")
        w.writeheader()
        w.writerows(runs)
    cells = {}
    for r in runs:
        key = (r["scene"], r["gpu"], r["backend"], r["res"], r["shader"], r["profile"] + ("+cap30" if r.get("cap") == 30 else ""))
        cells.setdefault(key, []).append(r)
    rows = []
    for key, rs in cells.items():
        f = [r["avg_fps"] for r in rs if "avg_fps" in r]
        diff = abs(f[0] - f[1]) / max(f) * 100 if len(f) == 2 and max(f) else 0
        agg = dict(zip(["scene", "gpu", "backend", "res", "shader", "profile"], key))
        agg["runs"] = len(rs)
        agg["fps_reps"] = " / ".join(f"{x:.1f}" for x in f)
        agg["rep_diff_pct"] = round(diff, 1)
        agg["flag"] = "DIFF>10%" if diff > 10 else ""
        for k in ("avg_fps", "pct_windows_lt55", "min_window_fps", "pct_fields_over20ms", "worst_ms", "guest_code_pct",
                  "gpu_wait_pct", "pacing_sleep_pct", "shaders_made", "presented_per_vi", "sys_cpu_pct"):
            v = [r[k] for r in rs if isinstance(r.get(k), (int, float))]
            agg[k] = round(statistics.mean(v), 1) if v else ""
        p99s = [r["p99_ms"] for r in rs if isinstance(r.get("p99_ms"), (int, float))]
        agg["p99_ms"] = max(p99s) if p99s else "<20"
        agg["exit"] = ",".join(sorted({str(r.get("exit")) for r in rs}))
        agg["error_lines"] = max(r.get("error_lines", 0) for r in rs)
        rows.append(agg)
    cols = ["scene", "gpu", "backend", "res", "shader", "profile", "runs", "fps_reps", "rep_diff_pct", "flag", "avg_fps",
            "pct_windows_lt55", "min_window_fps", "pct_fields_over20ms", "p99_ms", "worst_ms", "guest_code_pct",
            "gpu_wait_pct", "pacing_sleep_pct", "presented_per_vi", "shaders_made", "sys_cpu_pct", "exit", "error_lines"]
    with open(OUT / "cells.csv", "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=cols)
        w.writeheader()
        w.writerows(rows)
    md = []
    for scene in SCENES:
        sel = [r for r in rows if r["scene"] == scene]
        if not sel:
            continue
        md.append(f"### {scene}\n")
        md.append("| gpu | backend | res | shader | profile | fps (rep1 / rep2) | diff | <55 % | min win | >20 ms % | p99 ms | worst ms | guest % | GPU wait % | pacing % | shaders | err |")
        md.append("|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|")
        for r in sel:
            md.append("| {gpu} | {backend} | {res} | {shader} | {profile} | {fps_reps} | {rep_diff_pct}%{flag} | "
                      "{pct_windows_lt55} | {min_window_fps} | {pct_fields_over20ms} | {p99_ms} | {worst_ms} | "
                      "{guest_code_pct} | {gpu_wait_pct} | {pacing_sleep_pct} | {shaders_made} | {error_lines} |".format(**r))
        md.append("")
    (OUT / "tables.md").write_text("\n".join(md))
    print(f"wrote {len(runs)} runs, {len(rows)} cells")


# ---------------------------------------------------------------------------------- main

def main():
    global ORIGINAL
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("cmd", choices=("run", "report", "restore"))
    ap.add_argument("--budget-min", type=float, default=150)
    ap.add_argument("--only", help="comma list of phase prefixes, e.g. P1,P2")
    ap.add_argument("--reps", type=int, default=2)
    ap.add_argument("--plan", choices=("full", "trim"), default="full")
    ap.add_argument("--list", action="store_true")
    a = ap.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    if a.cmd == "report":
        return report()
    if a.cmd == "restore":
        orig = (OUT / "ORIGINAL_SCHEME.txt").read_text().split()[0]
        powercfg("/setactive", orig)
        print("active:", active_guid())
        return
    phases = build_trim() if a.plan == "trim" else build_matrix()
    if a.only:
        keep = tuple(a.only.split(","))
        phases = [(n, cs) for n, cs in phases if n.startswith(keep)]
    if a.list:
        for n, cs in phases:
            print(n, len(cs), "cells")
            for c in cs:
                print("  ", cell_id(c))
        return
    ORIGINAL = active_guid()
    print("original power scheme:", ORIGINAL, flush=True)
    (OUT / "ORIGINAL_SCHEME.txt").write_text(f"{ORIGINAL}\n{powercfg('/getactivescheme').strip()}\n")
    atexit.register(restore_power)
    for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGBREAK):
        signal.signal(sig, lambda *_: sys.exit(130))
    done = {r["run"] for r in load_runs()}
    warmed_file = OUT / "warmed.json"
    warmed = set(json.loads(warmed_file.read_text())) if warmed_file.exists() else set()
    t_start = time.time()
    try:
        for pname, cells_ in phases:
            for c in cells_:
                if (time.time() - t_start) / 60 > a.budget_min:
                    print("budget reached, stopping before", cell_id(c))
                    return
                wkey = f"{c['scene']}|{user_dir(c).name}|hybrid"
                if wkey not in warmed:
                    print(f"[{pname}] warm {wkey}", flush=True)
                    run_one(dict(c, profile="full", res="1x"), f"warm_{wkey.replace('|', '_')}", measured=False)
                    warmed.add(wkey)
                    warmed_file.write_text(json.dumps(sorted(warmed)))
                for rep in range(1, a.reps + 1):
                    name = f"{cell_id(c)}-r{rep}"
                    if name in done:
                        continue
                    print(f"[{pname}] {name}  ({(time.time() - t_start) / 60:.0f} min)", flush=True)
                    rec = run_one(c, name)
                    rec.update(c, rep=rep, phase=pname)
                    with open(OUT / "runs.jsonl", "a") as f:
                        f.write(json.dumps(rec) + "\n")
                    print(f"    avg {rec.get('avg_fps')} fps, <55 {rec.get('pct_windows_lt55')}%, guest {rec.get('guest_code_pct')}%, "
                          f"gpu wait {rec.get('gpu_wait_pct')}%, exit {rec.get('exit')}, windows {rec.get('windows_measured')}", flush=True)
    finally:
        restore_power()
        report()
        now = active_guid()
        msg = f"power scheme at end: {now} {'== original (restored)' if now == ORIGINAL else '!= ORIGINAL ' + ORIGINAL}"
        print(msg)
        (OUT / "POWER_CHECK.txt").write_text(msg + "\n")


if __name__ == "__main__":
    main()
