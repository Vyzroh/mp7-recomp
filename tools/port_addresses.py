#!/usr/bin/env python3
"""Port USA Rev 1 (GP7E01) addresses to other Mario Party 7 regions (GP7P01, GP7J01).

Matches functions across main.dol builds by masked PPC instruction signatures,
call graph, and neighbor order; ports data addresses and r13/r2 offsets by
following references from matched functions (including jump/pointer tables);
and ports REL patch offsets using each REL's relocation table.

Never guesses silently: ambiguous or missing matches are recorded with an
explicit error status ("ambiguous" / "missing") and confidence "none".

Usage:
    python tools/port_addresses.py --usa work/game --target work/regions/GP7P01 --out config/regions/GP7P01.json
    python tools/port_addresses.py --usa work/game --target work/regions/GP7J01 --out config/regions/GP7J01.json
    python tools/port_addresses.py --usa work/game --target work/game --verify-identity
"""
from __future__ import annotations

import argparse
import difflib
import hashlib
import json
import re
import struct
import sys
from collections import Counter, defaultdict
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "tools"))
import gcdisc  # noqa: E402

MEM1_START = 0x80000000
MEM1_END = 0x81800000

# PPC primary opcodes that use (rA, d) addressing (signed 16-bit displacement).
MEM_D_OPCODES = frozenset({
    14,  # addi
    32, 33, 34, 35,  # lwz, lwzu, lbz, lbzu
    36, 37, 38, 39,  # stw, stwu, stb, stbu
    40, 41, 42, 43,  # lhz, lhzu, lha, lhau
    44, 45,          # sth, sthu
    46, 47,          # lmw, stmw
    48, 49, 50, 51,  # lfs, lfsu, lfd, lfdu
    52, 53, 54, 55,  # stfs, stfsu, stfd, stfdu
})

# REL relocation types used on GameCube.
R_PPC_ADDR32 = 1
R_PPC_ADDR16_LO = 4
R_PPC_ADDR16_HI = 5
R_PPC_ADDR16_HA = 6
R_PPC_REL24 = 10
R_DOLPHIN_NOP = 201
R_DOLPHIN_SECTION = 202
R_DOLPHIN_END = 203


def s16(val: int) -> int:
    val &= 0xFFFF
    return val - 0x10000 if val & 0x8000 else val


def s24_branch(word: int) -> int:
    li = word & 0x03FFFFFC
    return li - 0x04000000 if li & 0x02000000 else li


def s16_branch(word: int) -> int:
    bd = word & 0x0000FFFC
    return bd - 0x00010000 if bd & 0x00008000 else bd


def hex32(val: int | None) -> str | None:
    return f"0x{val:08X}" if val is not None else None


# ---------------------------------------------------------------------------
# Minimal PPC Gekko disassembler (for independent verification reports)
# ---------------------------------------------------------------------------

def disasm_word(pc: int, w: int) -> str:
    op = w >> 26
    rd = (w >> 21) & 31
    ra = (w >> 16) & 31
    rb = (w >> 11) & 31
    imm = w & 0xFFFF
    simm = s16(imm)

    if w == 0x60000000:
        return "nop"
    if w == 0x4E800020:
        return "blr"
    if w == 0x4E800420:
        return "bctr"
    if w == 0x4E800421:
        return "bctrl"
    if w == 0x4C000064:
        return "rfi"
    if op == 18:
        aa = (w >> 1) & 1
        lk = w & 1
        target = (s24_branch(w) & 0xFFFFFFFF) if aa else ((pc + s24_branch(w)) & 0xFFFFFFFF)
        mn = "b" + ("l" if lk else "") + ("a" if aa else "")
        return f"{mn:8s} 0x{target:08X}"
    if op == 16:
        bo = (w >> 21) & 31
        bi = (w >> 16) & 31
        lk = w & 1
        target = (pc + s16_branch(w)) & 0xFFFFFFFF
        mn = "bcl" if lk else "bc"
        return f"{mn:8s} {bo}, {bi}, 0x{target:08X}"
    if op == 15 and ra == 0:
        return f"{'lis':8s} r{rd}, 0x{imm:04X}"
    if op == 15:
        return f"{'addis':8s} r{rd}, r{ra}, 0x{imm:04X}"
    if op == 14 and ra == 0:
        return f"{'li':8s} r{rd}, {simm}"
    if op == 14:
        return f"{'addi':8s} r{rd}, r{ra}, {simm}"
    if op == 24:
        return f"{'ori':8s} r{ra}, r{rd}, 0x{imm:04X}"
    if op == 11:
        return f"{'cmpwi':8s} cr{rd >> 2}, r{ra}, {simm}"
    if op == 10:
        return f"{'cmplwi':8s} cr{rd >> 2}, r{ra}, 0x{imm:04X}"
    d_names = {
        32: "lwz", 33: "lwzu", 34: "lbz", 35: "lbzu",
        36: "stw", 37: "stwu", 38: "stb", 39: "stbu",
        40: "lhz", 41: "lhzu", 42: "lha", 43: "lhau",
        44: "sth", 45: "sthu", 46: "lmw", 47: "stmw",
        48: "lfs", 49: "lfsu", 50: "lfd", 51: "lfdu",
        52: "stfs", 53: "stfsu", 54: "stfd", 55: "stfdu",
    }
    if op in d_names:
        reg_pfx = "f" if op >= 48 else "r"
        return f"{d_names[op]:8s} {reg_pfx}{rd}, {simm}(r{ra})"
    if op == 31:
        xo = (w >> 1) & 0x3FF
        if xo == 339:
            spr = ((w >> 11) & 31) << 5 | ((w >> 16) & 31)
            if spr == 8:
                return f"{'mflr':8s} r{rd}"
            return f"{'mfspr':8s} r{rd}, {spr}"
        if xo == 467:
            spr = ((w >> 11) & 31) << 5 | ((w >> 16) & 31)
            if spr == 8:
                return f"{'mtlr':8s} r{rd}"
            if spr == 9:
                return f"{'mtctr':8s} r{rd}"
            return f"{'mtspr':8s} {spr}, r{rd}"
        if xo == 444 and rd == rb:
            return f"{'mr':8s} r{ra}, r{rd}"
        if xo == 444:
            return f"{'or':8s} r{ra}, r{rd}, r{rb}"
        if xo == 266:
            return f"{'add':8s} r{rd}, r{ra}, r{rb}"
        if xo == 40:
            return f"{'subf':8s} r{rd}, r{ra}, r{rb}"
        if xo == 0:
            return f"{'cmpw':8s} cr{rd >> 2}, r{ra}, r{rb}"
        if xo == 32:
            return f"{'cmplw':8s} cr{rd >> 2}, r{ra}, r{rb}"
        if xo == 23:
            return f"{'lwzx':8s} r{rd}, r{ra}, r{rb}"
        if xo == 151:
            return f"{'stwx':8s} r{rd}, r{ra}, r{rb}"
        if xo == 83:
            return f"{'mfmsr':8s} r{rd}"
        if xo == 146:
            return f"{'mtmsr':8s} r{rd}"
    if op == 21:
        sh = (w >> 11) & 31
        mb = (w >> 6) & 31
        me = (w >> 1) & 31
        return f"{'rlwinm':8s} r{ra}, r{rd}, {sh}, {mb}, {me}"
    return f".long    0x{w:08X}"


# ---------------------------------------------------------------------------
# Instruction masking for region-independent signatures
# ---------------------------------------------------------------------------

def opcode_signature(words: list[int]) -> list[int]:
    """Return register-insensitive opcode (+ extended opcode) signature."""
    sig: list[int] = []
    for w in words:
        op = w >> 26
        if op in (31, 59, 63, 4):
            xo = (w >> 1) & 0x3FF
            sig.append((op << 10) | xo)
        elif op == 18:
            sig.append((op << 10) | (w & 3))
        else:
            sig.append(op << 10)
    return sig


def mask_instruction_sequence(words: list[int], mask_cond_branches: bool = False) -> list[int]:
    """Return masked PPC words with relocated immediates and branch targets zeroed.

    Tracks `lis rD, hi` where `hi` is in MEM1 range (0x8000..0x8180) so that
    subsequent `addi`/`ori`/load/store instructions using `rD` also have their
    16-bit displacement masked. Also masks all `r13`/`r2` displacements and
    all `b`/`bl` targets.
    """
    masked: list[int] = []
    # Registers currently holding a MEM1 upper-16-bit address from `lis`.
    addr_regs: set[int] = set()

    for w in words:
        op = w >> 26
        rd = (w >> 21) & 31
        ra = (w >> 16) & 31
        imm = w & 0xFFFF

        if op == 18:  # b / bl / ba / bla
            masked.append(w & 0xFC000003)
            # Calls clobber volatile registers r0, r3..r12.
            if w & 1:
                addr_regs.difference_update({0, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12})
            continue

        if op == 16:  # bc / bcl
            if mask_cond_branches:
                masked.append(w & 0xFFFF0003)
            else:
                masked.append(w)
            continue

        if op == 15 and ra == 0:  # lis rD, imm
            if 0x8000 <= imm <= 0x8180:
                addr_regs.add(rd)
                masked.append(w & 0xFFFF0000)
            else:
                addr_regs.discard(rd)
                masked.append(w)
            continue

        if op in MEM_D_OPCODES:
            if ra in (2, 13) or ra in addr_regs:
                masked.append(w & 0xFFFF0000)
            else:
                masked.append(w)
            # Loads and addi overwrite rD.
            if op in (14, 32, 33, 34, 35, 40, 41, 42, 43, 46):
                addr_regs.discard(rd)
            continue

        if op == 24:  # ori rA, rS, imm
            if rd in addr_regs:
                masked.append(w & 0xFFFF0000)
                addr_regs.discard(ra)
            else:
                masked.append(w)
                addr_regs.discard(ra)
            continue

        # Any other instruction that writes to a GPR clears its addr_regs tag.
        if op in (7, 8, 12, 13, 15, 20, 21, 23, 25, 26, 27, 28, 29):
            dest = ra if op in (20, 21, 23, 25, 26, 27, 28, 29) else rd
            addr_regs.discard(dest)
        elif op == 31:
            xo = (w >> 1) & 0x3FF
            # mr rA, rS propagates addr_regs if rS is tagged.
            if xo == 444 and rd == ((w >> 11) & 31):
                if rd in addr_regs:
                    addr_regs.add(ra)
                else:
                    addr_regs.discard(ra)
            else:
                addr_regs.discard(rd)
                addr_regs.discard(ra)

        masked.append(w)
    return masked


