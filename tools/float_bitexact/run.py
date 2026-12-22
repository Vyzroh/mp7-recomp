#!/usr/bin/env python3
"""Bit-identity check of the module's float and paired-single helpers.

Builds harness.c twice with the module's compiler flags:

  ref  the GXRuntime core and DolRecomp emitter as of a pinned commit of this
       repository (default dd563d9, the last commit before the FMA/psq fast
       paths): the submodule commits that commit pins, plus that commit's
       patches/dolphin-perf.patch and patches/dolrecomp-rel.patch;
  new  the working tree.

and runs both with the same seed. The new build runs twice: as is (FMA3 path
on a CPU that has it) and with GXRUNTIME_NO_FMA=1 (generic path). Every group
digest must match the reference. On a mismatch the first differing cases are
printed.

    python tools/float_bitexact/run.py [--ref dd563d9] [--scale 1] [--seed 1]

Needs Git, Clang and the MSVC libraries (as for the module build). Nothing is
written to tracked folders: the builds go to work/float-bitexact/.
"""
from __future__ import annotations

import argparse
import io
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
MG = REPO / "lib" / "ModernGekko"
DOLPHIN = MG / "vendor" / "dolphin"
DOLRECOMP = DOLPHIN / "DolRecomp"
OUT = REPO / "work" / "float-bitexact"

GXRUNTIME_SOURCES = [
    "src/core/cpu.c",
    "src/core/cpu_exception.c",
    "src/core/cpu_interpreter.c",
    "src/core/cpu_interpreter_table.c",
    "src/core/cpu_interpreter_float.c",
    "src/core/cpu_interpreter_integer.c",
]

# The module's flags (moderngekko_port.cpp, module-template): -O3, ThinLTO,
# strict FP, dynamic CRT.
CFLAGS = ["-O3", "-DNDEBUG", "-std=gnu11", "-D_DLL", "-D_MT", "-Xclang",
          "--dependent-lib=msvcrt", "-flto=thin", "-ffp-contract=off",
          "-fno-fast-math", '-DDOLRECOMP_CPU_HEADER="core/cpu.h"',
          "-Wno-deprecated-declarations"]
LDFLAGS = ["-fuse-ld=lld", "-flto=thin"]


def git(*args: str, cwd: Path = REPO, binary: bool = False):
    result = subprocess.run(["git", *args], cwd=cwd, capture_output=True, check=True)
    return result.stdout if binary else result.stdout.decode().strip()


def submodule_commit(repo: Path, commit: str, path: str) -> str:
    line = git("ls-tree", commit, path, cwd=repo)
    fields = line.split()
    if len(fields) < 3 or fields[1] != "commit":
        raise SystemExit(f"{path} is not a submodule at {commit} in {repo}")
    return fields[2]


def export_tree(repo: Path, commit: str, paths: list[str], dest: Path) -> None:
    data = git("archive", "--format=tar", commit, *paths, cwd=repo, binary=True)
    with tarfile.open(fileobj=io.BytesIO(data)) as tar:
        tar.extractall(dest, filter="data")


def apply_patch(patch: bytes, dest: Path, include: list[str]) -> None:
    """git apply outside any repository (dest is a temporary folder)."""
    patch_file = dest / ".ref.patch"
    patch_file.write_bytes(patch)
    args = ["git", "apply", "--ignore-whitespace"]
    args += [f"--include={pattern}" for pattern in include]
    args.append(str(patch_file))
    subprocess.run(args, cwd=dest, check=True)
    patch_file.unlink()


def reference_tree(ref: str, dest: Path) -> tuple[Path, Path]:
    """GXRuntime and DolRecomp's emitter.c as of commit `ref` of this repo."""
    mg_commit = submodule_commit(REPO, ref, "lib/ModernGekko")
    dolphin_commit = submodule_commit(MG, mg_commit, "vendor/dolphin")
    dolrecomp_commit = submodule_commit(DOLPHIN, dolphin_commit, "DolRecomp")
    print(f"reference: repo {ref}, dolphin {dolphin_commit[:10]}, DolRecomp {dolrecomp_commit[:10]}")

    dolphin_dest = dest / "dolphin"
    dolphin_dest.mkdir(parents=True)
    export_tree(DOLPHIN, dolphin_commit, ["GXRuntime/include", "GXRuntime/src/core"], dolphin_dest)
    apply_patch(git("show", f"{ref}:patches/dolphin-perf.patch", binary=True), dolphin_dest,
                ["GXRuntime/*"])

    dolrecomp_dest = dest / "DolRecomp"
    dolrecomp_dest.mkdir(parents=True)
    export_tree(DOLRECOMP, dolrecomp_commit, ["src/backend/emitter.c"], dolrecomp_dest)
    apply_patch(git("show", f"{ref}:patches/dolrecomp-rel.patch", binary=True), dolrecomp_dest,
                ["src/backend/emitter.c"])
    return dolphin_dest / "GXRuntime", dolrecomp_dest / "src" / "backend" / "emitter.c"


C_ESCAPES = {"n": "\n", "t": "\t", "\\": "\\", '"': '"', "'": "'", "0": "\0"}


