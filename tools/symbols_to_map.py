#!/usr/bin/env python3
"""Convert a decomp-toolkit symbols.txt into a symbol map DolRecomp can read.

The output has one line per function: ADDRESS SIZE NAME, in hexadecimal and
sorted by address. Names that occur more than once get their address appended.

Usage:
    python tools/symbols_to_map.py symbols.txt main.map --binary main.dol
    python tools/symbols_to_map.py symbols.txt boot.map --binary bootDll.rel --base 0x80500000

REL symbols are relative to their section, so a REL needs --binary and --base
(the same value as DolRecomp's --rel-base). With --binary, every function is
also checked against the executable sections of the file.
"""
from __future__ import annotations

import argparse
import collections
import re
import struct
import sys
from pathlib import Path

LINE = re.compile(r"^(\S+)\s*=\s*(\S+?):(0x[0-9A-Fa-f]+);\s*//\s*(.*)$")

# (name, address): (size in symbols.txt, real size)
SIZE_FIXES = {
    # The last two instructions (stack restore and blr) are missing.
    ("BranchComChoiceGet", 0x8021DBB4): (0x1B4, 0x1BC),
}


class MapError(Exception):
    pass


def executable_ranges(path: Path, base: int | None) -> list[tuple[int, int]]:
    data = path.read_bytes()
    if path.suffix.lower() == ".rel":
        if base is None:
            raise MapError("a REL needs --base")
        count, table = struct.unpack_from(">2I", data, 0x0C)
        ranges = []
        for i in range(count):
            offset, size = struct.unpack_from(">2I", data, table + i * 8)
            if offset & 1 and size:
                ranges.append((base + (offset & ~1), size))
        return ranges
    addresses = struct.unpack_from(">7I", data, 0x48)
    sizes = struct.unpack_from(">7I", data, 0x90)
    return [(a, s) for a, s in zip(addresses, sizes) if s]


def read_functions(path: Path) -> list[tuple[int, int, str]]:
    functions = []
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        match = LINE.match(line.strip())
        if not match:
            if line.strip() and not line.lstrip().startswith("//"):
                raise MapError(f"{path}:{number}: can't read this line: {line}")
            continue
        name, _section, address, attributes = match.groups()
        fields = dict(f.split(":", 1) for f in attributes.split() if ":" in f)
        if fields.get("type") != "function":
            continue
        functions.append((int(address, 16), int(fields.get("size", "0"), 16), name))
    return functions


def convert(symbols: Path, binary: Path | None, base: int | None) -> list[tuple[int, int, str]]:
    functions = read_functions(symbols)
    if not functions:
        raise MapError(f"{symbols}: no functions found")

    ranges = executable_ranges(binary, base) if binary else []
    if binary and binary.suffix.lower() == ".rel":
        if len(ranges) != 1:
            raise MapError(f"{binary}: expected one executable section, found {len(ranges)}")
        functions = [(ranges[0][0] + a, s, n) for a, s, n in functions]

    fixed = []
    for address, size, name in functions:
        if (name, address) in SIZE_FIXES:
            wrong, right = SIZE_FIXES[name, address]
            if size == wrong:
                size = right
        fixed.append((address, size, name))
    fixed.sort()

    counts = collections.Counter(name for _, _, name in fixed)
    result = [(a, s, f"{n}_{a:08X}" if counts[n] > 1 else n) for a, s, n in fixed]

    for i, (address, size, name) in enumerate(result):
        if address & 3 or size & 3 or not size:
            raise MapError(f"{name}: bad address or size (0x{address:08X}, 0x{size:X})")
        if i + 1 < len(result) and address + size > result[i + 1][0]:
            raise MapError(f"{name} overlaps {result[i + 1][2]}")
        if ranges and not any(a <= address and address + size <= a + s for a, s in ranges):
            raise MapError(f"{name} (0x{address:08X}) is outside the executable sections")
    if len({n for _, _, n in result}) != len(result):
        raise MapError("names are still not unique")
    return result


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("symbols", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--binary", type=Path, help="the main.dol or .rel the symbols belong to")
    parser.add_argument("--base", type=lambda v: int(v, 16), help="load address of a REL (hex)")
    args = parser.parse_args()
    try:
        result = convert(args.symbols, args.binary, args.base)
    except (MapError, OSError, struct.error) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    text = "".join(f"{a:08X} {s:08X} {n}\n" for a, s, n in result)
    args.output.write_text(text, encoding="ascii", newline="\n")
    covered = sum(s for _, s, _ in result)
    print(f"{args.output}: {len(result)} functions, {covered} bytes of code")
    return 0


if __name__ == "__main__":
    sys.exit(main())