# ---------------------------------------------------------------------------
# DOL representation, function discovery, and call graph
# ---------------------------------------------------------------------------

@dataclass
class FunctionInfo:
    start: int
    end: int  # exclusive
    words: list[int]
    masked: list[int]
    masked_hash: str
    callees: list[int] = field(default_factory=list)
    callers: list[int] = field(default_factory=list)
    index: int = 0

    @property
    def size(self) -> int:
        return self.end - self.start

    @property
    def insn_count(self) -> int:
        return len(self.words)


class DolImage:
    def __init__(self, dol_path: Path, boot_path: Path | None = None):
        self.dol_path = dol_path
        self.raw = dol_path.read_bytes()
        self.info = gcdisc.parse_dol(self.raw[:0x100])
        self.sha256 = hashlib.sha256(self.raw).hexdigest()
        self.sha1 = hashlib.sha1(self.raw).hexdigest()

        self.game_id = "UNKNOWN"
        self.revision = -1
        if boot_path and boot_path.is_file():
            boot = boot_path.read_bytes()
            if len(boot) >= 8:
                self.game_id = boot[0:6].decode("ascii", errors="replace")
                self.revision = boot[7]

        self.text_sections = [s for s in self.info.sections if s.kind == "text"]
        self.data_sections = [s for s in self.info.sections if s.kind == "data"]
        self.r2, self.r13 = self._find_sda_bases()

        self.functions: dict[int, FunctionInfo] = {}
        self.sorted_starts: list[int] = []
        self._discover_functions()

    def _find_sda_bases(self) -> tuple[int, int]:
        r2 = r13 = 0
        for s in self.text_sections:
            words = struct.unpack_from(f">{s.size // 4}I", self.raw, s.file_offset)
            for i in range(len(words) - 1):
                w = words[i]
                if (w >> 26) == 15 and ((w >> 16) & 31) == 0:
                    rd = (w >> 21) & 31
                    if rd in (2, 13):
                        w2 = words[i + 1]
                        if (w2 >> 26) == 24 and ((w2 >> 21) & 31) == rd and ((w2 >> 16) & 31) == rd:
                            val = ((w & 0xFFFF) << 16) | (w2 & 0xFFFF)
                            if rd == 2 and r2 == 0:
                                r2 = val
                            elif rd == 13 and r13 == 0:
                                r13 = val
            if r2 and r13:
                break
        return r2, r13

    def is_text(self, addr: int) -> bool:
        if addr & 3:
            return False
        for s in self.text_sections:
            if s.address <= addr < s.address + s.size:
                return True
        return False

    def is_data_or_bss(self, addr: int) -> bool:
        for s in self.data_sections:
            if s.address <= addr < s.address + s.size:
                return True
        return self.info.bss_address <= addr < self.info.bss_address + self.info.bss_size

    def read_bytes(self, addr: int, size: int) -> bytes | None:
        for s in self.info.sections:
            if s.address <= addr and addr + size <= s.address + s.size:
                off = s.file_offset + (addr - s.address)
                return self.raw[off : off + size]
        return None

    def read_u32(self, addr: int) -> int | None:
        b = self.read_bytes(addr, 4)
        return struct.unpack(">I", b)[0] if b is not None else None

    def read_words(self, addr: int, count: int) -> list[int] | None:
        b = self.read_bytes(addr, count * 4)
        if b is None:
            return None
        return list(struct.unpack(f">{count}I", b))

    def read_cstring(self, addr: int, max_len: int = 128) -> str | None:
        for s in self.data_sections:
            if s.address <= addr < s.address + s.size:
                off = s.file_offset + (addr - s.address)
                end = self.raw.find(b"\x00", off, min(len(self.raw), off + max_len))
                if end == -1:
                    return None
                return self.raw[off:end].decode("ascii", errors="replace")
        return None

    def _discover_functions(self) -> None:
        starts: set[int] = set()
        for s in self.text_sections:
            starts.add(s.address)
        starts.add(self.info.entry_point)

        # 1. All `bl` targets in text sections.
        for s in self.text_sections:
            words = struct.unpack_from(f">{s.size // 4}I", self.raw, s.file_offset)
            base = s.address
            for i, w in enumerate(words):
                if (w >> 26) == 18 and (w & 1) == 1 and (w & 2) == 0:
                    target = (base + i * 4 + s24_branch(w)) & 0xFFFFFFFF
                    if self.is_text(target):
                        starts.add(target)

        # 2. Code pointers in data sections that land on a typical prologue or after blr/pad.
        for ds in self.data_sections:
            words = struct.unpack_from(f">{ds.size // 4}I", self.raw, ds.file_offset)
            for w in words:
                if self.is_text(w):
                    insn = self.read_u32(w)
                    prev = self.read_u32(w - 4)
                    if insn is None:
                        continue
                    is_prologue = (
                        insn == 0x7C0802A6  # mflr r0
                        or (insn & 0xFFFF8000) == 0x94218000  # stwu r1, -N(r1)
                        or prev in (0x4E800020, 0x00000000, 0x4C000064)
                    )
                    if is_prologue:
                        starts.add(w)

        # 3. Standard prologues right after blr / rfi / zero-padding.
        for s in self.text_sections:
            words = struct.unpack_from(f">{s.size // 4}I", self.raw, s.file_offset)
            base = s.address
            n = len(words)
            for i in range(1, n):
                prev = words[i - 1]
                cur = words[i]
                if cur == 0:
                    continue
                if prev == 0x4E800020 or prev == 0x00000000 or prev == 0x4C000064:
                    # Only add if it looks like a real function start (not a jump-table case)
                    # Jump-table cases usually don't start with stwu r1,-N / mflr r0,
                    # and small leaf functions right after blr are also common.
                    if (
                        cur == 0x7C0802A6
                        or (cur & 0xFFFF8000) == 0x94218000
                        or prev == 0x00000000
                    ):
                        starts.add(base + i * 4)

        # Build FunctionInfo per section, trimming trailing zero padding.
        sorted_all = sorted(starts)
        self.sorted_starts = []
        for s in self.text_sections:
            sec_end = s.address + s.size
            sec_starts = [a for a in sorted_all if s.address <= a < sec_end]
            for idx, st in enumerate(sec_starts):
                en = sec_starts[idx + 1] if idx + 1 < len(sec_starts) else sec_end
                # Trim trailing 0x00000000 padding.
                n_words = (en - st) // 4
                words = self.read_words(st, n_words)
                if not words:
                    continue
                while len(words) > 1 and words[-1] == 0:
                    words.pop()
                en = st + len(words) * 4
                masked = mask_instruction_sequence(words)
                h = hashlib.sha1(struct.pack(f">{len(masked)}I", *masked)).hexdigest()[:16]
                fn = FunctionInfo(
                    start=st,
                    end=en,
                    words=words,
                    masked=masked,
                    masked_hash=h,
                    index=len(self.sorted_starts),
                )
                self.functions[st] = fn
                self.sorted_starts.append(st)

        # Build call graph (direct `bl` calls).
        for st, fn in self.functions.items():
            for i, w in enumerate(fn.words):
                if (w >> 26) == 18 and (w & 1) == 1 and (w & 2) == 0:
                    tgt = (st + i * 4 + s24_branch(w)) & 0xFFFFFFFF
                    if tgt in self.functions:
                        fn.callees.append(tgt)
                        self.functions[tgt].callers.append(st)

    def containing_function(self, addr: int) -> FunctionInfo | None:
        """Return the FunctionInfo whose [start, end) contains `addr`."""
        lo, hi = 0, len(self.sorted_starts) - 1
        ans = -1
        while lo <= hi:
            mid = (lo + hi) // 2
            if self.sorted_starts[mid] <= addr:
                ans = mid
                lo = mid + 1
            else:
                hi = mid - 1
        if ans < 0:
            return None
        fn = self.functions[self.sorted_starts[ans]]
        return fn if fn.start <= addr < fn.end else None

    def extract_references(self, fn: FunctionInfo) -> list[tuple[int, str, int]]:
        """Extract (insn_idx, kind, value) references inside `fn`.

        kind is one of:
          - 'r13': signed 16-bit offset from r13
          - 'r2':  signed 16-bit offset from r2
          - 'abs': 32-bit MEM1 address formed by lis + addi/ori/load/store
          - 'call': target address of a `bl`
        """
        refs: list[tuple[int, str, int]] = []
        lis_val: dict[int, int] = {}

        for i, w in enumerate(fn.words):
            op = w >> 26
            rd = (w >> 21) & 31
            ra = (w >> 16) & 31
            imm = w & 0xFFFF
            simm = s16(imm)

            if op == 18 and (w & 1) == 1 and (w & 2) == 0:
                tgt = (fn.start + i * 4 + s24_branch(w)) & 0xFFFFFFFF
                refs.append((i, "call", tgt))
                for reg in (0, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12):
                    lis_val.pop(reg, None)
                continue

            if op == 15 and ra == 0:  # lis
                if 0x8000 <= imm <= 0x8180:
                    lis_val[rd] = imm << 16
                else:
                    lis_val.pop(rd, None)
                continue

            if op in MEM_D_OPCODES:
                if ra == 13:
                    refs.append((i, "r13", simm))
                    refs.append((i, "abs", (self.r13 + simm) & 0xFFFFFFFF))
                elif ra == 2:
                    refs.append((i, "r2", simm))
                    refs.append((i, "abs", (self.r2 + simm) & 0xFFFFFFFF))
                elif ra in lis_val:
                    addr = (lis_val[ra] + simm) & 0xFFFFFFFF
                    if MEM1_START <= addr < MEM1_END:
                        refs.append((i, "abs", addr))
                if op in (14, 32, 33, 34, 35, 40, 41, 42, 43, 46):
                    lis_val.pop(rd, None)
                continue

            if op == 24:  # ori rA, rS, imm
                if rd in lis_val:
                    addr = (lis_val[rd] | imm) & 0xFFFFFFFF
                    if MEM1_START <= addr < MEM1_END:
                        refs.append((i, "abs", addr))
                lis_val.pop(ra, None)
                continue

            if op in (7, 8, 12, 13, 15, 20, 21, 23, 25, 26, 27, 28, 29):
                dest = ra if op in (20, 21, 23, 25, 26, 27, 28, 29) else rd
                lis_val.pop(dest, None)
            elif op == 31:
                xo = (w >> 1) & 0x3FF
                if xo == 444 and rd == ((w >> 11) & 31):
                    if rd in lis_val:
                        lis_val[ra] = lis_val[rd]
                    else:
                        lis_val.pop(ra, None)
                else:
                    lis_val.pop(rd, None)
                    lis_val.pop(ra, None)

        return refs


