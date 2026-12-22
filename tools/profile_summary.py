#!/usr/bin/env python3
"""Turn MP7NativeHost's GP7_PROFILE lines into a table and a short summary.

usage: python tools/profile_summary.py <log> [--csv <out.csv>]

Each profile window is a "[profile] <s> s at <t> guest s: ..." line, usually followed by
a "[profile]   <n> M dispatches/s, ..." line. Every other line is ignored.
"""
import argparse
import csv
import re
import statistics
import sys

WINDOW = re.compile(r"^\[profile\] ([0-9.]+) s at ([0-9.]+) guest s:")
DETAIL = re.compile(r"^\[profile\]\s+([0-9.]+) M dispatches/s")

WINDOW_FIELDS = {
    "fields_per_s": r"([0-9.]+) fields/s",
    "guest_code_pct": r"guest code ([0-9.]+)%",
    "pacing_sleep_pct": r"pacing sleep ([0-9.]+)%",
    "fields_over_20ms": r"fields over 20 ms ([0-9]+)",
    "worst_ms": r"worst ([0-9.]+) ms",
    "vi_fields": r"VI fields ([0-9]+)",
    "swaps": r"swaps ([0-9]+)",
    "new_frames": r"new frames presented ([0-9]+)",
    "shaders_made": r"shaders made ([0-9]+)",
    "disc_reads": r"disc reads ([0-9]+)",
    "disc_mb": r"disc reads [0-9]+, ([0-9.]+) MB",
}
DETAIL_FIELDS = {
    "mdispatch_per_s": r"([0-9.]+) M dispatches/s",
    "cycles_each": r"([0-9.]+) guest cycles each",
    "poll_skips": r"poll skips ([0-9]+)",
    "top_pc": r"most sampled guest pcs: (0x[0-9A-Fa-f]+)",
}
COLUMNS = ["guest_s", "window_s", *WINDOW_FIELDS, *DETAIL_FIELDS]


def _extract(patterns, line, row):
    for name, pattern in patterns.items():
        match = re.search(pattern, line)
        row[name] = match.group(1) if match else ""


def parse_profile_lines(lines):
    """One dict per profile window; a missing value is ''."""
    rows = []
    for line in lines:
        line = line.rstrip("\r\n")
        window = WINDOW.match(line)
        if window:
            row = dict.fromkeys(COLUMNS, "")
            row["window_s"], row["guest_s"] = window.group(1), window.group(2)
            _extract(WINDOW_FIELDS, line, row)
            rows.append(row)
        elif DETAIL.match(line) and rows and not rows[-1]["mdispatch_per_s"]:
            _extract(DETAIL_FIELDS, line, rows[-1])
    return rows


def summary(rows):
    out = [f"windows: {len(rows)}"]
    speeds = [float(r["fields_per_s"]) for r in rows if r["fields_per_s"]]
    if speeds:
        out.append(f"fields/s: min {min(speeds):.1f}, median {statistics.median(speeds):.1f}, "
                   f"max {max(speeds):.1f}")
    slow = [r["guest_s"] for r in rows if r["fields_per_s"] and float(r["fields_per_s"]) < 55.0]
    out.append(f"windows under 55 fields/s: {len(slow)}" + (f" (at guest s {', '.join(slow)})" if slow else ""))
    out.append(f"shaders made: {sum(int(r['shaders_made']) for r in rows if r['shaders_made'])}")
    return "\n".join(out)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("log")
    parser.add_argument("--csv")
    args = parser.parse_args(argv)
    with open(args.log, encoding="utf-8", errors="replace") as f:
        rows = parse_profile_lines(f)
    if args.csv:
        with open(args.csv, "w", newline="", encoding="utf-8") as f:
            writer = csv.DictWriter(f, fieldnames=COLUMNS)
            writer.writeheader()
            writer.writerows(rows)
    print(summary(rows))
    return 0


if __name__ == "__main__":
    sys.exit(main())
