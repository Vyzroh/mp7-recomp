#!/usr/bin/env python3
"""GameCube disc (ISO / RVZ) inspection, verification, and extraction tool.

Supports raw GameCube ISOs natively with Python stdlib only, and Dolphin RVZ
images when the optional `zstandard` package is installed.

Usage:
    python tools/gcdisc.py info    <game.iso|game.rvz>
    python tools/gcdisc.py hash    <game.iso|game.rvz>
    python tools/gcdisc.py list    <game.iso|game.rvz> [filter]
    python tools/gcdisc.py extract <game.iso|game.rvz> <out-dir> [--progress]
"""
from __future__ import annotations

import hashlib
import struct
import sys
import zlib
from collections import OrderedDict
from dataclasses import dataclass
from pathlib import Path

GC_MAGIC = 0xC2339F3D
RVZ_MAGIC = b"RVZ\x01"
DOL_HEADER_SIZE = 0x100
DISC_HEADER_SIZE = 0x440
BI2_OFFSET = 0x440
BI2_SIZE = 0x2000
APPLOADER_OFFSET = 0x2440

# RVZ constants
COMPRESSION_NONE = 0
COMPRESSION_ZSTD = 5
MASK32 = 0xFFFFFFFF
LFG_K = 521
LFG_J = 32
LFG_SEED_WORDS = 17
LFG_BYTES = LFG_K * 4
BLOCK_SIZE = 0x8000