# ---------------------------------------------------------------------------
# Multi-stage Function Matcher
# ---------------------------------------------------------------------------

@dataclass
class MatchResult:
    usa: int | None
    ported: int | None
    status: str  # "matched", "ambiguous", "missing"
    method: str
    confidence: str  # "high", "medium", "low", "none"
    note: str = ""
    candidates: list[int] = field(default_factory=list)


class FunctionMatcher:
    """Matches USA main.dol functions to a target region's main.dol."""

    def __init__(self, usa: DolImage, target: DolImage):
        self.usa = usa
        self.target = target
        self.usa_to_tgt: dict[int, MatchResult] = {}
        self.tgt_to_usa: dict[int, int] = {}

        # Index target functions by exact masked hash.
        self.tgt_by_hash: dict[str, list[int]] = defaultdict(list)
        for st, fn in target.functions.items():
            self.tgt_by_hash[fn.masked_hash].append(st)

        # Index USA functions by exact masked hash.
        self.usa_by_hash: dict[str, list[int]] = defaultdict(list)
        for st, fn in usa.functions.items():
            self.usa_by_hash[fn.masked_hash].append(st)

        self._run_global_matching()

    def _record(self, usa_addr: int, tgt_addr: int, method: str, confidence: str, note: str = "") -> None:
        self.usa_to_tgt[usa_addr] = MatchResult(
            usa=usa_addr,
            ported=tgt_addr,
            status="matched",
            method=method,
            confidence=confidence,
            note=note,
        )
        self.tgt_to_usa[tgt_addr] = usa_addr

    def _run_global_matching(self) -> None:
        # Fast path: identical DOLs (USA -> USA self-check).
        if self.usa.sha256 == self.target.sha256:
            for st in self.usa.sorted_starts:
                self._record(st, st, "identical_binary", "high")
            return

        # Pass 1: Unique exact masked signature (1-to-1).
        for h, usa_list in self.usa_by_hash.items():
            tgt_list = self.tgt_by_hash.get(h, [])
            if len(usa_list) == 1 and len(tgt_list) == 1:
                u, t = usa_list[0], tgt_list[0]
                if self.usa.functions[u].masked == self.target.functions[t].masked:
                    self._record(u, t, "masked_signature_exact", "high")

        # Pass 2: Iterative disambiguation of non-unique exact masked signatures
        # via call graph and neighbor order.
        for _round in range(6):
            added = 0
            for h, usa_list in self.usa_by_hash.items():
                tgt_list = self.tgt_by_hash.get(h, [])
                if not tgt_list:
                    continue
                unmatched_u = [u for u in usa_list if u not in self.usa_to_tgt]
                unmatched_t = [t for t in tgt_list if t not in self.tgt_to_usa]
                if not unmatched_u or not unmatched_t:
                    continue

                if len(unmatched_u) == 1 and len(unmatched_t) == 1:
                    u, t = unmatched_u[0], unmatched_t[0]
                    if self.usa.functions[u].masked == self.target.functions[t].masked:
                        self._record(u, t, "masked_signature_residual", "high")
                        added += 1
                        continue

                for u in unmatched_u:
                    fn_u = self.usa.functions[u]
                    cands = [t for t in unmatched_t if self.target.functions[t].masked == fn_u.masked]
                    if not cands:
                        continue

                    # Filter/score by call graph.
                    cg_scores: list[tuple[int, int]] = []
                    for t in cands:
                        fn_t = self.target.functions[t]
                        score = self._call_graph_overlap(fn_u, fn_t)
                        cg_scores.append((score, t))
                    cg_scores.sort(reverse=True)
                    if cg_scores[0][0] > 0 and (len(cg_scores) == 1 or cg_scores[0][0] > cg_scores[1][0]):
                        best_t = cg_scores[0][1]
                        if best_t not in self.tgt_to_usa:
                            self._record(u, best_t, "masked_signature+call_graph", "high")
                            unmatched_t.remove(best_t)
                            added += 1
                            continue

                    # Filter by neighbor window in target.
                    lo_t, hi_t = self._neighbor_window(u, max_hops=8)
                    if lo_t is not None and hi_t is not None and lo_t < hi_t:
                        in_win = [t for t in cands if lo_t < t < hi_t]
                        if len(in_win) == 1 and in_win[0] not in self.tgt_to_usa:
                            self._record(u, in_win[0], "masked_signature+neighbor_order", "high")
                            unmatched_t.remove(in_win[0])
                            added += 1
            if added == 0:
                break

    def _call_graph_overlap(self, fn_u: FunctionInfo, fn_t: FunctionInfo) -> int:
        score = 0
        # Matched callees.
        mapped_callees = {
            self.usa_to_tgt[c].ported
            for c in fn_u.callees
            if c in self.usa_to_tgt and self.usa_to_tgt[c].ported is not None
        }
        if mapped_callees:
            score += 2 * len(mapped_callees.intersection(fn_t.callees))
        # Matched callers.
        mapped_callers = {
            self.usa_to_tgt[c].ported
            for c in fn_u.callers
            if c in self.usa_to_tgt and self.usa_to_tgt[c].ported is not None
        }
        if mapped_callers:
            score += 2 * len(mapped_callers.intersection(fn_t.callers))
        return score

    def _neighbor_window(self, usa_addr: int, max_hops: int = 12) -> tuple[int | None, int | None]:
        fn = self.usa.functions.get(usa_addr)
        if fn is None:
            return None, None
        idx = fn.index
        lo_t = None
        for step in range(1, max_hops + 1):
            if idx - step < 0:
                break
            prev_u = self.usa.sorted_starts[idx - step]
            m = self.usa_to_tgt.get(prev_u)
            if m and m.ported is not None:
                lo_t = m.ported
                break
        hi_t = None
        for step in range(1, max_hops + 1):
            if idx + step >= len(self.usa.sorted_starts):
                break
            next_u = self.usa.sorted_starts[idx + step]
            m = self.usa_to_tgt.get(next_u)
            if m and m.ported is not None:
                hi_t = m.ported
                break
        return lo_t, hi_t

    def match_function(self, usa_addr: int) -> MatchResult:
        """Return match for a USA function start, running fuzzy matching if needed."""
        if usa_addr in self.usa_to_tgt:
            return self.usa_to_tgt[usa_addr]

        fn_u = self.usa.functions.get(usa_addr)
        if fn_u is None:
            return MatchResult(usa_addr, None, "missing", "not_a_function_start", "none")

        # Gather candidate target functions from neighbor window + call graph.
        cands: set[int] = set()
        lo_t, hi_t = self._neighbor_window(usa_addr, max_hops=16)
        if lo_t is not None and hi_t is not None and lo_t < hi_t:
            for t in self.target.sorted_starts:
                if lo_t < t < hi_t and t not in self.tgt_to_usa:
                    cands.add(t)

        # Also add unmatched functions called by matched callers or calling matched callees.
        for c in fn_u.callers:
            m = self.usa_to_tgt.get(c)
            if m and m.ported is not None:
                for t in self.target.functions[m.ported].callees:
                    if t not in self.tgt_to_usa:
                        cands.add(t)
        for c in fn_u.callees:
            m = self.usa_to_tgt.get(c)
            if m and m.ported is not None:
                for t in self.target.functions[m.ported].callers:
                    if t not in self.tgt_to_usa:
                        cands.add(t)

        if not cands:
            return MatchResult(usa_addr, None, "missing", "no_candidates_in_window", "none")

        u_relaxed = mask_instruction_sequence(fn_u.words, mask_cond_branches=True)
        u_counter = Counter(u_relaxed)
        u_ops = opcode_signature(fn_u.words)

        scored: list[tuple[float, float, float, int, int]] = []
        for t in cands:
            fn_t = self.target.functions[t]
            cg = self._call_graph_overlap(fn_u, fn_t)
            t_relaxed = mask_instruction_sequence(fn_t.words, mask_cond_branches=True)

            # Fast bag-of-instructions Dice before expensive SequenceMatcher.
            t_counter = Counter(t_relaxed)
            inter = sum((u_counter & t_counter).values())
            dice = (2.0 * inter) / max(1, len(u_relaxed) + len(t_relaxed))
            if dice < 0.35 and cg == 0:
                continue

            seq_ratio = difflib.SequenceMatcher(None, u_relaxed, t_relaxed, autojunk=False).ratio()
            t_ops = opcode_signature(fn_t.words)
            op_ratio = difflib.SequenceMatcher(None, u_ops, t_ops, autojunk=False).ratio()
            in_win = lo_t is not None and hi_t is not None and lo_t < t < hi_t
            in_win_bonus = 0.08 if in_win else 0.0
            cg_bonus = min(0.35, cg * 0.07)
            total = seq_ratio + 0.25 * op_ratio + in_win_bonus + cg_bonus
            scored.append((total, seq_ratio, op_ratio, cg, t))

        if not scored:
            return MatchResult(usa_addr, None, "missing", "fuzzy_no_match", "none")

        scored.sort(reverse=True)
        best_total, best_seq, best_op, best_cg, best_t = scored[0]
        second_total = scored[1][0] if len(scored) > 1 else 0.0
        second_seq = scored[1][1] if len(scored) > 1 else 0.0
        margin = best_total - second_total
        best_in_win = lo_t is not None and hi_t is not None and lo_t < best_t < hi_t

        # 1. Near-exact masked match (e.g. single struct-size constant change in templated getters).
        if best_seq >= 0.95 and (len(scored) == 1 or best_seq > second_seq + 0.005) and (best_in_win or best_cg >= 4):
            conf = "high" if (best_seq >= 0.96 and best_in_win) else "medium"
            res = MatchResult(
                usa=usa_addr,
                ported=best_t,
                status="matched",
                method="fuzzy_near_exact+neighbor",
                confidence=conf,
                note=f"seq={best_seq:.3f}, op={best_op:.3f}, cg={best_cg}, seq_margin={best_seq - second_seq:.3f}",
            )
            self.usa_to_tgt[usa_addr] = res
            self.tgt_to_usa[best_t] = usa_addr
            return res

        # 2. Strong masked match with clear overall margin.
        if best_seq >= 0.72 and (margin >= 0.12 or len(scored) == 1):
            conf = "high" if (best_seq >= 0.90 and margin >= 0.15) else "medium"
            res = MatchResult(
                usa=usa_addr,
                ported=best_t,
                status="matched",
                method="fuzzy_signature+call_graph+neighbor",
                confidence=conf,
                note=f"seq={best_seq:.3f}, op={best_op:.3f}, cg={best_cg}, margin={margin:.3f}",
            )
            self.usa_to_tgt[usa_addr] = res
            self.tgt_to_usa[best_t] = usa_addr
            return res

        # 3. Register-reallocated match: high opcode similarity + strong call-graph + clear margin.
        if best_op >= 0.78 and best_cg >= 4 and margin >= 0.15 and best_in_win:
            res = MatchResult(
                usa=usa_addr,
                ported=best_t,
                status="matched",
                method="fuzzy_opcode+call_graph+neighbor",
                confidence="medium",
                note=f"seq={best_seq:.3f}, op={best_op:.3f}, cg={best_cg}, margin={margin:.3f}",
            )
            self.usa_to_tgt[usa_addr] = res
            self.tgt_to_usa[best_t] = usa_addr
            return res

        return MatchResult(
            usa=usa_addr,
            ported=None,
            status="ambiguous" if (best_seq >= 0.50 or best_op >= 0.70) else "missing",
            method="fuzzy_failed",
            confidence="none",
            note=f"best=0x{best_t:08X} seq={best_seq:.3f} op={best_op:.3f} cg={best_cg} margin={margin:.3f}",
            candidates=[x[4] for x in scored[:5]],
        )

    def match_code_address(self, usa_addr: int, window: int = 6) -> MatchResult:
        """Port either a function start or a mid-function code address."""
        if self.usa.sha256 == self.target.sha256:
            return MatchResult(usa_addr, usa_addr, "matched", "identical_binary", "high")

        if usa_addr in self.usa.functions:
            return self.match_function(usa_addr)

        fn_u = self.usa.containing_function(usa_addr)
        if fn_u is None:
            return MatchResult(usa_addr, None, "missing", "no_containing_function", "none")

        fn_match = self.match_function(fn_u.start)
        if fn_match.status != "matched" or fn_match.ported is None:
            return MatchResult(
                usa_addr,
                None,
                fn_match.status,
                f"containing_fn_failed({hex32(fn_u.start)})",
                "none",
                note=fn_match.note,
            )

        fn_t = self.target.functions[fn_match.ported]
        off_idx = (usa_addr - fn_u.start) // 4

        # Case 1: identical masked function -> exact same offset.
        if fn_u.masked == fn_t.masked and off_idx < len(fn_t.words):
            return MatchResult(
                usa=usa_addr,
                ported=fn_t.start + off_idx * 4,
                status="matched",
                method="mid_function_exact_offset",
                confidence=fn_match.confidence,
                note=f"in {hex32(fn_u.start)} -> {hex32(fn_t.start)} +0x{off_idx * 4:X}",
            )

        # Case 2: align instructions with SequenceMatcher on masked words.
        u_m = mask_instruction_sequence(fn_u.words, mask_cond_branches=True)
        t_m = mask_instruction_sequence(fn_t.words, mask_cond_branches=True)
        sm = difflib.SequenceMatcher(None, u_m, t_m, autojunk=False)
        for tag, i1, i2, j1, j2 in sm.get_opcodes():
            if tag == "equal" and i1 <= off_idx < i2:
                tgt_idx = j1 + (off_idx - i1)
                return MatchResult(
                    usa=usa_addr,
                    ported=fn_t.start + tgt_idx * 4,
                    status="matched",
                    method="mid_function_lcs_aligned",
                    confidence="high" if fn_match.confidence == "high" else "medium",
                    note=f"in {hex32(fn_u.start)} -> {hex32(fn_t.start)} +0x{tgt_idx * 4:X}",
                )

        # Case 3: local masked window search inside fn_t.
        w_start = max(0, off_idx - window)
        w_end = min(len(u_m), off_idx + window + 1)
        needle = u_m[w_start:w_end]
        rel = off_idx - w_start
        hits = []
        for j in range(len(t_m) - len(needle) + 1):
            if t_m[j : j + len(needle)] == needle:
                hits.append(j + rel)
        if len(hits) == 1:
            return MatchResult(
                usa=usa_addr,
                ported=fn_t.start + hits[0] * 4,
                status="matched",
                method="mid_function_window",
                confidence="medium",
                note=f"in {hex32(fn_u.start)} -> {hex32(fn_t.start)} +0x{hits[0] * 4:X}",
            )

        return MatchResult(
            usa=usa_addr,
            ported=None,
            status="ambiguous" if len(hits) > 1 else "missing",
            method="mid_function_align_failed",
            confidence="none",
            note=f"in {hex32(fn_u.start)} -> {hex32(fn_t.start)}",
        )

    def port_code_snippet(self, usa_addr: int, size_bytes: int) -> MatchResult:
        """Port a standalone code snippet (e.g., real-mode vectors) by masked bytes."""
        if self.usa.sha256 == self.target.sha256:
            return MatchResult(usa_addr, usa_addr, "matched", "identical_binary", "high")

        count = size_bytes // 4
        u_words = self.usa.read_words(usa_addr, count)
        if u_words is None:
            return MatchResult(usa_addr, None, "missing", "usa_snippet_unreadable", "none")
        u_masked = mask_instruction_sequence(u_words)

        # Search all text sections of target for exact masked sequence.
        hits: list[int] = []
        for s in self.target.text_sections:
            sec_words = list(struct.unpack_from(f">{s.size // 4}I", self.target.raw, s.file_offset))
            sec_masked = mask_instruction_sequence(sec_words)
            first = u_masked[0]
            for i in range(len(sec_masked) - count + 1):
                if sec_masked[i] == first and sec_masked[i : i + count] == u_masked:
                    hits.append(s.address + i * 4)

        if len(hits) == 1:
            return MatchResult(usa_addr, hits[0], "matched", "snippet_masked_exact", "high")
        if len(hits) > 1:
            return MatchResult(
                usa_addr, None, "ambiguous", "snippet_multiple_hits", "none",
                candidates=hits[:5],
            )
        # Fallback to function matching.
        return self.match_code_address(usa_addr)


