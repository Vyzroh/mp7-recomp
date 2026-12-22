#!/usr/bin/env python3
"""Fail if a program linked against gp7video pulls in Dolphin's Core.

  check_link_map.py <linker .map file>

Reads an MSVC /MAP file (or a GNU ld -Map file) and reports every symbol that comes from a
Dolphin library outside the video build, and every definition of a Core-only class.
"""
import re
import sys
from pathlib import Path

# Libraries of Dolphin's emulator that the native video build must not link.
FORBIDDEN_LIBRARIES = {
    "core", "uicommon", "inputcommon", "audiocommon", "discio", "dolphinlib",
    "videocommon", "videonull", "videovulkan", "videod3d", "videod3d12", "videod3dcommon",
    "videoogl", "videosoftware",
}

# Names that only exist in Dolphin's Core (MSVC decoration and plain forms).
FORBIDDEN_NAMES = [
    "PowerPCManager@PowerPC@@", "PowerPC::PowerPCManager", "@MMU@@", "@JitInterface@@", "JitInterface::",
    "@DSP@@", "@DVD@@", "@ExpansionInterface@@", "@SerialInterface@@", "@IOS@@",
    "@AudioInterface@@", "@HLE@@", "MemoryInterfaceManager", "@Interpreter@@",
    "?Init@CoreTimingManager@CoreTiming@@",  # Dolphin's scheduler has Init; the stand-in doesn't
    "?Advance@CoreTimingManager@CoreTiming@@",
]

LIBRARY_RE = re.compile(r"(?:^|[\s\\/])([A-Za-z0-9_\-.]+?)(?:\.lib|\.a):", re.IGNORECASE)


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    path = Path(sys.argv[1])
    if not path.exists():
        print(f"link map check: {path} not found")
        return 2
    text = path.read_text(encoding="utf-8", errors="replace")

    bad_libraries = {}
    bad_names = []
    for line in text.splitlines():
        for match in LIBRARY_RE.finditer(line):
            name = match.group(1).lower()
            if name.startswith("lib") and name[3:] in FORBIDDEN_LIBRARIES:
                name = name[3:]
            if name in FORBIDDEN_LIBRARIES:
                bad_libraries[name] = bad_libraries.get(name, 0) + 1
        for needle in FORBIDDEN_NAMES:
            if needle in line:
                bad_names.append(line.strip())
                break

    if bad_libraries or bad_names:
        for name, count in sorted(bad_libraries.items()):
            print(f"link map check: {count} symbols from forbidden library {name}")
        for line in bad_names[:20]:
            print(f"link map check: Core-only symbol: {line}")
        return 1
    print(f"link map check: {path.name} has no Dolphin Core library or Core-only symbol")
    return 0


if __name__ == "__main__":
    sys.exit(main())
