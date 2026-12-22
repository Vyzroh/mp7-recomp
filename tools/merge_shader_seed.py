#!/usr/bin/env python3
"""Build a shader seed: merge the GPU-independent pipeline lists of several user folders.

usage: python tools/merge_shader_seed.py <out folder> <user folder or Cache folder>...

Reads <user>/Cache/GP7E01.uidcache (specialised pipelines, Dolphin's format) and
<user>/Cache/GP7E01.uberuidcache (uber pipelines, gp7's) from each input and writes the union,
in first-seen order, to <out>/GP7E01.uidcache and <out>/GP7E01.uberuidcache. MP7NativeHost merges
that folder (--shader-seed, default <exe dir>/ShaderSeed) into {data}/Cache before the renderer
starts. The lists hold GX pipeline states only (vertex layout, shader UIDs, render states): no
driver binaries and no game data.

Both files are a u32 magic, a u32 version (GX_PIPELINE_UID_VERSION) and fixed-size records; a
torn last record is dropped. Record sizes are those of SerializedGXPipelineUid and
SerializedGXUberPipelineUid in VideoCommon/GXPipelineTypes.h (checked by the host's merge).
"""
import argparse
import struct
import sys
from pathlib import Path

VERSION = 8  # VideoCommon::GX_PIPELINE_UID_VERSION
LISTS = {
    # name: (magic, record size)
    "GP7E01.uidcache": (0x44495550, 692),     # PUID
    "GP7E01.uberuidcache": (0x44495555, 268),  # UUID
}


def read_list(path: Path, magic: int, size: int) -> list:
    """Records of one list; [] if the file is missing or has another magic or version."""
    try:
        data = path.read_bytes()
    except OSError:
        return []
    if len(data) < 8 or struct.unpack_from("<II", data) != (magic, VERSION):
        return []
    count = (len(data) - 8) // size
    return [data[8 + i * size: 8 + (i + 1) * size] for i in range(count)]


def merge(out: Path, inputs: list) -> dict:
    out.mkdir(parents=True, exist_ok=True)
    counts = {}
    for name, (magic, size) in LISTS.items():
        seen, records = set(), []
        for folder in inputs:
            cache = folder / "Cache" if (folder / "Cache").is_dir() else folder
            for record in read_list(cache / name, magic, size):
                if record not in seen:
                    seen.add(record)
                    records.append(record)
        (out / name).write_bytes(struct.pack("<II", magic, VERSION) + b"".join(records))
        counts[name] = len(records)
    return counts


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("out", type=Path)
    parser.add_argument("inputs", type=Path, nargs="+")
    options = parser.parse_args()
    counts = merge(options.out, options.inputs)
    for name, count in counts.items():
        print(f"{name}: {count} pipelines, {(options.out / name).stat().st_size} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