# ---------------------------------------------------------------------------
# Data & r13/r2 Reference Porting
# ---------------------------------------------------------------------------

class DataReferencePorter:
    """Ports data addresses and r13/r2 offsets by following matched-function references."""

    def __init__(self, matcher: FunctionMatcher):
        self.matcher = matcher
        self.usa = matcher.usa
        self.target = matcher.target

        # Precompute reference indices over all USA functions.
        self.usa_r13_refs: dict[int, list[tuple[int, int]]] = defaultdict(list)  # offset -> [(fn, insn_idx)]
        self.usa_r2_refs: dict[int, list[tuple[int, int]]] = defaultdict(list)
        self.usa_abs_refs: dict[int, list[tuple[int, int]]] = defaultdict(list)  # addr -> [(fn, insn_idx)]

        for st, fn in self.usa.functions.items():
            for idx, kind, val in self.usa.extract_references(fn):
                if kind == "r13":
                    self.usa_r13_refs[val].append((st, idx))
                elif kind == "r2":
                    self.usa_r2_refs[val].append((st, idx))
                elif kind == "abs":
                    self.usa_abs_refs[val].append((st, idx))

    def _align_index(self, fn_u: FunctionInfo, fn_t: FunctionInfo, idx_u: int) -> int | None:
        if fn_u.masked == fn_t.masked and idx_u < len(fn_t.words):
            return idx_u
        u_m = mask_instruction_sequence(fn_u.words, mask_cond_branches=True)
        t_m = mask_instruction_sequence(fn_t.words, mask_cond_branches=True)
        sm = difflib.SequenceMatcher(None, u_m, t_m, autojunk=False)
        for tag, i1, i2, j1, j2 in sm.get_opcodes():
            if tag == "equal" and i1 <= idx_u < i2:
                return j1 + (idx_u - i1)
        return None

    def _collect_target_values(
        self,
        sites: list[tuple[int, int]],
        ref_kind: str,
        anchor_fns: list[int] | None = None,
    ) -> Counter[int]:
        votes: Counter[int] = Counter()
        anchor_set = set(anchor_fns) if anchor_fns else None

        # Prefer anchor functions first if supplied; otherwise use all matched sites.
        filtered = [s for s in sites if anchor_set is None or s[0] in anchor_set]
        if not filtered:
            filtered = sites

        # Cache target extracted refs per target function.
        tgt_ref_cache: dict[int, dict[tuple[int, str], int]] = {}
        for fn_u_addr, idx_u in filtered:
            m = self.matcher.match_function(fn_u_addr)
            if m.status != "matched" or m.ported is None:
                continue
            fn_u = self.usa.functions[fn_u_addr]
            fn_t = self.target.functions[m.ported]
            idx_t = self._align_index(fn_u, fn_t, idx_u)
            if idx_t is None:
                continue
            if fn_t.start not in tgt_ref_cache:
                ref_map: dict[tuple[int, str], int] = {}
                for r_idx, r_kind, r_val in self.target.extract_references(fn_t):
                    ref_map[(r_idx, r_kind)] = r_val
                tgt_ref_cache[fn_t.start] = ref_map
            val = tgt_ref_cache[fn_t.start].get((idx_t, ref_kind))
            if val is not None:
                votes[val] += 1
        return votes

    def port_r13_offset(self, usa_offset: int, anchor_fns: list[int] | None = None) -> MatchResult:
        if self.usa.sha256 == self.target.sha256:
            return MatchResult(usa_offset, usa_offset, "matched", "identical_binary", "high")

        sites = self.usa_r13_refs.get(usa_offset, [])
        if not sites:
            return MatchResult(usa_offset, None, "missing", "no_usa_r13_refs", "none")

        votes = self._collect_target_values(sites, "r13", anchor_fns=anchor_fns)
        if not votes:
            return MatchResult(usa_offset, None, "missing", "r13_ref_no_target_votes", "none")

        top = votes.most_common()
        best_val, best_cnt = top[0]
        total = sum(votes.values())
        if len(top) == 1:
            return MatchResult(
                usa_offset, best_val, "matched", "r13_ref_consensus", "high",
                note=f"votes={best_cnt}/{total}",
            )
        if best_cnt >= 3 and best_cnt / total >= 0.85:
            return MatchResult(
                usa_offset, best_val, "matched", "r13_ref_majority", "medium",
                note=f"votes={best_cnt}/{total}, runner_up={top[1][0]}({top[1][1]})",
            )
        return MatchResult(
            usa_offset, None, "ambiguous", "r13_ref_conflict", "none",
            note=f"votes={top[:4]}",
            candidates=[v for v, _ in top[:5]],
        )

    def port_r2_offset(self, usa_offset: int, anchor_fns: list[int] | None = None) -> MatchResult:
        if self.usa.sha256 == self.target.sha256:
            return MatchResult(usa_offset, usa_offset, "matched", "identical_binary", "high")

        sites = self.usa_r2_refs.get(usa_offset, [])
        if not sites:
            return MatchResult(usa_offset, None, "missing", "no_usa_r2_refs", "none")

        votes = self._collect_target_values(sites, "r2", anchor_fns=anchor_fns)
        if not votes:
            return MatchResult(usa_offset, None, "missing", "r2_ref_no_target_votes", "none")

        top = votes.most_common()
        best_val, best_cnt = top[0]
        total = sum(votes.values())
        if len(top) == 1:
            return MatchResult(
                usa_offset, best_val, "matched", "r2_ref_consensus", "high",
                note=f"votes={best_cnt}/{total}",
            )
        if best_cnt >= 2 and best_cnt / total >= 0.85:
            return MatchResult(
                usa_offset, best_val, "matched", "r2_ref_majority", "medium",
                note=f"votes={best_cnt}/{total}, runner_up={top[1][0]}({top[1][1]})",
            )
        return MatchResult(
            usa_offset, None, "ambiguous", "r2_ref_conflict", "none",
            note=f"votes={top[:4]}",
            candidates=[v for v, _ in top[:5]],
        )

    def port_data_address(self, usa_addr: int, anchor_fns: list[int] | None = None) -> MatchResult:
        if self.usa.sha256 == self.target.sha256:
            return MatchResult(usa_addr, usa_addr, "matched", "identical_binary", "high")

        sites = self.usa_abs_refs.get(usa_addr, [])
        # If no direct reference to exact base, try nearby base within -0x40..+0x40
        # (e.g., struct field accessed via base+offset).
        if not sites:
            for delta in range(4, 0x44, 4):
                if (usa_addr + delta) in self.usa_abs_refs:
                    sub_votes = self._collect_target_values(
                        self.usa_abs_refs[usa_addr + delta], "abs", anchor_fns=anchor_fns
                    )
                    if len(sub_votes) == 1:
                        t_val, cnt = sub_votes.most_common(1)[0]
                        return MatchResult(
                            usa_addr,
                            t_val - delta,
                            "matched",
                            "data_ref_via_field_offset",
                            "high" if cnt >= 2 else "medium",
                            note=f"via +0x{delta:X}, votes={cnt}",
                        )
            return MatchResult(usa_addr, None, "missing", "no_usa_data_refs", "none")

        votes = self._collect_target_values(sites, "abs", anchor_fns=anchor_fns)
        if not votes:
            return MatchResult(usa_addr, None, "missing", "data_ref_no_target_votes", "none")

        top = votes.most_common()
        best_val, best_cnt = top[0]
        total = sum(votes.values())
        if len(top) == 1:
            return MatchResult(
                usa_addr, best_val, "matched", "data_ref_consensus", "high",
                note=f"votes={best_cnt}/{total}",
            )
        if best_cnt >= 2 and best_cnt / total >= 0.85:
            return MatchResult(
                usa_addr, best_val, "matched", "data_ref_majority", "medium",
                note=f"votes={best_cnt}/{total}, runner_up={hex32(top[1][0])}({top[1][1]})",
            )
        return MatchResult(
            usa_addr, None, "ambiguous", "data_ref_conflict", "none",
            note=f"votes={[(hex32(v), c) for v, c in top[:4]]}",
            candidates=[v for v, _ in top[:5]],
        )