def emitted_helpers(emitter: Path) -> str:
    """The generated.h helpers, from dolrecomp_rotl32 to dolrecomp_ps_to_bits.

    They are one C string in emit_header's fprintf; the literals are joined
    and unescaped."""
    lines = emitter.read_text().splitlines()
    start = next(i for i, line in enumerate(lines)
                 if '"static inline u32 dolrecomp_rotl32(' in line)
    end = next(i for i in range(start, len(lines))
               if "dolrecomp_ps_to_bits(f64 value)" in lines[i])
    end = next(i for i in range(end, len(lines)) if lines[i].strip() == '"}\\n"')
    text = []
    for line in lines[start:end + 1]:
        stripped = line.strip()
        if stripped.startswith("//"):
            continue
        for literal in re.findall(r'"((?:[^"\\]|\\.)*)"', stripped):
            text.append(re.sub(r"\\(.)", lambda m: C_ESCAPES.get(m.group(1), m.group(1)), literal))
    helpers = "".join(text).replace("%%", "%")
    if "dolrecomp_f32_from_bits" not in helpers or "dolrecomp_f32_to_bits" not in helpers:
        raise SystemExit(f"could not find the emitted helpers in {emitter}")
    return helpers


def build(name: str, gxruntime: Path, emitter: Path) -> Path:
    folder = OUT / name
    if folder.exists():
        shutil.rmtree(folder)
    folder.mkdir(parents=True)
    (folder / "emitted_helpers.h").write_text(
        "/* extracted from " + emitter.as_posix() + " */\n" + emitted_helpers(emitter),
        newline="\n")
    exe = folder / "harness.exe"
    sources = [str(HERE / "harness.c")] + [str(gxruntime / s) for s in GXRUNTIME_SOURCES]
    # FLOAT_BITEXACT_NEW_MARCH=native: build only the working tree with -march=..., to prove the
    # results do not depend on the CPU target the module is compiled for.
    march = os.environ.get("FLOAT_BITEXACT_NEW_MARCH")
    extra = [f"-march={march}"] if march and name == "new" else []
    cmd = ["clang", "--target=x86_64-pc-windows-msvc", *CFLAGS, *extra,
           f"-I{folder}", f"-I{gxruntime / 'include'}", f"-I{gxruntime / 'src' / 'core'}",
           *sources, *LDFLAGS, "-o", str(exe)]
    subprocess.run(cmd, check=True)
    return exe


def run(exe: Path, args: list[str], env_extra: dict[str, str] | None = None) -> list[str]:
    env = dict(os.environ)
    env.pop("GXRUNTIME_NO_FMA", None)
    if env_extra:
        env.update(env_extra)
    result = subprocess.run([str(exe), *args], capture_output=True, text=True, env=env, check=True)
    return result.stdout.splitlines()


def groups(lines: list[str]) -> dict[str, tuple[str, str]]:
    out = {}
    for line in lines:
        fields = line.split()
        if fields and fields[0] == "group":
            out[fields[1]] = (fields[2], fields[3])
    return out


def first_differences(ref_exe: Path, new_exe: Path, group: str, base: list[str],
                      env_extra: dict[str, str] | None, limit: int = 5) -> None:
    dump = base + ["--only", group, "--dump", "100000000"]
    ref_cases = [l for l in run(ref_exe, dump) if l.startswith("case ")]
    new_cases = [l for l in run(new_exe, dump, env_extra) if l.startswith("case ")]
    shown = 0
    for a, b in zip(ref_cases, new_cases):
        if a != b:
            print(f"    ref {a}\n    new {b}")
            shown += 1
            if shown >= limit:
                break
    if shown == 0:
        print(f"    no differing case line (counts {len(ref_cases)} vs {len(new_cases)});"
              " the difference is in callback or RAM hashing")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--ref", default="dd563d9", help="commit of this repository to compare with")
    ap.add_argument("--seed", default="1")
    ap.add_argument("--scale", default="1", help="multiplies the random case counts")
    ap.add_argument("--keep", action="store_true", help="keep the reference sources")
    args = ap.parse_args()

    OUT.mkdir(parents=True, exist_ok=True)
    tmp = Path(tempfile.mkdtemp(prefix="float-bitexact-"))
    try:
        ref_gx, ref_emitter = reference_tree(args.ref, tmp)
        ref_exe = build("ref", ref_gx, ref_emitter)
        new_exe = build("new", DOLPHIN / "GXRuntime", DOLRECOMP / "src" / "backend" / "emitter.c")
    finally:
        if args.keep:
            print(f"reference sources kept in {tmp}")
        else:
            shutil.rmtree(tmp, ignore_errors=True)

    base = ["--seed", args.seed, "--scale", args.scale]
    ref = groups(run(ref_exe, base))
    failures = 0
    for label, env_extra in (("new (FMA3 if present)", None),
                             ("new GXRUNTIME_NO_FMA=1", {"GXRUNTIME_NO_FMA": "1"})):
        new = groups(run(new_exe, base, env_extra))
        print(f"== {label}")
        for group, (count, digest) in ref.items():
            other = new.get(group)
            same = other == (count, digest)
            print(f"  {'OK  ' if same else 'DIFF'} {group:24} {count:>10} cases  {digest}"
                  + ("" if same else f"  new {other}"))
            if not same:
                failures += 1
                first_differences(ref_exe, new_exe, group, base, env_extra)
        missing = set(new) ^ set(ref)
        if missing:
            print(f"  group sets differ: {sorted(missing)}")
            failures += 1
    print("bit-identical" if failures == 0 else f"{failures} group(s) differ")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
