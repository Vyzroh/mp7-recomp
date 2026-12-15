"""Compare two audio dumps written with GP7AUDIO_DUMP (one per audio path).

    python tools/gp7audio/compare_audio.py emulator.bin native.bin [--skip N]

Each dump is a 12-byte header followed by records: sequence (u32), guest address
(u32), length (u32), guest ticks (u64), then `length` bytes of big-endian
right/left 16-bit samples. Records are matched by sequence number. Prints the
first differing buffer, the RMS difference relative to the signal, and the
correlation, and exits 1 if the buffers are not identical.
"""

import argparse
import math
import struct
import sys

HEADER = b"GP7AUDMP\x01\x00\x00\x00"


def read_dump(path):
    records = {}
    with open(path, "rb") as f:
        if f.read(12) != HEADER:
            sys.exit(f"{path}: not an audio dump")
        while True:
            head = f.read(20)
            if len(head) < 20:
                break
            sequence, address, length, ticks = struct.unpack("<IIIQ", head)
            data = f.read(length)
            if len(data) < length:
                break
            records[sequence] = (address, ticks, data)
    return records


def samples(data):
    return struct.unpack(f">{len(data) // 2}h", data)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("a")
    parser.add_argument("b")
    parser.add_argument("--skip", type=int, default=0, help="ignore the first N buffers")
    args = parser.parse_args()

    a = read_dump(args.a)
    b = read_dump(args.b)
    common = sorted(s for s in set(a) & set(b) if s >= args.skip)
    print(f"buffers: {len(a)} and {len(b)}, {len(common)} compared")
    if not common:
        return 1

    first = None
    identical = 0
    sum_aa = sum_bb = sum_ab = sum_dd = 0.0
    for sequence in common:
        da, db = a[sequence][2], b[sequence][2]
        if da == db:
            identical += 1
        elif first is None:
            first = sequence
        for x, y in zip(samples(da), samples(db)):
            sum_aa += x * x
            sum_bb += y * y
            sum_ab += x * y
            sum_dd += (x - y) * (x - y)

    print(f"identical buffers: {identical} of {len(common)}")
    if first is not None:
        address_a, ticks_a, _ = a[first]
        address_b, ticks_b, _ = b[first]
        print(f"first difference: buffer {first} (addresses {address_a:08X} / {address_b:08X}, "
              f"ticks {ticks_a} / {ticks_b})")
    signal = math.sqrt(sum_aa) or 1.0
    print(f"relative RMS difference: {math.sqrt(sum_dd) / signal:.6f}")
    if sum_aa and sum_bb:
        print(f"correlation: {sum_ab / math.sqrt(sum_aa * sum_bb):.6f}")
    else:
        print("correlation: n/a (silence)")
    return 0 if first is None else 1


if __name__ == "__main__":
    sys.exit(main())