# ---------------------------------------------------------------------------
# REL loader and patch offset porter
# ---------------------------------------------------------------------------

class RelImage:
    def __init__(self, path: Path):
        self.path = path
        self.name = path.name
        self.data = path.read_bytes()
        self.sha1 = hashlib.sha1(self.data).hexdigest()
        self.module_id, = struct.unpack_from(">I", self.data, 0)
        count, table = struct.unpack_from(">2I", self.data, 0x0C)
        self.bss_size, = struct.unpack_from(">I", self.data, 0x20)
        self.sections: list[tuple[int, int]] = [
            struct.unpack_from(">2I", self.data, table + i * 8) for i in range(count)
        ]
        # Map (section_idx, offset_in_section) -> (reloc_type, target_module, target_sec, addend)
        self.relocs: dict[tuple[int, int], tuple[int, int, int, int]] = {}
        self._parse_relocs()

    def _parse_relocs(self) -> None:
        imp_off, imp_size = struct.unpack_from(">2I", self.data, 0x28)
        for pos in range(imp_off, imp_off + imp_size, 8):
            mod_id, off = struct.unpack_from(">2I", self.data, pos)
            cur_sec = 0
            cur_off = 0
            while off + 8 <= len(self.data):
                delta, rtype, target_sec, addend = struct.unpack_from(">HBBI", self.data, off)
                off += 8
                if rtype == R_DOLPHIN_END:
                    break
                if rtype == R_DOLPHIN_SECTION:
                    cur_sec = target_sec
                    cur_off = 0
                    continue
                cur_off += delta
                if rtype == R_DOLPHIN_NOP:
                    continue
                self.relocs[(cur_sec, cur_off)] = (rtype, mod_id, target_sec, addend)

    def section_words(self, sec_idx: int) -> list[int]:
        off, size = self.sections[sec_idx]
        off &= ~1
        return list(struct.unpack_from(f">{size // 4}I", self.data, off))

    def masked_text_words(self, sec_idx: int = 1) -> list[int]:
        words = self.section_words(sec_idx)
        masked = mask_instruction_sequence(words, mask_cond_branches=True)
        # Also mask any instruction explicitly touched by a REL relocation.
        for i in range(len(masked)):
            byte_off = i * 4
            # Check both +0 and +2 (ADDR16_LO/HI/HA point to byte_off + 2).
            rel = self.relocs.get((sec_idx, byte_off)) or self.relocs.get((sec_idx, byte_off + 2))
            if rel is not None:
                rtype = rel[0]
                if rtype == R_PPC_REL24:
                    masked[i] &= 0xFC000003
                elif rtype in (R_PPC_ADDR16_LO, R_PPC_ADDR16_HI, R_PPC_ADDR16_HA):
                    masked[i] &= 0xFFFF0000
                elif rtype == R_PPC_ADDR32:
                    masked[i] = 0
        return masked


def port_rel_code_offset(usa_rel: RelImage, tgt_rel: RelImage, sec_idx: int, usa_off: int) -> MatchResult:
    if usa_rel.sha1 == tgt_rel.sha1:
        return MatchResult(usa_off, usa_off, "matched", "identical_rel", "high")

    u_m = usa_rel.masked_text_words(sec_idx)
    t_m = tgt_rel.masked_text_words(sec_idx)
    idx = usa_off // 4
    if idx >= len(u_m):
        return MatchResult(usa_off, None, "missing", "rel_offset_oob", "none")

    # Try decreasing window sizes around `idx`.
    for radius in (12, 8, 5):
        lo = max(0, idx - radius)
        hi = min(len(u_m), idx + radius + 1)
        needle = u_m[lo:hi]
        rel = idx - lo
        hits = []
        first = needle[0]
        nlen = len(needle)
        for j in range(len(t_m) - nlen + 1):
            if t_m[j] == first and t_m[j : j + nlen] == needle:
                hits.append((j + rel) * 4)
        if len(hits) == 1:
            return MatchResult(
                usa_off, hits[0], "matched", f"rel_masked_window_r{radius}", "high"
            )
        if len(hits) > 1 and radius == 12:
            # Disambiguate by closest offset if all hits are exact copies, else ambiguous.
            continue

    # Fuzzy fallback: step-1 sliding window over exact target instruction matches
    # (handles register reallocation such as r30 -> r29 around the patch site).
    radius = 10
    lo = max(0, idx - radius)
    hi = min(len(u_m), idx + radius + 1)
    needle = u_m[lo:hi]
    needle_ops = opcode_signature(needle)
    rel = idx - lo
    nlen = len(needle)
    target_word = u_m[idx]
    u_cnt = Counter(needle_ops)

    t_ops_all = opcode_signature(t_m)
    scored: list[tuple[float, float, int]] = []
    for cand_idx in range(rel, len(t_m) - (nlen - rel) + 1):
        if t_m[cand_idx] != target_word:
            continue
        j = cand_idx - rel
        win_ops = t_ops_all[j : j + nlen]
        inter = sum((u_cnt & Counter(win_ops)).values())
        if inter < nlen * 0.70:
            continue
        op_r = difflib.SequenceMatcher(None, needle_ops, win_ops, autojunk=False).ratio()
        seq_r = difflib.SequenceMatcher(None, needle, t_m[j : j + nlen], autojunk=False).ratio()
        scored.append((0.5 * seq_r + 0.5 * op_r, seq_r, cand_idx * 4))

    scored.sort(reverse=True)
    if scored:
        best_tot, best_seq, best_off = scored[0]
        second_tot = scored[1][0] if len(scored) > 1 else 0.0
        if best_tot >= 0.85 and (len(scored) == 1 or best_tot - second_tot >= 0.06):
            return MatchResult(
                usa_off, best_off, "matched", "rel_fuzzy_window", "medium",
                note=f"score={best_tot:.3f}, seq={best_seq:.3f}, margin={best_tot - second_tot:.3f}",
            )
        return MatchResult(
            usa_off, None, "ambiguous" if best_tot >= 0.80 else "missing",
            "rel_window_no_match", "none",
            note=f"best=0x{best_off:08X} score={best_tot:.3f} margin={best_tot - second_tot:.3f}",
            candidates=[x[2] for x in scored[:5]],
        )

    return MatchResult(
        usa_off, None, "missing", "rel_window_no_match", "none",
    )