class _LFG:
    """Dolphin GC disc junk padding PRNG."""

    def __init__(self, seed: bytes):
        self.buf = [0] * LFG_K
        for i in range(LFG_SEED_WORDS):
            self.buf[i] = struct.unpack_from(">I", seed, i * 4)[0]
        for i in range(LFG_SEED_WORDS, LFG_K):
            self.buf[i] = (
                (self.buf[i - 17] << 23)
                ^ (self.buf[i - 16] >> 9)
                ^ self.buf[i - 1]
            ) & MASK32
        for i in range(LFG_K):
            x = self.buf[i]
            self.buf[i] = (x & 0xFF00FFFF) | ((x >> 2) & 0x00FF0000)
        self.pos = 0
        for _ in range(4):
            self._forward()

    def _forward(self):
        b = self.buf
        for i in range(LFG_J):
            b[i] ^= b[i + LFG_K - LFG_J]
        for i in range(LFG_J, LFG_K):
            b[i] ^= b[i - LFG_J]

    def skip(self, count: int):
        self.pos += count
        while self.pos >= LFG_BYTES:
            self._forward()
            self.pos -= LFG_BYTES

    def get(self, count: int) -> bytes:
        out = bytearray()
        while count:
            word = self.buf[self.pos // 4]
            biw = self.pos % 4
            raw = word.to_bytes(4, "big")
            take = min(count, 4 - biw)
            out += raw[biw : biw + take]
            self.pos += take
            count -= take
            if self.pos == LFG_BYTES:
                self._forward()
                self.pos = 0
        return bytes(out)


def _unpack_rvz(stream: bytes, output_size: int, data_offset: int) -> bytes:
    out = bytearray()
    p = 0
    while len(out) < output_size:
        size = struct.unpack_from(">I", stream, p)[0]
        p += 4
        junk = bool(size & 0x80000000)
        size &= 0x7FFFFFFF
        if junk:
            lfg = _LFG(stream[p : p + LFG_SEED_WORDS * 4])
            p += LFG_SEED_WORDS * 4
            lfg.skip(data_offset % BLOCK_SIZE)
            out += lfg.get(size)
        else:
            out += stream[p : p + size]
            p += size
        data_offset += size
    return bytes(out)


class RvzReader:
    """Random-access ISO view over a Dolphin GameCube RVZ image."""

    CACHE_GROUPS = 96

    def __init__(self, path: Path):
        import importlib

        try:
            self._zstd = importlib.import_module("zstandard")
        except ImportError as exc:
            raise RuntimeError(
                "Reading .rvz files requires the 'zstandard' package "
                "(install with: pip install zstandard), or pass an uncompressed .iso."
            ) from exc
        self.path = Path(path)
        self._file = self.path.open("rb")
        self._cache: OrderedDict[tuple[int, int], bytes] = OrderedDict()
        self._pos = 0
        try:
            self._read_header()
        except Exception:
            self._file.close()
            raise

    def _read_table(self, offset: int, size: int, comp: int, expect: int) -> bytes:
        self._file.seek(offset)
        data = self._file.read(size)
        if comp == COMPRESSION_ZSTD:
            data = self._zstd.ZstdDecompressor().decompress(data, max_output_size=expect)
        elif comp != COMPRESSION_NONE:
            raise NotImplementedError(f"Unsupported RVZ compression mode: {comp}")
        return data

    def _read_header(self):
        head = self._file.read(0x48)
        if len(head) != 0x48 or head[:4] != RVZ_MAGIC:
            raise ValueError("Not a valid RVZ file")
        _, _, h2_size = struct.unpack_from(">III", head, 4)
        self.iso_size, _file_size = struct.unpack_from(">QQ", head, 0x24)
        h2 = self._file.read(h2_size)
        disc_type, comp, _, chunk_size = struct.unpack_from(">IIII", h2, 0)
        if disc_type != 1:
            raise NotImplementedError("Only GameCube RVZ images are supported")
        self.chunk_size = chunk_size
        self.disc_header = h2[0x10 : 0x90]
        p = 0x90
        n_part, _ = struct.unpack_from(">II", h2, p)
        p += 8 + 8 + 20
        if n_part != 0:
            raise NotImplementedError("Wii RVZ partitions are not supported")
        (n_raw,) = struct.unpack_from(">I", h2, p)
        p += 4
        (raw_off,) = struct.unpack_from(">Q", h2, p)
        p += 8
        (raw_size,) = struct.unpack_from(">I", h2, p)
        p += 4
        (n_groups,) = struct.unpack_from(">I", h2, p)
        p += 4
        (group_off,) = struct.unpack_from(">Q", h2, p)
        p += 8
        (group_size,) = struct.unpack_from(">I", h2, p)

        raw_tbl = self._read_table(raw_off, raw_size, comp, n_raw * 24)
        entries = [
            struct.unpack_from(">QQII", raw_tbl, i * 24) for i in range(n_raw)
        ]
        grp_tbl = self._read_table(group_off, group_size, comp, n_groups * 12)
        self._groups = [
            struct.unpack_from(">III", grp_tbl, i * 12) for i in range(n_groups)
        ]
        self._segments = []
        for data_off, data_size, grp_idx, grps in entries:
            skipped = data_off % BLOCK_SIZE
            aligned_off = data_off - skipped
            aligned_size = data_size + skipped
            for i in range(grps):
                tc = min(chunk_size, aligned_size - i * chunk_size)
                if tc <= 0:
                    break
                self._segments.append(
                    (
                        aligned_off + i * chunk_size,
                        aligned_off + i * chunk_size + tc,
                        i,
                        aligned_size,
                        grp_idx + i,
                    )
                )

    def _get_group(self, grp_in_entry: int, total_grp: int, aligned_size: int) -> bytes:
        tc = min(self.chunk_size, aligned_size - grp_in_entry * self.chunk_size)
        key = (total_grp, tc)
        if key in self._cache:
            self._cache.move_to_end(key)
            return self._cache[key]
        off4, gsize, packed = self._groups[total_grp]
        comp = bool(gsize & 0x80000000)
        gsize &= 0x7FFFFFFF
        if gsize == 0:
            chunk = bytes(tc)
        else:
            self._file.seek(off4 * 4)
            raw = self._file.read(gsize)
            if comp:
                dec = self._zstd.ZstdDecompressor()
                if packed:
                    pbuf = dec.decompress(raw, max_output_size=packed)
                    chunk = _unpack_rvz(pbuf, tc, grp_in_entry * self.chunk_size)
                else:
                    chunk = dec.decompress(raw, max_output_size=tc)
            else:
                chunk = (
                    _unpack_rvz(raw, tc, grp_in_entry * self.chunk_size)
                    if packed
                    else raw
                )
        self._cache[key] = chunk
        if len(self._cache) > self.CACHE_GROUPS:
            self._cache.popitem(last=False)
        return chunk

    def read_at(self, offset: int, size: int) -> bytes:
        if offset >= self.iso_size or size <= 0:
            return b""
        size = min(size, self.iso_size - offset)
        out = bytearray(size)
        end = offset + size
        if offset < 0x80:
            n = min(0x80 - offset, size)
            out[:n] = self.disc_header[offset : offset + n]
        for s_start, s_end, g_in, a_size, t_grp in self._segments:
            if s_end <= offset or s_start >= end:
                continue
            cs = max(s_start, offset)
            ce = min(s_end, end)
            chunk = self._get_group(g_in, t_grp, a_size)
            out[cs - offset : ce - offset] = chunk[cs - s_start : ce - s_start]
        return bytes(out)

    def seek(self, offset: int, whence: int = 0) -> int:
        if whence == 0:
            self._pos = offset
        elif whence == 1:
            self._pos += offset
        elif whence == 2:
            self._pos = self.iso_size + offset
        return self._pos

    def read(self, size: int = -1) -> bytes:
        if size is None or size < 0:
            size = self.iso_size - self._pos
        data = self.read_at(self._pos, size)
        self._pos += len(data)
        return data

    def close(self):
        self._file.close()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()
        return False


def open_disc(path: Path):
    path = Path(path)
    with path.open("rb") as probe:
        magic = probe.read(4)
    if magic == RVZ_MAGIC:
        return RvzReader(path)
    return path.open("rb")


@dataclass
class DolSection:
    kind: str
    index: int
    file_offset: int
    address: int
    size: int


@dataclass
class DolInfo:
    sections: list[DolSection]
    bss_address: int
    bss_size: int
    entry_point: int


@dataclass
class FstEntry:
    name: str
    is_dir: bool
    offset: int = 0
    size: int = 0
    children: list["FstEntry"] | None = None


def parse_dol(hdr: bytes) -> DolInfo:
    sections: list[DolSection] = []
    for i in range(7):
        (off,) = struct.unpack_from(">I", hdr, i * 4)
        (addr,) = struct.unpack_from(">I", hdr, 0x48 + i * 4)
        (size,) = struct.unpack_from(">I", hdr, 0x90 + i * 4)
        if size:
            sections.append(DolSection("text", i, off, addr, size))
    for i in range(11):
        (off,) = struct.unpack_from(">I", hdr, 0x1C + i * 4)
        (addr,) = struct.unpack_from(">I", hdr, 0x64 + i * 4)
        (size,) = struct.unpack_from(">I", hdr, 0xAC + i * 4)
        if size:
            sections.append(DolSection("data", i, off, addr, size))
    bss_addr, bss_size, entry = struct.unpack_from(">III", hdr, 0xD8)
    return DolInfo(sections, bss_addr, bss_size, entry)


def read_dol_bytes(f) -> tuple[DolInfo, bytes]:
    f.seek(0x420)
    (dol_offset,) = struct.unpack(">I", f.read(4))
    f.seek(dol_offset)
    hdr = f.read(DOL_HEADER_SIZE)
    dol = parse_dol(hdr)
    max_end = max((s.file_offset + s.size for s in dol.sections), default=DOL_HEADER_SIZE)
    f.seek(dol_offset)
    raw = f.read(max_end)
    if len(raw) != max_end:
        raise ValueError("Truncated main.dol in disc image")
    return dol, raw


def parse_fst_stream(f) -> tuple[list[FstEntry], int, int]:
    f.seek(0x424)
    fst_off, fst_size = struct.unpack(">II", f.read(8))
    f.seek(fst_off)
    fst = f.read(fst_size)
    root_word, _, count = struct.unpack_from(">III", fst, 0)
    if (root_word >> 24) != 1:
        raise ValueError("Invalid GameCube FST root")
    str_table = count * 12

    def name_at(off: int) -> str:
        s = str_table + off
        e = fst.find(b"\x00", s)
        return fst[s:e].decode("shift_jis", errors="replace")

    def parse_entry(idx: int) -> tuple[FstEntry, int]:
        w0, f1, f2 = struct.unpack_from(">III", fst, idx * 12)
        typ, noff = w0 >> 24, w0 & 0x00FFFFFF
        if typ == 1:
            children: list[FstEntry] = []
            node = FstEntry(name_at(noff), True, children=children)
            c = idx + 1
            while c < f2:
                sub, c = parse_entry(c)
                children.append(sub)
            return node, f2
        return FstEntry(name_at(noff), False, f1, f2), idx + 1

    root, _ = parse_entry(0)
    return root.children or [], fst_off, fst_size


def walk_fst(entries: list[FstEntry], prefix: str = ""):
    for e in entries:
        p = f"{prefix}/{e.name}" if prefix else e.name
        if e.is_dir:
            yield p + "/", e
            yield from walk_fst(e.children or [], p)
        else:
            yield p, e


def cmd_info(disc: Path) -> None:
    with open_disc(disc) as f:
        hdr = f.read(DISC_HEADER_SIZE)
        dol, dol_raw = read_dol_bytes(f)
        entries, fst_off, fst_size = parse_fst_stream(f)
    game_id = hdr[0:6].decode("ascii", errors="replace")
    disc_num = hdr[6]
    rev = hdr[7]
    (magic,) = struct.unpack_from(">I", hdr, 0x1C)
    title = hdr[0x20:0x60].split(b"\x00")[0].decode("shift_jis", errors="replace")
    dol_sha = hashlib.sha256(dol_raw).hexdigest()
    files = [e for _, e in walk_fst(entries) if not e.is_dir]
    rels = [p for p, e in walk_fst(entries) if not e.is_dir and p.lower().endswith(".rel")]

    print(f"File:        {disc}")
    print(f"Game ID:     {game_id} (Disc {disc_num}, Rev {rev})")
    print(f"Title:       {title}")
    print(f"Magic:       0x{magic:08X} {'(GameCube)' if magic == GC_MAGIC else '(UNEXPECTED)'}")
    print(f"DOL size:    {len(dol_raw):,} bytes")
    print(f"DOL SHA-256: {dol_sha}")
    print(f"Entry point: 0x{dol.entry_point:08X}")
    print(f"BSS:         0x{dol.bss_address:08X} (0x{dol.bss_size:X})")
    print(f"FST:         0x{fst_off:X} ({fst_size:,} bytes), {len(files)} files, {len(rels)} REL modules")
    for s in dol.sections:
        print(
            f"  {s.kind:4} {s.index:2}  off=0x{s.file_offset:06X}  "
            f"mem=0x{s.address:08X}-0x{s.address + s.size:08X}  size=0x{s.size:X}"
        )


def cmd_hash(disc: Path) -> None:
    crc = 0
    sha = hashlib.sha256()
    total = 0
    with open_disc(disc) as f:
        while True:
            buf = f.read(4 * 1024 * 1024)
            if not buf:
                break
            crc = zlib.crc32(buf, crc)
            sha.update(buf)
            total += len(buf)
    print(f"Uncompressed size: {total:,} bytes")
    print(f"CRC-32:            {crc & 0xFFFFFFFF:08x}")
    print(f"SHA-256:           {sha.hexdigest()}")


def cmd_extract(disc: Path, out_dir: Path, progress: bool = False) -> None:
    out_dir.mkdir(parents=True, exist_ok=True)
    sys_dir = out_dir / "sys"
    files_dir = out_dir / "files"
    sys_dir.mkdir(parents=True, exist_ok=True)
    files_dir.mkdir(parents=True, exist_ok=True)

    if progress:
        print(f"progress 0.000 Opening {disc.name}", flush=True)

    with open_disc(disc) as f:
        hdr = f.read(DISC_HEADER_SIZE)
        (magic,) = struct.unpack_from(">I", hdr, 0x1C)
        if magic != GC_MAGIC:
            raise ValueError(f"Not a valid GameCube disc image (magic=0x{magic:08X})")
        (sys_dir / "boot.bin").write_bytes(hdr)

        f.seek(BI2_OFFSET)
        (sys_dir / "bi2.bin").write_bytes(f.read(BI2_SIZE))

        f.seek(APPLOADER_OFFSET + 0x14)
        app_size, trailer_size = struct.unpack(">II", f.read(8))
        f.seek(APPLOADER_OFFSET)
        (sys_dir / "apploader.img").write_bytes(f.read(0x20 + app_size + trailer_size))

        _dol, dol_raw = read_dol_bytes(f)
        (sys_dir / "main.dol").write_bytes(dol_raw)

        entries, fst_off, fst_size = parse_fst_stream(f)
        f.seek(fst_off)
        (sys_dir / "fst.bin").write_bytes(f.read(fst_size))

        all_files = [(p, e) for p, e in walk_fst(entries) if not e.is_dir]
        total_bytes = sum(e.size for _, e in all_files) or 1
        written_bytes = 0

        if progress:
            print("progress 0.050 Extracting game files", flush=True)

        for idx, (rel_path, entry) in enumerate(all_files, 1):
            dest = files_dir / rel_path
            dest.parent.mkdir(parents=True, exist_ok=True)
            f.seek(entry.offset)
            remaining = entry.size
            with dest.open("wb") as out_f:
                while remaining > 0:
                    chunk = f.read(min(remaining, 4 * 1024 * 1024))
                    if not chunk:
                        raise ValueError(f"Unexpected EOF extracting {rel_path}")
                    out_f.write(chunk)
                    remaining -= len(chunk)
            written_bytes += entry.size
            if progress and (idx % 25 == 0 or idx == len(all_files)):
                frac = 0.05 + 0.91 * (written_bytes / total_bytes)
                print(f"progress {frac:.3f} Extracting {rel_path}", flush=True)

    if progress:
        print("progress 1.000 Extraction complete", flush=True)
    else:
        print(
            f"Extracted {len(all_files)} files ({written_bytes:,} bytes) + 5 system files to {out_dir}"
        )


def main(argv: list[str]) -> int:
    if len(argv) < 3:
        print(__doc__.strip())
        return 2
    cmd, disc = argv[1], Path(argv[2])
    if cmd == "info":
        cmd_info(disc)
    elif cmd == "hash":
        cmd_hash(disc)
    elif cmd == "list":
        filt = argv[3].lower() if len(argv) > 3 else None
        with open_disc(disc) as f:
            entries, _, _ = parse_fst_stream(f)
        for p, e in walk_fst(entries):
            if filt and filt not in p.lower():
                continue
            print(f"{'d' if e.is_dir else '-'} {e.size:12d}  {p}")
    elif cmd == "extract":
        if len(argv) < 4:
            print("extract requires <out-dir>")
            return 2
        cmd_extract(disc, Path(argv[3]), progress="--progress" in argv[4:])
    else:
        print(f"Unknown command: {cmd}")
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