def port_rel_data_offset(usa_rel: RelImage, tgt_rel: RelImage, sec_idx: int, usa_off: int) -> MatchResult:
    """Port a REL data section (e.g. section 4) offset via code relocations referencing it."""
    if usa_rel.sha1 == tgt_rel.sha1:
        return MatchResult(usa_off, usa_off, "matched", "identical_rel", "high")

    # Find all code relocations in section 1 pointing to (sec_idx, usa_off).
    ref_code_offs: list[int] = []
    for (r_sec, r_off), (rtype, mod_id, t_sec, addend) in usa_rel.relocs.items():
        if r_sec == 1 and mod_id != 0 and t_sec == sec_idx and addend == usa_off:
            ref_code_offs.append(r_off & ~3)

    votes: Counter[int] = Counter()
    for code_off in ref_code_offs:
        m = port_rel_code_offset(usa_rel, tgt_rel, 1, code_off)
        if m.status != "matched" or m.ported is None:
            continue
        # Look up relocation at ported code_off (+0 or +2).
        rel = tgt_rel.relocs.get((1, m.ported)) or tgt_rel.relocs.get((1, m.ported + 2))
        if rel and rel[1] != 0 and rel[2] == sec_idx:
            votes[rel[3]] += 1

    if not votes:
        return MatchResult(usa_off, None, "missing", "rel_data_no_code_refs", "none")

    top = votes.most_common()
    if len(top) == 1:
        return MatchResult(
            usa_off, top[0][0], "matched", "rel_data_ref_consensus", "high",
            note=f"votes={top[0][1]}",
        )
    return MatchResult(
        usa_off, None, "ambiguous", "rel_data_ref_conflict", "none",
        note=f"votes={top[:4]}",
        candidates=[v for v, _ in top[:5]],
    )


# ---------------------------------------------------------------------------
# USA Inventory Definition (parsed from repo config + C++ sources)
# ---------------------------------------------------------------------------

def load_hle_functions() -> list[tuple[int, str]]:
    path = REPO_ROOT / "config" / "hle_functions.txt"
    items: list[tuple[int, str]] = []
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        m = re.match(r"0x([0-9A-Fa-f]+)\s+(.*)", line)
        if m:
            items.append((int(m.group(1), 16), m.group(2).strip()))
    return items


def load_overlay_patches() -> tuple[list[dict[str, Any]], list[dict[str, Any]]]:
    path = REPO_ROOT / "config" / "overlay_patches.txt"
    dol_patches: list[dict[str, Any]] = []
    rel_patches: list[dict[str, Any]] = []
    cur_file = ""
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split()
        if parts[0] == "file":
            cur_file = parts[2]
        elif parts[0] in ("write", "insert"):
            entry = {
                "file": cur_file,
                "kind": parts[0],
                "section": int(parts[1]),
                "offset": int(parts[2], 16),
                "word_count": len(parts) - 3,
            }
            if cur_file == "main.dol":
                dol_patches.append(entry)
            else:
                rel_patches.append(entry)
    return dol_patches, rel_patches


# Complete USA Rev 1 (GP7E01) auxiliary inventory from C++/Python sources.
USA_HLE_AUX_CODE: list[dict[str, Any]] = [
    {"name": "disc.kRunCallback", "usa": 0x800A88D4, "source": "tools/mp7_hle_disc.cpp"},
    {"name": "restart.kAfterLoader", "usa": 0x800A13D0, "source": "tools/mp7_hle_restart.cpp"},
    {"name": "time.kAfterRead", "usa": 0x800A3DDC, "source": "tools/mp7_hle_time.cpp"},
    {"name": "time.kAfterWrite", "usa": 0x800A41CC, "source": "tools/mp7_hle_time.cpp"},
    {"name": "audio.kAiDmaHandler", "usa": 0x800B2328, "source": "tools/gp7audio/audio_hle.cpp"},
    {"name": "audio.kAiStreamHandler", "usa": 0x800B22AC, "source": "tools/gp7audio/audio_hle.cpp"},
    {"name": "audio.kAramHandler", "usa": 0x800B293C, "source": "tools/gp7audio/audio_hle.cpp"},
    {"name": "audio.kDspHandler", "usa": 0x800B4754, "source": "tools/gp7audio/audio_hle.cpp"},
]

USA_HLE_AUX_DATA: list[dict[str, Any]] = [
    {"name": "card.kSlot", "usa": 0x802BA4B0, "source": "tools/mp7_hle_card.cpp", "anchors": [0x800BF474, 0x800C24B4, 0x800C2B78]},
    {"name": "mic.kBlocks", "usa": 0x802E7468, "source": "tools/mp7_hle_mic.cpp", "anchors": [0x80106AC8, 0x80106BA4, 0x80106CB0]},
    {"name": "pad.kOrigins", "usa": 0x802B95E0, "source": "tools/mp7_hle_pad.cpp", "anchors": [0x800B056C, 0x800B0630, 0x800B0FB4]},
    {"name": "time.kSettings", "usa": 0x802B8820, "source": "tools/mp7_hle_time.cpp", "anchors": [0x800A3E08, 0x800A41FC, 0x800A4254]},
    {"name": "audio.kDspInitProgram", "usa": 0x80265AA0, "source": "tools/gp7audio/audio_hle.cpp", "anchors": [0x8009F5E8]},
]

USA_HLE_R13_OFFSETS: list[dict[str, Any]] = [
    # mp7_hle_disc.cpp
    {"name": "disc.kStopAtNextInterrupt", "usa": -28328, "source": "tools/mp7_hle_disc.cpp", "anchors": [0x800A8658, 0x800A8BBC]},
    {"name": "disc.kCallback", "usa": -28320, "source": "tools/mp7_hle_disc.cpp", "anchors": [0x800A8658, 0x800A8BBC, 0x800A93FC]},
    {"name": "disc.kBreaking", "usa": -28296, "source": "tools/mp7_hle_disc.cpp", "anchors": [0x800A8658, 0x800A93E8]},
    {"name": "disc.kLastCommandWasRead", "usa": -28264, "source": "tools/mp7_hle_disc.cpp", "anchors": [0x800A8658, 0x800A8BBC]},
    # mp7_hle_mic.cpp
    {"name": "mic.kInitialized", "usa": -26680, "source": "tools/mp7_hle_mic.cpp", "anchors": [0x80106AC8]},
    # mp7_hle_pad.cpp
    {"name": "pad.kEnabledPorts", "usa": -27916, "source": "tools/mp7_hle_pad.cpp", "anchors": [0x800B0C40, 0x800B0E64, 0x800B0FB4]},
    {"name": "pad.kPendingPorts", "usa": -27896, "source": "tools/mp7_hle_pad.cpp", "anchors": [0x800B0C40, 0x800B0D50]},
    {"name": "pad.kSamplingRate", "usa": -27552, "source": "tools/mp7_hle_pad.cpp", "anchors": [0x800C88FC, 0x800C89E0]},
    # gp7audio/audio_hle.cpp
    {"name": "audio.kDspInitialized", "usa": -27736, "source": "tools/gp7audio/audio_hle.cpp", "anchors": [0x800B4590]},
    {"name": "audio.kDspTaskFirst", "usa": -27720, "source": "tools/gp7audio/audio_hle.cpp", "anchors": [0x800B4590, 0x800B4654]},
    {"name": "audio.kDspTaskLast", "usa": -27708, "source": "tools/gp7audio/audio_hle.cpp", "anchors": [0x800B4590, 0x800B4654]},
    {"name": "audio.kDspTaskCurrent", "usa": -27716, "source": "tools/gp7audio/audio_hle.cpp", "anchors": [0x800B4590, 0x800B4654]},
    {"name": "audio.kDspTaskTmp", "usa": -27712, "source": "tools/gp7audio/audio_hle.cpp", "anchors": [0x800B4590]},
    {"name": "audio.kAiInitialized", "usa": -27856, "source": "tools/gp7audio/audio_hle.cpp", "anchors": [0x800B2140]},
    {"name": "audio.kAiStreamCallback", "usa": -27872, "source": "tools/gp7audio/audio_hle.cpp", "anchors": [0x800B2140, 0x800B22AC]},
    {"name": "audio.kAiDmaCallback", "usa": -27868, "source": "tools/gp7audio/audio_hle.cpp", "anchors": [0x800B1D10, 0x800B2140, 0x800B2328]},
    {"name": "audio.kAiCallbackStack", "usa": -27864, "source": "tools/gp7audio/audio_hle.cpp", "anchors": [0x800B2140]},
    {"name": "audio.kAiTickCount0", "usa": -27844, "source": "tools/gp7audio/audio_hle.cpp", "anchors": [0x800B2140]},
    {"name": "audio.kAiTickCount1", "usa": -27836, "source": "tools/gp7audio/audio_hle.cpp", "anchors": [0x800B2140]},
    {"name": "audio.kAiTickCount2", "usa": -27828, "source": "tools/gp7audio/audio_hle.cpp", "anchors": [0x800B2140]},
    {"name": "audio.kAiTickCount3", "usa": -27820, "source": "tools/gp7audio/audio_hle.cpp", "anchors": [0x800B2140]},
    {"name": "audio.kAiTickCount4", "usa": -27812, "source": "tools/gp7audio/audio_hle.cpp", "anchors": [0x800B2140]},
    {"name": "audio.kArInitialized", "usa": -27780, "source": "tools/gp7audio/audio_hle.cpp", "anchors": [0x800B285C, 0x800B2864]},
    {"name": "audio.kArDmaCallback", "usa": -27808, "source": "tools/gp7audio/audio_hle.cpp", "anchors": [0x800B2610, 0x800B2864, 0x800B293C]},
    {"name": "audio.kArStackPointer", "usa": -27784, "source": "tools/gp7audio/audio_hle.cpp", "anchors": [0x800B2864, 0x800B2780]},
    {"name": "audio.kArStackEntries", "usa": -27788, "source": "tools/gp7audio/audio_hle.cpp", "anchors": [0x800B2864]},
    {"name": "audio.kArNextFree", "usa": -27792, "source": "tools/gp7audio/audio_hle.cpp", "anchors": [0x800B2864, 0x800B2780]},
    {"name": "audio.kArSize", "usa": -27804, "source": "tools/gp7audio/audio_hle.cpp", "anchors": [0x800B2934]},
    {"name": "audio.kArInternalSize", "usa": -27800, "source": "tools/gp7audio/audio_hle.cpp"},
    {"name": "audio.kArExpansionSize", "usa": -27796, "source": "tools/gp7audio/audio_hle.cpp"},
    {"name": "audio.kInterruptTable", "usa": -28440, "source": "tools/gp7audio/audio_hle.cpp", "anchors": [0x800A1E30]},
    {"name": "audio.kArenaHi", "usa": -28472, "source": "tools/gp7audio/audio_hle.cpp"},
]

USA_RUNTIME_CODE: list[dict[str, Any]] = [
    {"name": "core.idle_pc", "usa": 0x800A5248, "source": "tools/gp7runtime/src/core.hpp"},
    {"name": "core.OSDisableInterrupts", "usa": 0x800A1958, "source": "tools/gp7runtime/src/core.cpp"},
    {"name": "core.OSRestoreInterrupts", "usa": 0x800A1980, "source": "tools/gp7runtime/src/core.cpp"},
    {"name": "core.DVDGetDriveStatus", "usa": 0x800ABDF8, "source": "tools/gp7runtime/src/core.cpp"},
    {"name": "core.DVDGetCommandBlockStatus", "usa": 0x800ABDAC, "source": "tools/gp7runtime/src/core.cpp"},
    {"name": "core.kWatchLoop", "usa": 0x800071C0, "source": "tools/gp7runtime/src/core.cpp"},
    {"name": "core.kWatchLoopReturn", "usa": 0x800071C4, "source": "tools/gp7runtime/src/core.cpp"},
    {"name": "core.kStatusWatch", "usa": 0x800075B0, "source": "tools/gp7runtime/src/core.cpp"},
    {"name": "core.kStatusWatchLr", "usa": 0x800075D0, "source": "tools/gp7runtime/src/core.cpp"},
    {"name": "core.kStatusWatchEnd", "usa": 0x80007654, "source": "tools/gp7runtime/src/core.cpp"},
    {"name": "core.kWait9C50", "usa": 0x80009C50, "source": "tools/gp7runtime/src/core.cpp"},
    {"name": "core.kWait9C50Lr", "usa": 0x80009C68, "source": "tools/gp7runtime/src/core.cpp"},
    {"name": "core.kWait9DAC", "usa": 0x80009DAC, "source": "tools/gp7runtime/src/core.cpp"},
    {"name": "core.kWait9DACLr", "usa": 0x80009DC4, "source": "tools/gp7runtime/src/core.cpp"},
    {"name": "core.kWaitA0B4", "usa": 0x8000A0B4, "source": "tools/gp7runtime/src/core.cpp"},
    {"name": "core.kWaitA0B4Lr", "usa": 0x8000A0CC, "source": "tools/gp7runtime/src/core.cpp"},
    {"name": "core.kWaitA324", "usa": 0x8000A324, "source": "tools/gp7runtime/src/core.cpp"},
    {"name": "core.kWaitA324Lr", "usa": 0x8000A33C, "source": "tools/gp7runtime/src/core.cpp"},
]

USA_RUNTIME_DATA: list[dict[str, Any]] = [
    {"name": "core.kDummyCommandBlock", "usa": 0x802B9380, "source": "tools/gp7runtime/src/core.cpp", "anchors": [0x800ABDF8]},
]

USA_RUNTIME_R13: list[dict[str, Any]] = [
    {"name": "core.poll.kBlockWaitFlag", "usa": -29952, "source": "tools/gp7runtime/src/core.cpp"},
    {"name": "core.poll.kWatchCallbackFlag", "usa": -29956, "source": "tools/gp7runtime/src/core.cpp"},
    {"name": "core.poll.kWatchLastStatus", "usa": -29960, "source": "tools/gp7runtime/src/core.cpp"},
    {"name": "core.poll.kDvdFatal", "usa": -28200, "source": "tools/gp7runtime/src/core.cpp", "anchors": [0x800ABDF8]},
    {"name": "core.poll.kDvdPausing", "usa": -28208, "source": "tools/gp7runtime/src/core.cpp", "anchors": [0x800ABDF8]},
    {"name": "core.poll.kDvdExecuting", "usa": -28224, "source": "tools/gp7runtime/src/core.cpp", "anchors": [0x800ABDF8]},
]

USA_START_AT_DATA: list[dict[str, Any]] = [
    {"name": "start_at.kOverlayTable", "usa": 0x80257264, "source": "tools/mp7_start_at_core.cpp"},
    {"name": "start_at.kCurrentOverlay", "usa": 0x802F2F3C, "source": "tools/mp7_start_at_core.cpp"},
    {"name": "start_at.kPreviousOverlay", "usa": 0x802F2290, "source": "tools/mp7_start_at_core.cpp"},
    {"name": "start_at.kPlayerConfig", "usa": 0x80290C48, "source": "tools/mp7_start_at_core.cpp"},
    {"name": "start_at.kMinigameTable", "usa": 0x80259DF0, "source": "tools/mp7_start_at_core.cpp"},
]

USA_REAL_MODE: list[dict[str, Any]] = [
    {"name": "os_vector", "usa": 0x8009E244, "size": 0x98, "patch_offset": 0x6A, "source": "tools/mp7_overlays.cpp"},
    {"name": "os_syscall", "usa": 0x800A4BE8, "size": 0x1C, "patch_offset": None, "source": "tools/mp7_overlays.cpp"},
    {"name": "os_config24mb", "usa": 0x800A2E74, "size": 0x80, "patch_offset": None, "source": "tools/mp7_overlays.cpp"},
    {"name": "os_config48mb", "usa": 0x800A2EF4, "size": 0x80, "patch_offset": None, "source": "tools/mp7_overlays.cpp"},
]

# Extra helper targets embedded inside 16:9 Gecko C2 insert payloads.
USA_PATCH_EMBEDDED: list[dict[str, Any]] = [
    {"name": "widescreen.helper_800109A0", "kind": "code", "usa": 0x800109A0, "source": "config/overlay_patches.txt"},
    {"name": "widescreen.sdata2_C04280C0", "kind": "r2", "usa": s16(0x80C0), "source": "config/overlay_patches.txt"},
    {"name": "widescreen.sdata2_C0828110", "kind": "r2", "usa": s16(0x8110), "source": "config/overlay_patches.txt"},
]


def format_entry(
    name: str,
    res: MatchResult,
    is_signed_offset: bool = False,
    extra: dict[str, Any] | None = None,
) -> dict[str, Any]:
    d: dict[str, Any] = {
        "name": name,
        "usa": res.usa if is_signed_offset else hex32(res.usa),
        "ported": res.ported if is_signed_offset else hex32(res.ported),
        "status": res.status,
        "method": res.method,
        "confidence": res.confidence,
    }
    if res.note:
        d["note"] = res.note
    if res.candidates:
        d["candidates"] = [c if is_signed_offset else hex32(c) for c in res.candidates]
    if extra:
        d.update(extra)
    return d


def port_region(usa_dir: Path, target_dir: Path) -> tuple[dict[str, Any], FunctionMatcher, DolImage, DolImage]:
    usa_dol = DolImage(usa_dir / "sys" / "main.dol", usa_dir / "sys" / "boot.bin")
    tgt_dol = DolImage(target_dir / "sys" / "main.dol", target_dir / "sys" / "boot.bin")

    matcher = FunctionMatcher(usa_dol, tgt_dol)
    data_porter = DataReferencePorter(matcher)

    sections: dict[str, list[dict[str, Any]]] = {
        "hle_functions": [],
        "hle_aux_code": [],
        "hle_aux_data": [],
        "hle_r13_offsets": [],
        "runtime_code": [],
        "runtime_data": [],
        "runtime_r13_offsets": [],
        "start_at_data": [],
        "real_mode_code": [],
        "patches_dol": [],
        "patches_embedded": [],
        "patches_rel": [],
    }

    # 1. HLE functions (config/hle_functions.txt)
    for addr, label in load_hle_functions():
        res = matcher.match_code_address(addr)
        sections["hle_functions"].append(format_entry(label, res))

    # 2. HLE auxiliary code
    for item in USA_HLE_AUX_CODE:
        res = matcher.match_code_address(item["usa"])
        sections["hle_aux_code"].append(format_entry(item["name"], res, extra={"source": item["source"]}))

    # 3. HLE auxiliary data
    for item in USA_HLE_AUX_DATA:
        res = data_porter.port_data_address(item["usa"], anchor_fns=item.get("anchors"))
        sections["hle_aux_data"].append(format_entry(item["name"], res, extra={"source": item["source"]}))

    # 4. HLE r13 offsets
    for item in USA_HLE_R13_OFFSETS:
        res = data_porter.port_r13_offset(item["usa"], anchor_fns=item.get("anchors"))
        sections["hle_r13_offsets"].append(
            format_entry(item["name"], res, is_signed_offset=True, extra={"source": item["source"]})
        )

    # 5. Runtime code (idle_pc + poll-skip loops)
    for item in USA_RUNTIME_CODE:
        res = matcher.match_code_address(item["usa"])
        sections["runtime_code"].append(format_entry(item["name"], res, extra={"source": item["source"]}))

    # 6. Runtime data
    for item in USA_RUNTIME_DATA:
        res = data_porter.port_data_address(item["usa"], anchor_fns=item.get("anchors"))
        sections["runtime_data"].append(format_entry(item["name"], res, extra={"source": item["source"]}))

    # 7. Runtime r13 offsets
    for item in USA_RUNTIME_R13:
        res = data_porter.port_r13_offset(item["usa"], anchor_fns=item.get("anchors"))
        sections["runtime_r13_offsets"].append(
            format_entry(item["name"], res, is_signed_offset=True, extra={"source": item["source"]})
        )

    # 8. Start-at data addresses
    for item in USA_START_AT_DATA:
        res = data_porter.port_data_address(item["usa"])
        extra: dict[str, Any] = {"source": item["source"]}
        # Independent sanity check on kOverlayTable: verify first entry string.
        if item["name"] == "start_at.kOverlayTable" and res.ported is not None:
            ptr0 = tgt_dol.read_u32(res.ported)
            s0 = tgt_dol.read_cstring(ptr0) if ptr0 else None
            if s0:
                extra["check_entry0"] = s0
        sections["start_at_data"].append(format_entry(item["name"], res, extra=extra))

    # 9. Real-mode code snippets
    for item in USA_REAL_MODE:
        res = matcher.port_code_snippet(item["usa"], item["size"])
        extra = {"source": item["source"], "size": f"0x{item['size']:X}"}
        if item["patch_offset"] is not None:
            extra["patch_offset"] = f"0x{item['patch_offset']:X}"
        if res.ported is not None:
            b = tgt_dol.read_bytes(res.ported, item["size"])
            if b is not None:
                extra["sha1"] = hashlib.sha1(b).hexdigest()
        sections["real_mode_code"].append(format_entry(item["name"], res, extra=extra))

    # 10. 16:9 Widescreen main.dol patches
    dol_patches, rel_patches = load_overlay_patches()
    for p in dol_patches:
        addr = p["offset"]
        if usa_dol.is_text(addr):
            res = matcher.match_code_address(addr)
        else:
            res = data_porter.port_data_address(addr)
        sections["patches_dol"].append(
            format_entry(
                f"main.dol:{p['kind']}@{hex32(addr)}",
                res,
                extra={"kind": p["kind"], "section": p["section"]},
            )
        )

    # 11. Embedded targets inside 16:9 C2 inserts
    for item in USA_PATCH_EMBEDDED:
        if item["kind"] == "code":
            res = matcher.match_code_address(item["usa"])
            sections["patches_embedded"].append(format_entry(item["name"], res))
        elif item["kind"] == "r2":
            res = data_porter.port_r2_offset(item["usa"])
            sections["patches_embedded"].append(format_entry(item["name"], res, is_signed_offset=True))

    # 12. 16:9 Widescreen REL patches
    rel_cache: dict[str, tuple[RelImage, RelImage]] = {}
    for p in rel_patches:
        rel_name = p["file"]
        if rel_name not in rel_cache:
            u_path = usa_dir / "files" / "dll" / rel_name
            t_path = target_dir / "files" / "dll" / rel_name
            if not u_path.is_file() or not t_path.is_file():
                res = MatchResult(p["offset"], None, "missing", "rel_file_missing", "none")
                sections["patches_rel"].append(
                    format_entry(
                        f"{rel_name}:sec{p['section']}:{p['kind']}@0x{p['offset']:08X}",
                        res,
                        extra={"file": rel_name, "kind": p["kind"], "section": p["section"]},
                    )
                )
                continue
            rel_cache[rel_name] = (RelImage(u_path), RelImage(t_path))
        u_rel, t_rel = rel_cache[rel_name]
        if p["section"] == 1:
            res = port_rel_code_offset(u_rel, t_rel, 1, p["offset"])
        else:
            res = port_rel_data_offset(u_rel, t_rel, p["section"], p["offset"])
        sections["patches_rel"].append(
            format_entry(
                f"{rel_name}:sec{p['section']}:{p['kind']}@0x{p['offset']:08X}",
                res,
                extra={
                    "file": rel_name,
                    "kind": p["kind"],
                    "section": p["section"],
                    "target_rel_sha1": t_rel.sha1,
                },
            )
        )

    # Summary counts
    counts = Counter()
    for items in sections.values():
        for entry in items:
            counts[entry["status"]] += 1
            counts[f"conf_{entry['confidence']}"] += 1
    total = sum(len(v) for v in sections.values())

    output = {
        "schema_version": 1,
        "region": {
            "game_id": tgt_dol.game_id,
            "revision": tgt_dol.revision,
            "dol_sha256": tgt_dol.sha256,
            "dol_sha1": tgt_dol.sha1,
            "entry_point": hex32(tgt_dol.info.entry_point),
            "r2_base": hex32(tgt_dol.r2),
            "r13_base": hex32(tgt_dol.r13),
        },
        "source_usa": {
            "game_id": usa_dol.game_id,
            "revision": usa_dol.revision,
            "dol_sha256": usa_dol.sha256,
            "r2_base": hex32(usa_dol.r2),
            "r13_base": hex32(usa_dol.r13),
        },
        "summary": {
            "total": total,
            "matched": counts["matched"],
            "ambiguous": counts["ambiguous"],
            "missing": counts["missing"],
            "confidence_high": counts["conf_high"],
            "confidence_medium": counts["conf_medium"],
            "confidence_low": counts["conf_low"],
            "confidence_none": counts["conf_none"],
            "global_dol_functions_usa": len(usa_dol.functions),
            "global_dol_functions_target": len(tgt_dol.functions),
            "global_dol_functions_matched": len(matcher.usa_to_tgt),
        },
        "entries": sections,
    }
    return output, matcher, usa_dol, tgt_dol


def verify_identity(usa_dir: Path) -> bool:
    """Port USA to USA and verify every single address comes back unchanged."""
    data, _, _, _ = port_region(usa_dir, usa_dir)
    failures: list[str] = []
    for sec, items in data["entries"].items():
        for e in items:
            if e["status"] != "matched" or e["usa"] != e["ported"]:
                failures.append(f"{sec}.{e['name']}: usa={e['usa']} ported={e['ported']} status={e['status']}")
    if failures:
        print(f"IDENTITY CHECK FAILED ({len(failures)} mismatches):", file=sys.stderr)
        for f in failures[:30]:
            print(f"  {f}", file=sys.stderr)
        return False
    s = data["summary"]
    print(f"IDENTITY CHECK PASSED: {s['matched']}/{s['total']} unchanged (0 ambiguous, 0 missing).")
    return True


def compare_hle_disassembly(
    data: dict[str, Any], usa_dol: DolImage, tgt_dol: DolImage
) -> list[dict[str, Any]]:
    """Independently compare masked & raw disassembly of every ported HLE function."""
    diffs: list[dict[str, Any]] = []
    for e in data["entries"]["hle_functions"]:
        if e["status"] != "matched" or not e["ported"]:
            diffs.append({"name": e["name"], "status": e["status"], "kind": "unmatched"})
            continue
        u_addr = int(e["usa"], 16)
        t_addr = int(e["ported"], 16)
        u_fn = usa_dol.functions.get(u_addr)
        t_fn = tgt_dol.functions.get(t_addr)
        if u_fn is None or t_fn is None:
            # Mid-function hook (e.g. __OSBootDolSimple, __OSInitSram, UnlockSram)
            u_fn = usa_dol.containing_function(u_addr)
            t_fn = tgt_dol.containing_function(t_addr)
            if u_fn is None or t_fn is None:
                continue
        if u_fn.masked == t_fn.masked:
            continue
        u_m = mask_instruction_sequence(u_fn.words, mask_cond_branches=True)
        t_m = mask_instruction_sequence(t_fn.words, mask_cond_branches=True)
        ratio = difflib.SequenceMatcher(None, u_m, t_m, autojunk=False).ratio()
        diffs.append({
            "name": e["name"],
            "usa": e["usa"],
            "ported": e["ported"],
            "usa_insns": u_fn.insn_count,
            "tgt_insns": t_fn.insn_count,
            "masked_same_no_bc": u_m == t_m,
            "similarity": round(ratio, 4),
        })
    return diffs


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--usa", type=Path, default=REPO_ROOT / "work" / "game", help="Extracted USA Rev 1 directory")
    ap.add_argument("--target", type=Path, help="Extracted target region directory")
    ap.add_argument("--out", type=Path, help="Output JSON path (e.g. config/regions/GP7P01.json)")
    ap.add_argument("--verify-identity", action="store_true", help="Verify USA -> USA identity porting")
    ap.add_argument("--disasm-diff", action="store_true", help="Print HLE functions whose masked disassembly differs")
    args = ap.parse_args(argv)

    if args.verify_identity:
        return 0 if verify_identity(args.usa) else 1

    if not args.target:
        ap.error("--target is required unless --verify-identity is set")

    data, _, usa_dol, tgt_dol = port_region(args.usa, args.target)
    s = data["summary"]
    print(
        f"{data['region']['game_id']} (Rev {data['region']['revision']}): "
        f"matched={s['matched']}/{s['total']} "
        f"(high={s['confidence_high']}, medium={s['confidence_medium']}) "
        f"ambiguous={s['ambiguous']} missing={s['missing']} "
        f"[global DOL fns: {s['global_dol_functions_matched']}/{s['global_dol_functions_usa']}]"
    )

    # Print any non-matched entries.
    for sec, items in data["entries"].items():
        for e in items:
            if e["status"] != "matched":
                print(f"  [{e['status'].upper()}] {sec}.{e['name']} (usa={e['usa']}): {e['method']} {e.get('note', '')}")

    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
        print(f"Wrote {args.out}")

    if args.disasm_diff:
        diffs = compare_hle_disassembly(data, usa_dol, tgt_dol)
        print(f"HLE functions with masked disassembly differences: {len(diffs)}")
        for d in diffs:
            print(f"  {d}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
