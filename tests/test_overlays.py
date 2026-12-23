#!/usr/bin/env python3
"""Offline test of the recompiled overlays. Doesn't start the game.

Needs the extracted game (setup.py) and the library made by
tools/build_overlays.py --all. For every REL in work/game/files/dll it

1. links the file into a fake 24 MB guest RAM like the guest's OSLink does, at
   two addresses (or more) 32 KB apart modulo 64 KB, so that the carry of every
   ADDR16_HA field that points into the REL is seen both set and clear,
2. repeats the checks of StaticRecompOverlays.cpp (signature, chunk layout,
   relocated fields, hashes) with a REL reader that shares no code with
   build_overlays.py,
3. runs the native code against a small PowerPC interpreter and compares
   registers, PC, LR, CTR, CR, XER and every memory access,
4. breaks relocated values, section addresses and code on purpose and fails if
   that goes unnoticed.

The library's patched code (16:9) goes through the same steps. Patched overlays
are also compared with the original file plus the writes that the library tells
the runtime to do. Patched parts of main.dol and inserted code have one fixed
address, so they are linked there each time.

How the native code is driven. Generated code accepts a jump to any instruction
and returns to its dispatcher at indirect branches, at calls and jumps that
leave the chunk, at the end of a chunk, and at a taken backward branch or blr
once the cycle budget (`downcount`) is used up. It also returns at an FPU
instruction while MSR[FP] is clear, with SRR0 = its address. So with FP off the
integer code around floating point can be compared exactly. An FPU load or store
runs as the first instruction of a run with FP on; the memory callback then
clears FP again. The interpreter doesn't model where native code returns. It
runs until it reaches the returned PC after the same memory accesses, and the
complete state has to be equal there.

Not covered: FPU and paired-single arithmetic (FPU loads and stores are),
quantized psq formats, FPSCR, and cycle counts.

Usage:
    python tests/test_overlays.py
    python tests/test_overlays.py --rel bootDll.rel --seed 7
    python tests/test_overlays.py --time-limit 30
    python tests/test_overlays.py --corrupt reloc        must fail
"""
from __future__ import annotations

import argparse
import ctypes as C
import os
import random
import shutil
import struct
import sys
import tempfile
import time
from bisect import bisect_right
from collections import Counter
from concurrent.futures import ProcessPoolExecutor, as_completed
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
REL_DIR = REPO_ROOT / "work" / "game" / "files" / "dll"
BUILD_DIR = REPO_ROOT / "build" / "overlays"
LIBRARY_SUFFIX = {"win32": ".dll", "darwin": ".dylib"}.get(sys.platform, ".so")

M32 = 0xFFFFFFFF
M64 = 0xFFFFFFFFFFFFFFFF
RAM_BASE = 0x80000000
RAM_SIZE = 24 * 1024 * 1024
RAM_END = RAM_BASE + RAM_SIZE
MODULE_LIST_HEAD = 0x800030C8
HEAP_START = 0x80400000  # above main.dol
MSR_FP = 0x2000
MSR = 0x9032  # EE, ME, IR, DR, RI
EXC_PROGRAM, EXC_FP_UNAVAILABLE = 1, 0x20
HID2 = 0xA0000000  # LSQE, PSE
RETURN_SENTINEL = 0x80003100
XER_CA, XER_OV, XER_SO = 0x20000000, 0x40000000, 0x80000000

OVERLAY_ABI, CPU_ABI = 2, 4


# ---------------------------------------------------------------- library ABI

class CPUState(C.Structure):
    """GXRuntime/include/core/cpu.h. FPRs are kept as raw bits."""


READ = C.PYFUNCTYPE(C.c_uint64, C.c_void_p, C.c_uint32, C.c_uint8)
WRITE = C.PYFUNCTYPE(None, C.c_void_p, C.c_uint32, C.c_uint64, C.c_uint8)
JOURNAL = C.PYFUNCTYPE(None, C.c_uint32, C.c_uint32, C.c_void_p)
CHUNK = C.PYFUNCTYPE(None, C.c_void_p)

_u32, _u8, _ptr = C.c_uint32, C.c_uint8, C.c_void_p
CPUState._fields_ = [
    ("gpr", _u32 * 32), ("fpr", C.c_uint64 * 32), ("ps1", C.c_uint64 * 32),
    *((n, _u32) for n in ("pc", "lr", "ctr", "cr", "xer", "fpscr", "msr", "srr0", "srr1", "dar",
                          "dsisr", "ear", "hid2")),
    ("timebase", C.c_uint64), ("sr", _u32 * 16), ("gqr", _u32 * 8),
    *((n, _u32) for n in ("exception", "program_exception", "tlb_last_vps", "tlb_last_index",
                          "tlb_invalidate_count", "external_addr", "external_value")),
    ("external_rid", _u8), ("external_read_count", _u8), ("external_write_count", _u8),
    ("reserve_addr", _u32), ("reserve_valid", C.c_bool),
    ("locked_cache_tag", _u32 * 512), ("locked_cache_valid", C.c_bool * 512),
    ("external_read", READ), ("external_write", WRITE),
    *((n, _ptr) for n in ("external_read32", "external_write32", "instruction_fallback",
                          "host_call", "external_user_data", "ram")),
    ("ram_size", _u32), ("external_pointer", _ptr),
    ("downcount", C.c_int64), ("cycle_budget", C.c_int64),
    ("exram", _ptr), ("exram_size", _u32),
    ("spr_read", _ptr), ("spr_write", _ptr), ("cache_control", _ptr),
]


class NativeReloc(C.Structure):
    _fields_ = [("offset", _u32), ("type", _u8), ("section", _u8), ("addend", _u32)]


class NativeChunk(C.Structure):
    _fields_ = [("start", _u32), ("end", _u32), ("first_reloc", _u32), ("num_relocs", _u32),
                ("hash", C.c_uint64), ("function", _ptr)]


class NativeOverlay(C.Structure):
    _fields_ = [("name", C.c_char_p), ("sizes", C.POINTER(_u32)), ("num_sections", _u32),
                ("text_section", _u32), ("linked_text", _u32), ("section_table", C.POINTER(_u32)),
                ("chunks", C.POINTER(NativeChunk)), ("num_chunks", _u32),
                ("relocs", C.POINTER(NativeReloc))]


class NativeLibrary(C.Structure):
    _fields_ = [("abi", _u32), ("cpu_abi", _u32), ("cpu_size", _u32), ("game_id", C.c_char * 8),
                ("overlays", C.POINTER(C.POINTER(NativeOverlay))), ("num_overlays", _u32)]


class PatchWrite(C.Structure):
    _fields_ = [("section", _u32), ("offset", _u32), ("original", _u32), ("value", _u32),
                ("is_branch", _u32)]


class PatchInsert(C.Structure):
    _fields_ = [("overlay", C.POINTER(NativeOverlay)), ("words", C.POINTER(_u32)),
                ("num_words", _u32), ("address", _u32), ("return_section", _u32),
                ("return_offset", _u32)]


class PatchGroup(C.Structure):
    _fields_ = [("original", C.POINTER(NativeOverlay)), ("patched", C.POINTER(NativeOverlay)),
                ("writes", C.POINTER(PatchWrite)), ("num_writes", _u32),
                ("inserts", C.POINTER(PatchInsert)), ("num_inserts", _u32)]


class PatchSet(C.Structure):
    _fields_ = [("name", C.c_char_p), ("main_code", C.POINTER(C.POINTER(NativeOverlay))),
                ("num_main_code", _u32), ("groups", C.POINTER(PatchGroup)), ("num_groups", _u32)]


class PatchSets(C.Structure):
    _fields_ = [("sets", C.POINTER(PatchSet)), ("num_sets", _u32)]


class NativePackEntry(C.Structure):
    _fields_ = [("name", C.c_char_p), ("linked_text", _u32), ("num_sections", _u32),
                ("section_table", C.POINTER(_u32)), ("functions", C.POINTER(_ptr)),
                ("num_chunks", _u32)]


class NativePack(C.Structure):
    _fields_ = [("abi", _u32), ("cpu_abi", _u32), ("cpu_size", _u32), ("game_id", C.c_char * 8),
                ("entries", C.POINTER(NativePackEntry)), ("num_entries", _u32)]


class TestError(Exception):
    pass


def read_patches(dll) -> tuple[dict, dict]:
    """Returns {file name: (overlay, its group)} for patched overlays, and
    {file name: (overlay, address)} for code with a fixed address."""
    patched, fixed = {}, {}
    if not hasattr(dll, "staticrecomp_get_patch_sets"):
        return patched, fixed
    dll.staticrecomp_get_patch_sets.restype = C.POINTER(PatchSets)
    table = dll.staticrecomp_get_patch_sets().contents
    for patch_set in table.sets[:table.num_sets]:
        for pointer in patch_set.main_code[:patch_set.num_main_code]:
            fixed[pointer.contents.name.decode()] = pointer.contents, pointer.contents.linked_text
        for group in patch_set.groups[:patch_set.num_groups]:
            if group.original:
                name = f"patched_{group.original.contents.name.decode()}"
                patched[name] = group.patched.contents, group
            for insert in group.inserts[:group.num_inserts]:
                overlay = insert.overlay.contents
                fixed[overlay.name.decode()] = overlay, insert.address
    return patched, fixed


def check_group(ram, name: str, data: bytes, group, linked: Linked) -> list[str]:
    """The original file plus the writes has to give the patched file, in every section."""
    bytes_of = lambda link: [bytes(ram[a - RAM_BASE:a - RAM_BASE + s]) if a else b""  # noqa: E731
                             for a, s in zip(link.sections, link.sizes)]
    expected = bytes_of(linked)
    original = Linked(ram, data, linked.base, linked.bss)
    errors = []
    for write in group.writes[:group.num_writes]:
        place = original.sections[write.section] + write.offset
        if struct.unpack_from(">I", ram, place - RAM_BASE) != (write.original,):
            errors.append(f"{name} doesn't have {write.original:08X} at {place:08X}")
        value = 0x48000000 | write.value - place & 0x03FFFFFC if write.is_branch else write.value
        struct.pack_into(">I", ram, place - RAM_BASE, value)
    for i, (ours, theirs) in enumerate(zip(bytes_of(original), expected)):
        if ours != theirs:
            errors.append(f"section {i} isn't the original with the writes applied")
    return errors


def open_library(path: str):
    dll = C.CDLL(path)
    dll.staticrecomp_get_overlays.restype = C.POINTER(NativeLibrary)
    library = dll.staticrecomp_get_overlays().contents
    if (library.abi, library.cpu_abi, library.cpu_size) != (OVERLAY_ABI, CPU_ABI,
                                                            C.sizeof(CPUState)):
        raise TestError(f"unexpected library ABI {library.abi}/{library.cpu_abi}, CPUState "
                        f"{library.cpu_size} bytes (this test: {C.sizeof(CPUState)})")
    overlays = {}
    for i in range(library.num_overlays):
        overlay = library.overlays[i].contents
        signature = tuple(overlay.sizes[:overlay.num_sections])
        if signature in overlays:
            raise TestError(f"{overlay.name.decode()}: signature isn't unique in the library")
        overlays[signature] = overlay
    return dll, library, overlays


# ------------------------------------------------------------ guest linker

ADDR32, ADDR24, ADDR16, LO, HI, HA, ADDR14, REL24, REL14, REL32 = 1, 2, 3, 4, 5, 6, 7, 10, 11, 26
NOP, SECTION, END = 201, 202, 203


def apply_relocation(ram, place: int, kind: int, value: int) -> None:
    """One step of OSLink's Relocate(). place and value are guest addresses."""
    at = place - RAM_BASE
    if kind in (ADDR32, REL32):
        struct.pack_into(">I", ram, at, (value - (place if kind == REL32 else 0)) & M32)
    elif kind in (LO, ADDR16):
        struct.pack_into(">H", ram, at, value & 0xFFFF)
    elif kind == HI:
        struct.pack_into(">H", ram, at, value >> 16)
    elif kind == HA:
        struct.pack_into(">H", ram, at, ((value >> 16) + (value >> 15 & 1)) & 0xFFFF)
    elif kind in (ADDR24, REL24, ADDR14, REL14):
        mask = 0x03FFFFFC if kind in (ADDR24, REL24) else 0xFFFC
        if kind in (REL24, REL14):
            value -= place
        old, = struct.unpack_from(">I", ram, at)
        struct.pack_into(">I", ram, at, old & ~mask & M32 | value & mask)
    else:
        raise TestError(f"relocation type {kind} isn't handled")


class Linked:
    """A REL placed in guest RAM. Reads only the REL format, nothing generated."""

    def __init__(self, ram, data: bytes, base: int, bss: int):
        self.base, self.bss = base, bss
        ram[base - RAM_BASE:base - RAM_BASE + len(data)] = data
        read = lambda offset: struct.unpack_from(">I", ram, base - RAM_BASE + offset)[0]  # noqa
        write = lambda offset, value: struct.pack_into(  # noqa: E731
            ">I", ram, base - RAM_BASE + offset, value)
        module, count, info = read(0x00), read(0x0C), read(0x10)
        bss_size, imports, imports_size = read(0x20), read(0x28), read(0x2C)
        # Header offsets become addresses.
        for field in (0x10, 0x24, 0x28):
            write(field, read(field) + base)
        ram[bss - RAM_BASE:bss - RAM_BASE + bss_size] = bytes(bss_size)
        self.sections, self.sizes, self.executable = [], [], []
        next_bss = bss
        for i in range(count):
            offset, size = read(info + i * 8), read(info + i * 8 + 4)
            if offset:
                write(info + i * 8, offset + base)
                address = (offset & ~1) + base
            elif size:
                address, next_bss = next_bss, next_bss + size
                write(info + i * 8, address)
            else:
                address = 0
            self.sections.append(address)
            self.sizes.append(size)
            self.executable.append(bool(offset & 1 and size))
        if next_bss - bss != bss_size:
            raise TestError("the BSS sections don't add up to the size in the header")
        if sum(self.executable) != 1:
            raise TestError("expected one code section")
        self.text_index = self.executable.index(True)
        self.text = self.sections[self.text_index]
        self.text_size = self.sizes[self.text_index]
        self.entry_points = []
        for section_field, offset_field in ((0x30, 0x34), (0x31, 0x38), (0x32, 0x3C)):
            section = ram[base - RAM_BASE + section_field]
            if section:
                self.entry_points.append(self.sections[section] + read(offset_field))

        self.text_relocs = []   # (offset of the field, type, section or 0, addend)
        self.data_pointers = []  # relocated words in data that point into the code
        for entry in range(imports, imports + imports_size, 8):
            target_module, cursor = read(entry), read(entry + 4)
            if target_module not in (0, module):
                raise TestError(f"import of module {target_module}")
            place = section = 0
            while True:
                skip, kind, target, addend = struct.unpack_from(">HBBI", data, cursor)
                cursor += 8
                if kind == END:
                    break
                place += skip
                if kind == SECTION:
                    section, place = target, self.sections[target]
                    continue
                if kind in (0, NOP):
                    continue
                if target_module and self.sections[target] == 0:
                    raise TestError("relocation against an empty section")
                value = (addend + (self.sections[target] if target_module else 0)) & M32
                apply_relocation(ram, place, kind, value)
                if section == self.text_index:
                    self.text_relocs.append((place - self.text, kind,
                                             target if target_module else 0, addend))
                elif target_module and target == self.text_index:
                    self.data_pointers.append(value)
        self.text_relocs.sort()
        # The list of linked modules: head, tail, and this module alone in it.
        struct.pack_into(">2I", ram, MODULE_LIST_HEAD - RAM_BASE, base, base)
        write(0x04, 0)
        write(0x08, 0)


def fnv1a(data) -> int:
    value = 0xCBF29CE484222325
    for byte in data:
        value = (value ^ byte) * 0x100000001B3 & M64
    return value


def runtime_lookup(ram, overlays):
    """What StaticRecompOverlays::Refresh reads from RAM: (overlay, section addresses)."""
    word = lambda address: struct.unpack_from(">I", ram, address - RAM_BASE)[0]  # noqa: E731
    module = word(MODULE_LIST_HEAD)
    count, info = word(module + 0x0C), word(module + 0x10)
    sizes = tuple(word(info + i * 8 + 4) for i in range(count))
    return overlays.get(sizes), [word(info + i * 8) & ~1 for i in range(count)]


def verify_chunks(ram, overlay, sections, only=None) -> tuple[list[str], int, int]:
    """What StaticRecompOverlays::VerifyChunk accepts. Returns errors, chunks, fields."""
    errors, fields = [], 0
    text = sections[overlay.text_section]
    wanted = range(overlay.num_chunks) if only is None else only
    for index in wanted:
        chunk = overlay.chunks[index]
        start = text + chunk.start - RAM_BASE
        if not 0 <= start <= start + chunk.end - chunk.start <= RAM_SIZE:
            errors.append(f"chunk {index}: outside RAM")
            continue
        code = bytearray(ram[start:start + chunk.end - chunk.start])
        for reloc in overlay.relocs[chunk.first_reloc:chunk.first_reloc + chunk.num_relocs]:
            fields += 1
            at = reloc.offset - chunk.start
            target = (reloc.addend + (sections[reloc.section] if reloc.section else 0)) & M32
            if reloc.type in (ADDR32, REL24):
                value, = struct.unpack_from(">I", code, at)
                mask = M32 if reloc.type == ADDR32 else 0x03FFFFFC
                if reloc.type == REL24:
                    target -= text + reloc.offset
                expected = target & mask
                struct.pack_into(">I", code, at, value & ~mask)
                value &= mask
            elif reloc.type in (LO, HI, HA):
                value, = struct.unpack_from(">H", code, at)
                expected = (target & 0xFFFF if reloc.type == LO else
                            target >> 16 if reloc.type == HI else (target + 0x8000 & M32) >> 16)
                code[at:at + 2] = b"\0\0"
            else:
                errors.append(f"+{reloc.offset:X}: type {reloc.type}")
                continue
            if value != expected:
                errors.append(f"+{reloc.offset:X}: field is {value:X}, expected {expected:X}")
        if fnv1a(code) != chunk.hash:
            errors.append(f"chunk {index} (+{chunk.start:X}): hash differs")
    return errors, len(wanted), fields


# ------------------------------------------------------ reference interpreter

INTEGER, FPU_MEMORY, FPU_OTHER, ILLEGAL, UNSUPPORTED, SYSTEM = range(6)


def sx16(value: int) -> int:
    return (value & 0xFFFF ^ 0x8000) - 0x8000


def sx32(value: int) -> int:
    return (value & M32 ^ 0x80000000) - 0x80000000


def single_to_double(bits: int) -> int:
    """lfs: raw bits of the double that holds a single."""
    sign, exponent, fraction = bits >> 31 << 63, bits >> 23 & 0xFF, bits & 0x7FFFFF
    if exponent == 255:
        return sign | 0x7FF << 52 | fraction << 29
    if exponent == 0:
        if not fraction:
            return sign
        shift = 24 - fraction.bit_length()
        return sign | (897 - shift) << 52 | (fraction << shift & 0x7FFFFF) << 29
    return sign | (exponent + 896) << 52 | fraction << 29


def double_to_single(bits: int) -> int:
    """stfs. The manual leaves exponents below 874 open; the reference emulator, after
    hardware tests, then picks the same bits as for a normal number."""
    exponent = bits >> 52 & 0x7FF
    if exponent > 896 or exponent < 874:
        return bits >> 32 & 0xC0000000 | bits >> 29 & 0x3FFFFFFF
    return bits >> 32 & 0x80000000 | (1 << 52 | bits & (1 << 52) - 1) >> 926 - exponent


def double_to_single_flush(bits: int) -> int:
    """psq_st with a float format: denormals become zero."""
    return double_to_single(bits) if bits >> 52 & 0x7FF > 896 else bits >> 32 & 0x80000000


def rotate_mask(begin: int, end: int) -> int:
    first, last = M32 >> begin, M32 << 31 - end & M32
    return first & last if begin <= end else first | last


class Diverged(Exception):
    pass


def set_crf(s, field: int, a: int, b: int) -> None:
    """Compares two Python integers into a CR field."""
    shift = 28 - 4 * field
    bits = (8 if a < b else 4 if a > b else 2) | s.xer >> 31
    s.cr = s.cr & ~(15 << shift) | bits << shift


def record(operation, destination: int):
    def run(s):
        operation(s)
        set_crf(s, 0, sx32(s.g[destination]), 0)
    return run


def decode_memory(load: bool, size: int, signed: bool, fpu: str, update: bool, reg: int, a: int,
                  displacement, index):
    """Loads and stores. index is a register for the X forms, else None."""
    if update and (a == 0 or (load and not fpu and a == reg)):
        return None

    def address(s):
        offset = displacement if index is None else s.g[index]
        return (s.g[a] if a else 0) + offset & M32

    if fpu in ("pair", "one"):
        count = 2 if fpu == "pair" else 1

        def run(s):
            ea = address(s)
            if load:
                s.fpr[reg] = single_to_double(s.load(ea, 4))
                s.ps1[reg] = (single_to_double(s.load(ea + 4 & M32, 4)) if count == 2
                              else 0x3FF0000000000000)
            else:
                s.store(ea, 4, double_to_single_flush(s.fpr[reg]))
                if count == 2:
                    s.store(ea + 4 & M32, 4, double_to_single_flush(s.ps1[reg]))
            if update:
                s.g[a] = ea
    elif fpu:
        def run(s):
            ea = address(s)
            if load and size == 4:
                s.fpr[reg] = s.ps1[reg] = single_to_double(s.load(ea, 4))
            elif load:
                s.fpr[reg] = s.load(ea, 8)
            else:
                s.store(ea, size, double_to_single(s.fpr[reg]) if size == 4 else s.fpr[reg])
            if update:
                s.g[a] = ea
    elif load:
        def run(s):
            ea = address(s)
            value = s.load(ea, size)
            s.g[reg] = sx16(value) & M32 if signed else value
            if update:
                s.g[a] = ea
    else:
        keep = (1 << 8 * size) - 1

        def run(s):
            ea = address(s)
            s.store(ea, size, s.g[reg] & keep)
            if update:
                s.g[a] = ea
    return run


def decode_multiple(load: bool, first: int, a: int, displacement: int):
    """lmw and stmw"""
    if load and first <= a:
        return None

    def run(s):
        ea = (s.g[a] if a else 0) + displacement
        for reg in range(first, 32):
            at = ea + (reg - first) * 4 & M32
            if load:
                s.g[reg] = s.load(at, 4)
            else:
                s.store(at, 4, s.g[reg])
    return run


def decode_branch(word: int, cia: int):
    """b, bc, bclr and bcctr. The operation returns the target, or None if not taken."""
    op, link, after = word >> 26, word & 1, cia + 4
    if op == 18:
        target = (((word & 0x03FFFFFC) ^ 0x02000000) - 0x02000000) & M32
        if not word & 2:
            target = target + cia & M32

        def run(s):
            if link:
                s.lr = after
            return target
        return run
    bo, bi = word >> 21 & 31, word >> 16 & 31
    target = sx16(word & 0xFFFC) + (0 if word & 2 else cia) & M32
    kind = "bc" if op == 16 else "lr" if (word >> 1 & 0x3FF) == 16 else "ctr"
    if kind == "ctr" and not bo & 4:
        return None

    def run(s):
        if not bo & 4:
            s.ctr = s.ctr - 1 & M32
            if (s.ctr != 0) == bool(bo & 2):
                return None
        if not bo & 16 and (s.cr >> 31 - bi & 1) != (bo >> 3 & 1):
            return None
        goal = target if kind == "bc" else (s.lr if kind == "lr" else s.ctr) & ~3
        if link:
            s.lr = after
        return goal
    return run


def decode_31(word: int, d: int, a: int, b: int):
    """Integer instructions with primary opcode 31, as (operation, destination) or None."""
    xo, xo9 = word >> 1 & 0x3FF, word >> 1 & 0x1FF
    if xo in (0, 32):  # cmpw, cmplw
        field = d >> 2
        if d & 3:
            return None
        if xo == 0:
            return lambda s: set_crf(s, field, sx32(s.g[a]), sx32(s.g[b])), None
        return lambda s: set_crf(s, field, s.g[a], s.g[b]), None
    if xo == 19:
        def mfcr(s):
            s.g[d] = s.cr
        return mfcr, None
    if xo == 144:  # mtcrf
        mask = sum(15 << 28 - 4 * i for i in range(8) if word >> 19 - i & 1)

        def mtcrf(s):
            s.cr = s.cr & ~mask | s.g[d] & mask
        return mtcrf, None
    if xo in (339, 467):
        name = {1: "xer", 8: "lr", 9: "ctr"}.get(b << 5 | a)
        if name is None:
            return None
        if xo == 339:
            def mfspr(s):
                s.g[d] = getattr(s, name)
            return mfspr, None
        return lambda s: setattr(s, name, s.g[d]), None

    # rD = f(rA, rB). With carry: the sum of two 32-bit values and a carry bit.
    if xo == 1003:  # divwo
        divide = decode_31(word & ~0x400, d, a, b)[0]

        def overflowing(s):
            x, y = s.g[a], s.g[b]
            invalid = y == 0 or (x, y) == (0x80000000, M32)
            divide(s)
            s.xer = s.xer & ~XER_OV | (XER_SO | XER_OV if invalid else 0)
        return overflowing, d
    plain = {
        266: lambda x, y: x + y, 40: lambda x, y: y - x, 104: lambda x, y: -x,
        235: lambda x, y: x * y, 75: lambda x, y: sx32(x) * sx32(y) >> 32,
        11: lambda x, y: x * y >> 32,
        # The manual leaves the result of an invalid division open. These are the
        # values of the reference emulator's interpreter.
        491: lambda x, y: ((M32 if x >> 31 else 0) if y == 0 or (x, y) == (0x80000000, M32)
                           else abs(sx32(x)) // abs(sx32(y)) * (1 if (x ^ y) >> 31 == 0 else -1)),
        459: lambda x, y: x // y if y else 0,
    }.get(xo9)
    if plain and not word & 0x400:
        def arithmetic(s):
            s.g[d] = plain(s.g[a], s.g[b]) & M32
        return arithmetic, d
    carrying = {
        10: lambda x, y, c: x + y, 138: lambda x, y, c: x + y + c, 202: lambda x, y, c: x + c,
        234: lambda x, y, c: x + M32 + c, 8: lambda x, y, c: (x ^ M32) + y + 1,
        136: lambda x, y, c: (x ^ M32) + y + c, 200: lambda x, y, c: (x ^ M32) + c,
        232: lambda x, y, c: (x ^ M32) + M32 + c,
    }.get(xo9)
    if carrying and not word & 0x400:
        def arithmetic(s):
            total = carrying(s.g[a], s.g[b], s.xer >> 29 & 1)
            s.g[d] = total & M32
            s.xer = s.xer & ~XER_CA | total >> 32 << 29
        return arithmetic, d

    # rA = f(rS, rB)
    logic = {
        28: lambda x, y: x & y, 60: lambda x, y: x & ~y, 444: lambda x, y: x | y,
        412: lambda x, y: x | ~y, 316: lambda x, y: x ^ y, 476: lambda x, y: ~(x & y),
        124: lambda x, y: ~(x | y), 284: lambda x, y: ~(x ^ y),
        24: lambda x, y: x << (y & 63), 536: lambda x, y: x >> (y & 63),
        26: lambda x, y: 32 - x.bit_length(), 922: lambda x, y: sx16(x),
        954: lambda x, y: (x & 0xFF ^ 0x80) - 0x80,
    }.get(xo)
    if logic:
        def logical(s):
            s.g[a] = logic(s.g[d], s.g[b]) & M32
        return logical, a
    if xo in (792, 824):
        def shift_algebraic(s):
            count = b if xo == 824 else s.g[b] & 63
            value = sx32(s.g[d])
            s.g[a] = value >> count & M32
            lost = value < 0 and value & (1 << count) - 1
            s.xer = s.xer & ~XER_CA | (XER_CA if lost else 0)
        return shift_algebraic, a
    return None


MEMORY_D = {  # opcode: load, size, signed, FPU kind, update
    32: (1, 4, 0, "", 0), 33: (1, 4, 0, "", 1), 34: (1, 1, 0, "", 0), 35: (1, 1, 0, "", 1),
    36: (0, 4, 0, "", 0), 37: (0, 4, 0, "", 1), 38: (0, 1, 0, "", 0), 39: (0, 1, 0, "", 1),
    40: (1, 2, 0, "", 0), 41: (1, 2, 0, "", 1), 42: (1, 2, 1, "", 0), 43: (1, 2, 1, "", 1),
    44: (0, 2, 0, "", 0), 45: (0, 2, 0, "", 1),
    48: (1, 4, 0, "s", 0), 49: (1, 4, 0, "s", 1), 50: (1, 8, 0, "d", 0), 51: (1, 8, 0, "d", 1),
    52: (0, 4, 0, "s", 0), 53: (0, 4, 0, "s", 1), 54: (0, 8, 0, "d", 0), 55: (0, 8, 0, "d", 1),
}
# Extended opcode of the indexed forms: lwzx is 23, lwzux 55, and so on.
MEMORY_X = {(op - 32) * 32 + 23: form for op, form in MEMORY_D.items()}


def decode(word: int, cia: int):
    """Returns (kind, operation). The operation returns a branch target or None."""
    op, d, a, b = word >> 26, word >> 21 & 31, word >> 16 & 31, word >> 11 & 31
    si, ui = sx16(word), word & 0xFFFF
    run = None
    if op in (16, 18) or op == 19 and (word >> 1 & 0x3FF) in (16, 528):
        run = decode_branch(word, cia)
    elif op in (14, 15):
        value = si << 16 if op == 15 else si
        if a:
            def run(s):
                s.g[d] = s.g[a] + value & M32
        else:
            def run(s):
                s.g[d] = value & M32
    elif op in MEMORY_D:
        load, size, signed, fpu, update = MEMORY_D[op]
        run = decode_memory(load, size, signed, fpu, update, d, a, si, None)
        if run and fpu:
            return FPU_MEMORY, run
    elif op in (46, 47):
        run = decode_multiple(op == 46, d, a, si)
    elif op == 31 and (word >> 1 & 0x3FF) in (83, 146, 371):
        return SYSTEM, None  # mfmsr, mtmsr, mftb: only in main.dol, not compared
    elif op == 31 and (word >> 1 & 0x3FF) in MEMORY_X and not word & 1:
        load, size, signed, fpu, update = MEMORY_X[word >> 1 & 0x3FF]
        run = decode_memory(load, size, signed, fpu, update, d, a, 0, b)
        if run and fpu:
            return FPU_MEMORY, run
    elif op == 31:
        result = decode_31(word, d, a, b)
        if result:
            run, destination = result
            if word & 1:
                run = record(run, destination) if destination is not None else None
        elif (word >> 1 & 0x3FF) in (103, 231, 359, 487) or word & 0x3F in (12, 14):
            return ILLEGAL, None  # AltiVec, which this CPU doesn't have
    elif op in (20, 21, 23):
        mask = rotate_mask(word >> 6 & 31, word >> 1 & 31)

        def run(s):
            count = s.g[b] & 31 if op == 23 else b
            value = (s.g[d] << count | s.g[d] >> 32 - count) & mask
            s.g[a] = value | s.g[a] & ~mask if op == 20 else value
        if word & 1:
            run = record(run, a)
    elif op in (24, 25, 26, 27, 28, 29):
        value = ui << 16 if op & 1 else ui

        def run(s):
            x = s.g[d]
            s.g[a] = x | value if op < 26 else x ^ value if op < 28 else x & value
        if op >= 28:
            run = record(run, a)
    elif op in (10, 11) and not d & 3:
        def run(s):
            if op == 11:
                set_crf(s, d >> 2, sx32(s.g[a]), si)
            else:
                set_crf(s, d >> 2, s.g[a], ui)
    elif op == 7:
        def run(s):
            s.g[d] = sx32(s.g[a]) * si & M32
    elif op in (8, 12, 13):
        def run(s):
            total = (s.g[a] ^ M32) + (si & M32) + 1 if op == 8 else s.g[a] + (si & M32)
            s.g[d] = total & M32
            s.xer = s.xer & ~XER_CA | total >> 32 << 29
        if op == 13:
            run = record(run, d)
    elif op == 19:
        logic = {257: lambda x, y: x & y, 449: lambda x, y: x | y, 193: lambda x, y: x ^ y,
                 225: lambda x, y: 1 - (x & y), 33: lambda x, y: 1 - (x | y),
                 289: lambda x, y: 1 - (x ^ y), 129: lambda x, y: x & 1 - y,
                 417: lambda x, y: x | 1 - y}.get(word >> 1 & 0x3FF)
        if logic:
            def run(s):
                value = logic(s.cr >> 31 - a & 1, s.cr >> 31 - b & 1)
                s.cr = s.cr & ~(1 << 31 - d) | value << 31 - d
        elif word >> 1 & 0x3FF == 0:
            def run(s):
                field = s.cr >> 28 - 4 * (a >> 2) & 15
                s.cr = s.cr & ~(15 << 28 - 4 * (d >> 2)) | field << 28 - 4 * (d >> 2)
    elif op in (56, 57, 60, 61) or op == 4 and (word >> 1 & 0x1F) in (6, 7):
        # Paired-single load or store. All GQRs are 0 here: plain floats.
        if op == 4:
            load, update, one = (word >> 1 & 1) == 0, word >> 6 & 1, word >> 10 & 1
            run = decode_memory(load, 4, 0, "one" if one else "pair", update, d, a, 0, b)
        else:
            offset = (word & 0xFFF ^ 0x800) - 0x800
            run = decode_memory(op < 60, 4, 0, "one" if word >> 15 & 1 else "pair", op & 1, d, a,
                                offset, None)
        if run:
            return FPU_MEMORY, run
    elif op in (4, 59, 63):
        return FPU_OTHER, None
    return (INTEGER, run) if run else (UNSUPPORTED, None)


class Reference:
    """Interpreter state. Its memory accesses are checked against the native ones."""

    def __init__(self, machine):
        self.m = machine
        self.g, self.fpr, self.ps1 = [0] * 32, [0] * 32, [0] * 32
        self.lr = self.ctr = self.cr = self.xer = 0

    def start(self, state):
        self.g[:] = state.gpr
        self.lr, self.ctr, self.cr, self.xer = state.lr, state.ctr, state.cr, state.xer
        self.position = 0   # in the log of native accesses
        self.written = {}   # accesses without a callback: RAM offset -> byte

    def next_access(self, store: int, ea: int, size: int):
        log = self.m.log
        if self.position >= len(log):
            raise Diverged(f"{'store' if store else 'load'} of {size} at {ea:08X} is missing "
                           "in the native code")
        access = log[self.position]
        if access[:3] != (store, ea, size):
            raise Diverged(f"{'store' if store else 'load'} of {size} at {ea:08X}, native: "
                           f"{'store' if access[0] else 'load'} of {access[2]} at {access[1]:08X}")
        self.position += 1
        return access[3]

    def load(self, ea: int, size: int) -> int:
        offset = (ea & 0xBFFFFFFF) - RAM_BASE
        if not 0 <= offset <= self.m.state.ram_size - size:
            return self.next_access(0, ea, size)
        value = 0
        for at in range(offset, offset + size):
            byte = self.written.get(at)
            if byte is None:
                byte = self.m.before.get(at)
                if byte is None:
                    byte = self.m.ram[at]
            value = value << 8 | byte
        return value

    def store(self, ea: int, size: int, value: int) -> None:
        offset = (ea & 0xBFFFFFFF) - RAM_BASE
        if not 0 <= offset <= self.m.state.ram_size - size:
            native = self.next_access(1, ea, size)
            if native != value:
                raise Diverged(f"store of {size} at {ea:08X}: value {value:X}, native {native:X}")
            return
        for at, byte in enumerate(value.to_bytes(size, "big"), offset):
            self.written[at] = byte


# ------------------------------------------------------- differential machine

class Machine:
    """Guest RAM, the native CPUState and its callbacks. One per process.

    Hooked mode gives the native code 8 bytes of RAM, so that each access goes
    through a callback and is compared in order. Direct mode gives it all 24 MB,
    like the game; the write journal then shows what it changed.
    """

    def __init__(self, library_path: str, seed):
        self.library_path = Path(library_path)
        self.dll, self.library, self.overlays = open_library(library_path)
        self.patched, self.fixed = read_patches(self.dll)
        self.packs: dict[str, tuple[C.CDLL, NativePack]] = {}
        self.buffer = (C.c_ubyte * RAM_SIZE)()
        self.ram = memoryview(self.buffer).cast("B")
        self.clean = random.Random(f"{seed}:ram").randbytes(RAM_SIZE)
        self.salt = random.Random(f"{seed}:mmio").getrandbits(64) | 1
        self.state = CPUState()
        self.state_pointer = C.addressof(self.state)
        self.log, self.undo, self.before = [], [], {}
        self.disarm_fp = False
        self.callbacks = READ(self._read), WRITE(self._write), JOURNAL(self._journal)
        self.state.external_read, self.state.external_write = self.callbacks[:2]
        self.state.ram = C.addressof(self.buffer)
        self.state.hid2 = HID2
        self.dll.ppc_set_mem_write_journal.argtypes = [JOURNAL, C.c_void_p]
        self.dll.ppc_set_mem_write_journal.restype = None
        self.dll.ppc_set_mem_write_journal(self.callbacks[2], None)
        self.reset_ram()

    def bind_overlay(self, overlay):
        """Returns (section_table, [CHUNK, ...]) for an inline overlay or a packed REL."""
        if overlay.section_table:
            chunks = overlay.chunks[:overlay.num_chunks]
            return overlay.section_table, [CHUNK(chunk.function) for chunk in chunks]
        raw_name = overlay.name.decode()
        base_name = raw_name[:-10] if raw_name.endswith(" (patched)") else raw_name
        key = Path(base_name).stem.lower()
        if key not in self.packs:
            game_id = self.library.game_id.decode()
            pack_name = f"{key}{self.library_path.suffix}"
            pack_path = self.library_path.parent / f"g{game_id}_packs" / pack_name
            if not pack_path.is_file() and os.environ.get("MP7_TEST_PACKS_ROOT"):
                pack_path = Path(os.environ["MP7_TEST_PACKS_ROOT"]) / f"g{game_id}_packs" / pack_name
            if not pack_path.is_file():
                raise TestError(f"{raw_name}: pack library missing ({pack_path})")
            pack_dll = C.CDLL(str(pack_path))
            pack_dll.staticrecomp_get_overlay_pack.restype = C.POINTER(NativePack)
            pack = pack_dll.staticrecomp_get_overlay_pack().contents
            if (pack.abi, pack.cpu_abi, pack.cpu_size) != (OVERLAY_ABI, CPU_ABI, C.sizeof(CPUState)):
                raise TestError(f"{pack_path.name}: unexpected pack ABI {pack.abi}/{pack.cpu_abi}")
            if pack.game_id != self.library.game_id:
                raise TestError(f"{pack_path.name}: wrong game_id {pack.game_id!r}")
            pack_dll.ppc_set_mem_write_journal.argtypes = [JOURNAL, C.c_void_p]
            pack_dll.ppc_set_mem_write_journal.restype = None
            pack_dll.ppc_set_mem_write_journal(self.callbacks[2], None)
            self.packs[key] = (pack_dll, pack)
        _, pack = self.packs[key]
        for i in range(pack.num_entries):
            entry = pack.entries[i]
            if (entry.name.decode() == raw_name and entry.linked_text == overlay.linked_text
                    and entry.num_sections == overlay.num_sections
                    and entry.num_chunks == overlay.num_chunks):
                return entry.section_table, [CHUNK(entry.functions[c]) for c in range(entry.num_chunks)]
        raise TestError(f"{raw_name}: no matching entry in pack {key}")

    def reset_ram(self):
        C.memmove(self.buffer, self.clean, RAM_SIZE)

    def _after_access(self):
        if self.disarm_fp:
            self.disarm_fp = False
            self.state.msr &= ~MSR_FP

    def _read(self, _cpu, ea, size):
        offset = (ea & 0xBFFFFFFF) - RAM_BASE
        if 8 <= offset <= RAM_SIZE - size:  # the first 8 bytes are never hooked
            value = int.from_bytes(self.ram[offset:offset + size], "big")
        else:
            value = ((ea + 1) * self.salt >> 24) & (1 << 8 * size) - 1
        self.log.append((0, ea, size, value))
        self._after_access()
        return value

    def _write(self, _cpu, ea, value, size):
        value &= (1 << 8 * size) - 1
        offset = (ea & 0xBFFFFFFF) - RAM_BASE
        if 8 <= offset <= RAM_SIZE - size:
            self.undo.append((offset, bytes(self.ram[offset:offset + size])))
            self.ram[offset:offset + size] = value.to_bytes(size, "big")
        self.log.append((1, ea, size, value))
        self._after_access()

    def _journal(self, offset, size, _user):
        old = bytes(self.ram[offset:offset + size])
        self.undo.append((offset, old))
        for at, byte in enumerate(old, offset):
            self.before.setdefault(at, byte)

    def restore(self):
        for offset, old in reversed(self.undo):
            self.ram[offset:offset + len(old)] = old
        self.undo.clear()


class Values:
    """Cheap random register sets: windows into a pool of useful values."""

    def __init__(self, rng: random.Random, addresses: list[int], return_points: list[int]):
        edges = [0, 1, M32, 0x7FFFFFFF, 0x80000000, 0x7FFF, 0x8000, 0xFFFF, 31, 32, 63]
        self.rng = rng
        pool = []
        for _ in range(4096):
            kind = rng.random()
            if kind < 0.40:
                value = rng.randrange(0x80300000, RAM_END - 0x8000) & ~3
            elif kind < 0.50:
                value = rng.choice(addresses) + rng.randrange(0, 0x100, 4)
            elif kind < 0.65:
                value = rng.randint(-16, 64)
            elif kind < 0.75:
                value = rng.choice(edges)
            elif kind < 0.80:
                value = rng.randrange(0xC0000000, 0xC0000000 + RAM_SIZE)
            else:
                value = rng.getrandbits(32)
            pool.append(value & M32)
        self.pool = pool
        # Mostly doubles that are exact singles.
        self.fpr_pool = []
        for _ in range(1024):
            kind = rng.random()
            exponent = rng.randrange(897, 1151) if kind < 0.9 else rng.choice((0x7FF, 880, 0))
            fraction = rng.getrandbits(23) << 29 if kind < 0.7 else rng.getrandbits(52)
            if exponent == 0:
                fraction = 0
            self.fpr_pool.append(rng.getrandbits(1) << 63 | exponent << 52 | fraction)
        self.return_points = return_points or [RETURN_SENTINEL]

    def fill(self, state):
        rng = self.rng
        at = int(rng.random() * 4060)
        state.gpr[:] = self.pool[at:at + 32]
        state.gpr[1] = 0x80380000 + (int(rng.random() * 0x2000) << 3)
        bits = rng.getrandbits(96)
        state.cr = bits & M32
        state.xer = bits >> 32 & 0xE0000000
        state.lr = (self.return_points[int(rng.random() * len(self.return_points))]
                    if bits >> 64 & 1 else 0x80003000 + (bits >> 72 & 0xFFFC))
        state.ctr = self.pool[at + 33] if bits >> 65 & 1 else bits >> 88 & 3
        state.exception = state.program_exception = 0
        state.srr0 = state.srr1 = 0
        state.msr = MSR

    def fill_fpr(self, state):
        at = int(self.rng.random() * 950)
        state.fpr[:] = self.fpr_pool[at:at + 32]
        state.ps1[:] = self.fpr_pool[at + 32:at + 64]


FPR_OFFSET, FPR_BYTES = CPUState.fpr.offset, 512
NO_BUDGET = -(1 << 40)
STEP_LIMIT = 20000
RETRY = "retry"


class Differ:
    """Runs one linked REL natively and in the interpreter."""

    def __init__(self, machine: Machine, linked: Linked, overlay, values: Values):
        self.m, self.values = machine, values
        self.text, self.count = linked.text, linked.text_size // 4
        at = linked.text - RAM_BASE
        self.words = struct.unpack_from(f">{self.count}I", machine.ram, at)
        self.kinds, self.ops = [], []
        for i, word in enumerate(self.words):
            kind, operation = decode(word, self.text + i * 4)
            self.kinds.append(kind)
            self.ops.append(operation)
        chunks = overlay.chunks[:overlay.num_chunks]
        self.chunk_starts = [chunk.start // 4 for chunk in chunks]
        self.section_table, self.functions = machine.bind_overlay(overlay)
        self.boundaries = set(self.chunk_starts) | {self.count}
        self.covered = bytearray(self.count)
        self.directions = {i: 0 for i, w in enumerate(self.words) if is_conditional(w)}
        self.reference = Reference(machine)
        self.instructions = self.runs = 0

    def run(self, index: int, hooked: bool = True) -> str | None:
        """Runs from instruction `index` with the registers in the CPUState.

        Returns None if the results are equal. The CPUState then holds the state
        at the point where the native code returned.
        """
        m, state, s = self.m, self.m.state, self.reference
        fpu = self.kinds[index] == FPU_MEMORY
        hooked = hooked or fpu
        m.disarm_fp = fpu
        m.log.clear()
        m.before.clear()
        state.ram_size = 8 if hooked else RAM_SIZE
        state.pc = self.text + index * 4
        state.msr = MSR | MSR_FP if fpu else MSR
        s.start(state)
        if fpu:
            s.fpr[:], s.ps1[:] = state.fpr, state.ps1
        else:
            fpr_before = C.string_at(m.state_pointer + FPR_OFFSET, FPR_BYTES)
        chunk = bisect_right(self.chunk_starts, index) - 1
        self.functions[chunk](m.state_pointer)
        self.runs += 1

        pc, exception = state.pc, state.exception

        def compare():
            if state.gpr[:] != s.g:
                return ", ".join(f"r{r} {a:08X}, native {b:08X}"
                                 for r, (a, b) in enumerate(zip(s.g, state.gpr)) if a != b)
            for name in ("lr", "ctr", "cr", "xer"):
                if getattr(s, name) != getattr(state, name):
                    return f"{name} {getattr(s, name):08X}, native {getattr(state, name):08X}"
            if state.msr != (MSR & ~0x8032 if exception else MSR):
                return f"unexpected msr {state.msr:08X}"
            if fpu:
                if s.fpr != state.fpr[:] or s.ps1 != state.ps1[:]:
                    return ", ".join(
                        f"{name}{r} {a:016X}, native {b:016X}"
                        for name, ours, theirs in (("f", s.fpr, state.fpr), ("ps1_", s.ps1, state.ps1))
                        for r, (a, b) in enumerate(zip(ours, theirs)) if a != b)
            elif fpr_before != C.string_at(m.state_pointer + FPR_OFFSET, FPR_BYTES):
                return "the native code changed an FPR"
            for at in s.written.keys() | m.before.keys():
                expected = s.written.get(at, m.before.get(at))
                if m.ram[at] != expected:
                    return f"byte at {RAM_BASE + at:08X}: {expected:02X}, native {m.ram[at]:02X}"
            return None

        kinds, ops, path, log_size = self.kinds, self.ops, [], len(m.log)
        difference = None
        first = index
        try:
            while True:
                kind = kinds[index]
                if kind and not (kind == FPU_MEMORY and index == first and not path):
                    if kind == SYSTEM:
                        return None  # the native code went on; nothing to compare with
                    if kind == UNSUPPORTED:
                        raise Diverged(f"unsupported instruction {self.words[index]:08X}")
                    expected = EXC_PROGRAM if kind == ILLEGAL else EXC_FP_UNAVAILABLE
                    here = self.text + index * 4
                    if (exception, state.srr0) != (expected, here) or s.position != log_size:
                        raise Diverged(f"stops at +{index * 4:X}; native: pc {pc:08X}, "
                                       f"exception {exception:X}, srr0 {state.srr0:08X}, "
                                       f"{s.position} of {log_size} accesses")
                    problem = compare()
                    if problem:
                        raise Diverged(problem)
                    break
                path.append(index)
                target = ops[index](s)
                if fpu and not path[1:] and not s.position:
                    return RETRY  # went to the 8 bytes without a callback, so FP stayed on
                if index in self.directions:
                    self.directions[index] |= 1 if target is None else 2
                if target is None:
                    index += 1
                    if index not in self.boundaries:
                        continue
                    target = self.text + index * 4
                # Native code returns only after a branch or at the end of a chunk.
                if target == pc and not exception and s.position == log_size:
                    problem = compare()
                    if problem is None:
                        break
                    difference = difference or problem
                offset = target - self.text
                if not 0 <= offset < self.count * 4:
                    raise Diverged(f"leaves the REL for {target:08X}; native: pc {pc:08X}, "
                                   f"exception {exception:X}, {s.position} of {log_size} accesses")
                if len(path) > STEP_LIMIT:
                    raise Diverged(f"never gets to the native pc {pc:08X}")
                index = offset >> 2
        except Diverged as error:
            tail = " ".join(f"+{i * 4:X}:{self.words[i]:08X}" for i in path[-6:])
            return f"{difference or error} (entry +{first * 4:X}, last instructions {tail})"
        for i in path:
            self.covered[i] = 1
        self.instructions += len(path)
        return None

    def prepare(self, fpu: bool):
        self.values.fill(self.m.state)
        if fpu:
            self.values.fill_fpr(self.m.state)
        self.m.state.downcount = NO_BUDGET

    def probe(self, index: int, hooked: bool = True) -> str | None:
        """One run from random registers; leaves RAM as it was."""
        result = RETRY
        while result is RETRY:
            self.prepare(self.kinds[index] == FPU_MEMORY)
            result = self.run(index, hooked)
            self.m.restore()
        return result

    def function(self, entry: int, hooked: bool, max_dispatches: int = 64):
        """Runs a function from its entry like the dispatcher would.

        Calls that leave the REL return at once with a random r3. FPU arithmetic is
        skipped. Returns (error or None, reached the final blr, dispatches).
        """
        state, rng = self.m.state, self.values.rng
        self.prepare(False)
        self.values.fill_fpr(state)
        state.lr = RETURN_SENTINEL
        index, error, dispatches = entry, None, 0
        returned = False
        while dispatches < max_dispatches:
            if self.kinds[index] in (FPU_OTHER, ILLEGAL, SYSTEM):
                # A compare sets a CR field; pick one so that both ways get taken.
                if self.words[index] >> 26 == 63 and (self.words[index] >> 1 & 0x3FF) in (0, 32):
                    shift = 28 - 4 * (self.words[index] >> 23 & 7)
                    state.cr = state.cr & ~(15 << shift) | rng.choice((8, 4, 2)) << shift
                index += 1
                if index == self.count:
                    break
                continue
            state.downcount = 0
            dispatches += 1
            error = self.run(index, hooked)
            if error is RETRY:
                error = None
                break
            if error:
                break
            pc = state.srr0 if state.exception else state.pc
            state.exception = state.program_exception = 0
            if not self.text <= pc < self.text + self.count * 4:
                if pc == RETURN_SENTINEL:
                    returned = True
                    break
                state.gpr[3] = self.values.pool[int(rng.random() * 4096)]
                pc = state.lr & ~3
                if pc == RETURN_SENTINEL:  # tail call
                    returned = True
                    break
                if not self.text <= pc < self.text + self.count * 4:
                    break
            index = pc - self.text >> 2
        self.m.restore()
        return error, returned, dispatches


def is_conditional(word: int) -> bool:
    op = word >> 26
    return (op == 16 or op == 19 and (word >> 1 & 0x3FF) in (16, 528)) and word >> 21 & 20 != 20


def function_entries(linked: Linked, words) -> list[int]:
    """Instruction indexes that start a function: targets of bl, the REL's entry
    points, and what follows a blr if its address is taken or it sets up a frame."""
    entries = {address - linked.text >> 2 for address in linked.entry_points}
    for i, word in enumerate(words):
        if word >> 26 == 18 and word & 3 == 1:
            target = i + (((word & 0x03FFFFFC) ^ 0x02000000) - 0x02000000 >> 2)
            if 0 <= target < len(words):
                entries.add(target)
        if word >> 16 == 0x9421 and i and words[i - 1] == 0x4E800020:  # stwu r1 after blr
            entries.add(i)
    taken = {address - linked.text >> 2 for address in linked.data_pointers}
    taken |= {addend >> 2 for _, _, section, addend in linked.text_relocs
              if section == linked.text_index}
    entries |= {i for i in taken if i == 0 or words[i - 1] in (0x4E800020, 0)}
    return sorted(entries)


# --------------------------------------------------------------- test of a REL

MACHINE: Machine | None = None
OPTIONS: argparse.Namespace | None = None


def patch_names(library: str) -> list[str]:
    patched, fixed = read_patches(open_library(library)[0])
    return [*patched, *fixed]


def start_worker(library: str, options) -> None:
    global MACHINE, OPTIONS
    OPTIONS = options
    MACHINE = Machine(library, options.seed)


def choose_placements(rng, data: bytes, count: int) -> list[tuple[int, int]]:
    """(REL, BSS) addresses. Every second one moves both by 0x8000 modulo 0x10000,
    which flips bit 15 of each target and with it the carry of every ADDR16_HA."""
    bss_size, align, bss_align = (struct.unpack_from(">I", data, at)[0] for at in (0x20, 0x40, 0x44))
    align, bss_align = max(align, 32), max(bss_align, 32)
    middle = HEAP_START + (RAM_END - HEAP_START) // 2 & ~0xFFFF
    placements = []
    for index in range(count):
        if index % 2 == 0:
            low = rng.randrange(0, 0x10000, align), rng.randrange(0, 0x10000, bss_align)
        else:
            low = low[0] ^ 0x8000, low[1] ^ 0x8000
        place = []
        for start, end, size, offset in ((HEAP_START, middle, len(data), low[0]),
                                         (middle, RAM_END, bss_size, low[1])):
            last = (end - start - size - 0x10000) // 0x10000
            place.append(start + rng.randrange(0, last) * 0x10000 + offset)
        placements.append(tuple(place) if rng.random() < 0.5 or max(len(data), bss_size) > 0x400000
                          else swap_regions(place, middle))
    return placements


def swap_regions(place, middle):
    """Puts the BSS below the REL; both halves of the heap have the same size."""
    distance = middle - HEAP_START
    return place[0] + distance, place[1] - distance


def corrupt(kind: str, ram, linked: Linked, overlay, rng):
    """Breaks one thing. Returns (function that repairs it, affected field or None)."""
    def poke(at, change):
        old = bytes(ram[at:at + len(change)])
        ram[at:at + len(change)] = bytes(a ^ b for a, b in zip(old, change))
        return lambda: ram.__setitem__(slice(at, at + len(old)), old)

    text = linked.text - RAM_BASE
    internal = [r for r in linked.text_relocs if r[1] == LO and r[2]]
    if kind == "reloc":
        field = rng.choice(linked.text_relocs)
        # Bits that belong to the target for all relocation types.
        return poke(text + field[0], b"\0\x10"), field
    if kind == "section":
        field = rng.choice(internal)
        info = struct.unpack_from(">I", ram, linked.base - RAM_BASE + 0x10)[0] - RAM_BASE
        return poke(info + field[2] * 8, b"\0\0\0\x20"), field
    if kind == "code":
        relocated = {offset & ~3 for offset, *_ in linked.text_relocs}
        while (offset := rng.randrange(0, linked.text_size, 4)) in relocated:
            pass
        return poke(text + offset, b"\0\0\0\x04"), None
    # The table that the runtime fills in for the native code.
    field = rng.choice(internal)
    index = field[2] if kind == "table" else 0
    old = overlay[index]
    overlay[index] = old ^ 0x20 if kind == "table" else old + 4

    def repair():
        overlay[index] = old
    return repair, field


def fill_section_table(section_table, overlay, sections) -> None:
    for i, address in enumerate(sections):
        section_table[i] = address
    section_table[0] = sections[overlay.text_section] - overlay.linked_text & M32


def check_layout(name: str, linked: Linked, overlay, errors: list[str]) -> None:
    chunks = overlay.chunks[:overlay.num_chunks]
    if overlay.name.decode() != name:
        errors.append(f"the signature finds {overlay.name.decode()}")
    if overlay.text_section != linked.text_index:
        errors.append("wrong code section")
    position = relocs = 0
    for chunk in chunks:
        if chunk.start != position or chunk.end <= chunk.start or chunk.first_reloc != relocs:
            errors.append(f"chunk at +{chunk.start:X}: gap or overlap")
        for reloc in overlay.relocs[relocs:relocs + chunk.num_relocs]:
            width = 4 if reloc.type in (ADDR32, REL24) else 2
            if not chunk.start <= reloc.offset <= chunk.end - width:
                errors.append(f"+{reloc.offset:X}: relocation in the wrong chunk")
        position, relocs = chunk.end, relocs + chunk.num_relocs
    if position != linked.text_size:
        errors.append(f"chunks end at +{position:X}, code at +{linked.text_size:X}")
    table = [(r.offset, r.type, r.section, r.addend) for r in overlay.relocs[:relocs]]
    if table != linked.text_relocs:
        errors.append(f"relocation table differs from the file ({relocs} entries, "
                      f"file {len(linked.text_relocs)})")
    for address in linked.data_pointers + linked.entry_points:
        if address & 3 or not 0 <= address - linked.text < linked.text_size:
            errors.append(f"code pointer {address:08X} isn't in the code section")


def prove_detection(machine, overlays, linked, overlay, differ, rng, stats, errors) -> None:
    """Each kind of damage has to be caught by the checks that are there for it."""
    ram = machine.ram
    internal = any(kind == LO and section for _, kind, section, _ in linked.text_relocs)
    for kind in ("reloc", "section", "code"):
        if kind == "reloc" and not linked.text_relocs or kind == "section" and not internal:
            continue
        repair, _ = corrupt(kind, ram, linked, overlay, rng)
        found, sections = runtime_lookup(ram, overlays)
        caught = found is not overlay or verify_chunks(ram, overlay, sections)[0]
        repair()
        stats[f"broken {kind}, static checks"] += 1
        stats["caught"] += bool(caught)
        if not caught:
            errors.append(f"a broken {kind} wasn't noticed")
    for kind in ("reloc", "table", "table0") if internal else ():
        repair, field = corrupt(kind, ram, linked, differ.section_table if kind != "reloc" else overlay, rng)
        if kind == "reloc":
            broken = Differ(machine, linked, overlay, differ.values)  # decodes RAM again
        else:
            broken = differ
        # A single register set can hide a wrong value, for example behind a
        # multiplication by zero, so try a few.
        caught = any(broken.probe(field[0] >> 2) for _ in range(4))
        repair()
        stats[f"broken {kind}, execution"] += 1
        stats["caught"] += caught
        if not caught:
            errors.append(f"execution didn't notice a broken {kind} at +{field[0]:X}")


def test_rel(path: str) -> dict:
    machine, options = MACHINE, OPTIONS
    data = Path(path).read_bytes()
    name = Path(path).name
    rng = random.Random(f"{options.seed}:{name}")
    stats, errors = Counter(), []
    result = {"name": name, "errors": errors, "stats": stats, "complete": False}
    covered, entries = None, set()
    returned, run_functions = set(), set()
    directions: dict[int, int] = {}
    complete = True
    overlays, group = machine.overlays, None
    placements = choose_placements(rng, data, options.placements)
    if name in machine.patched or name in machine.fixed:
        overlay, extra = machine.patched.get(name) or machine.fixed[name]
        overlays = {tuple(overlay.sizes[:overlay.num_sections]): overlay}
        if name in machine.patched:
            group = extra
        else:
            info, = struct.unpack_from(">I", data, 0x10)
            text, = struct.unpack_from(">I", data, info + 8)
            placements = [(extra - (text & ~1), RAM_END - 0x1000 + 32 * i)
                          for i in range(options.placements)]
    for number, (base, bss) in enumerate(placements):
        machine.reset_ram()
        linked = Linked(machine.ram, data, base, bss)
        undo = corrupt(options.corrupt, machine.ram, linked, None, rng) \
            if options.corrupt in ("reloc", "section") else None
        overlay, sections = runtime_lookup(machine.ram, overlays)
        if overlay is None:
            errors.append("no overlay with this signature in the library")
            return result
        if group:
            before = bytes(machine.ram)
            original = group.original.contents.name.decode()
            errors += check_group(machine.ram, original, (REL_DIR / original).read_bytes(), group,
                                  linked)
            machine.ram[:] = before
        check_layout(f"{original} (patched)" if group else name, linked, overlay, errors)
        if undo is None and sections != linked.sections:
            errors.append("section table differs from the link")
        found, chunks, fields = verify_chunks(machine.ram, overlay, sections)
        errors += [f"at {base:08X}: {error}" for error in found]
        stats["placements"] += 1
        stats["chunks"] += chunks
        stats["fields"] += fields
        if number % 2:
            for _, kind, section, addend in linked.text_relocs:
                if kind == HA and section:
                    stats["HA fields"] += 1
                    old, new = previous[section] + addend, sections[section] + addend
                    stats["HA carry changed"] += old >> 15 & 1 != new >> 15 & 1
        previous = sections
        section_table, _ = machine.bind_overlay(overlay)
        fill_section_table(section_table, overlay, sections)
        if options.corrupt in ("table", "table0"):
            corrupt(options.corrupt, machine.ram, linked, section_table, rng)

        words = struct.unpack_from(f">{linked.text_size // 4}I", machine.ram,
                                   linked.text - RAM_BASE)
        return_points = [linked.text + i * 4 + 4 for i, w in enumerate(words[:-1])
                         if w >> 26 == 18 and w & 1]
        values = Values(rng, [a for a in sections if a], return_points)
        differ = Differ(machine, linked, overlay, values)
        machine.state.gqr[:] = [0] * 8
        if not options.corrupt and number == 0:
            prove_detection(machine, overlays, linked, overlay, differ, rng, stats, errors)
            differ = Differ(machine, linked, overlay, values)  # forget those runs
        linked_image = bytes(machine.ram)

        def note(error, where):
            stats["mismatches"] += 1
            if stats["mismatches"] <= options.details:
                errors.append(f"{where}, REL at {base:08X}, code at {linked.text:08X}: {error}")

        # Whole functions, alternating between hooked and direct memory.
        for at, entry in enumerate(function_entries(linked, words)):
            if time.time() > options.deadline:
                complete = False
                break
            error, finished, dispatches = differ.function(entry, (at + number) % 2 == 0)
            stats["function runs"] += 1
            stats["dispatches"] += dispatches
            run_functions.add(entry)
            if finished:
                returned.add(entry)
            if error:
                note(error, f"function +{entry * 4:X}")
        entries |= set(function_entries(linked, words))

        # Then each instruction that hasn't been reached in this round.
        kinds = differ.kinds
        seen = bytes(differ.covered)
        for sweep in range(options.rounds):
            if sweep:
                differ.covered = bytearray(differ.count)
            for index in range(differ.count):
                if differ.covered[index] or kinds[index] not in (INTEGER, FPU_MEMORY):
                    continue
                if differ.runs & 63 == 0 and time.time() > options.deadline:
                    complete = False
                    break
                error = differ.probe(index, hooked=differ.runs % 4 != 0)
                if error:
                    note(error, f"instruction +{index * 4:X}")
            seen = bytes(a | b for a, b in zip(seen, differ.covered))
        # And both ways of every conditional branch.
        for index, ways in differ.directions.items():
            if ways == 3 or time.time() > options.deadline:
                continue
            for cr, ctr in ((0, 1), (M32, 1), (0, 2), (M32, 2)):
                differ.prepare(False)
                machine.state.cr, machine.state.ctr = cr, ctr
                error = differ.run(index)
                machine.restore()
                if error:
                    note(error, f"branch +{index * 4:X}")
        if bytes(machine.ram) != linked_image:
            errors.append("the native code changed RAM without reporting it")
        stats["compared instructions"] += differ.instructions
        stats["runs"] += differ.runs
        covered = seen if covered is None else bytes(a & b for a, b in zip(covered, seen))
        for index, ways in differ.directions.items():
            directions[index] = directions.get(index, 3) & ways

    relocated = {offset >> 2 for offset, *_ in linked.text_relocs}
    totals = Counter(kinds)
    reached = Counter(kind for kind, hit in zip(kinds, covered) if hit)
    stats["instructions"] = len(words)
    for label, kind in (("integer", INTEGER), ("fpu memory", FPU_MEMORY), ("fpu other", FPU_OTHER),
                        ("illegal", ILLEGAL), ("unsupported", UNSUPPORTED),
                        ("system", SYSTEM)):
        stats[label], stats[label + " hit"] = totals[kind], reached[kind]
    stats["relocated"] = len(relocated)
    stats["relocated hit"] = sum(covered[i] for i in relocated)
    for label, test in (("calls", lambda w: w >> 26 == 18 and w & 1),
                        ("indirect calls", lambda w: w & 0xFC0007FF == 0x4C000421),
                        ("returns", lambda w: w & 0xFC0007FF == 0x4C000020),
                        ("lr moves", lambda w: w & 0xFC1FFFFE in (0x7C0802A6, 0x7C0803A6))):
        where = [i for i, w in enumerate(words) if test(w)]
        stats[label], stats[label + " hit"] = len(where), sum(covered[i] for i in where)
    stats["conditional"] = len(directions)
    stats["conditional hit"] = sum(ways == 3 for ways in directions.values())
    stats["functions"] = len(entries)
    stats["functions run"] = len(run_functions)
    stats["functions returned"] = len(returned)
    result["unsupported"] = Counter(f"{w:08X}" for w, k in zip(words, kinds) if k == UNSUPPORTED)
    result["complete"] = complete
    return result


# ------------------------------------------------------------------------ main

def report(total: Counter, results: list[dict], elapsed: float) -> None:
    def share(label):
        return f"{total[label + ' hit']:,} of {total[label]:,}"

    print(f"\nStatic checks: {total['placements']} links of {len(results)} RELs, "
          f"{total['chunks']:,} chunk hashes, {total['fields']:,} relocated fields; carry flipped "
          f"in {total['HA carry changed']:,} of {total['HA fields']:,} ADDR16_HA comparisons "
          "with REL targets")
    print(f"Execution: {total['runs']:,} native runs, {total['compared instructions']:,} "
          "instructions compared. Compared at every address:")
    for label, text in (("integer", "integer, load/store and branch instructions"),
                        ("fpu memory", "FPU and paired-single loads and stores"),
                        ("relocated", "instructions with a relocation"),
                        ("calls", "bl"), ("indirect calls", "bctrl"), ("returns", "blr and bclr"),
                        ("lr moves", "mflr and mtlr"),
                        ("conditional", "conditional branches, both ways")):
        print(f"  {share(label):>24}  {text}")
    print(f"Functions: {total['functions run']:,} of {total['functions']:,} run from their entry, "
          f"{total['functions returned']:,} of them to the final return")
    print(f"Skipped: {total['fpu other']:,} FPU arithmetic, {total['illegal']:,} AltiVec words, "
          f"{total['system']:,} MSR and time base moves, "
          f"{total['unsupported']:,} unsupported, of {total['instructions']:,} instructions")
    broken = {key: value for key, value in total.items() if key.startswith("broken ")}
    if broken:
        print(f"Deliberate damage: {total['caught']} of {sum(broken.values())} caught "
              f"({', '.join(f'{key[7:]}: {value}' for key, value in broken.items())})")
    print(f"Mismatches: {total['mismatches']:,}. Time: {elapsed:.0f} s")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--rel", action="append", help="test only this file; can be repeated")
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--time-limit", type=float, default=0, metavar="SECONDS",
                        help="stop the execution part after this time; static checks always finish")
    parser.add_argument("--placements", type=int, default=2, help="addresses per REL (default 2)")
    parser.add_argument("--rounds", type=int, default=1,
                        help="passes over all instructions per address (default 1)")
    parser.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) - 2))
    parser.add_argument("--details", type=int, default=5, help="mismatches to print per REL")
    parser.add_argument("--corrupt", choices=("reloc", "section", "table", "table0"),
                        help="break every REL like this on purpose; the test must then fail")
    parser.add_argument("--library", type=Path,
                        help="test this file instead of the one in build/overlays/native")
    parser.add_argument("--patched", type=Path, default=BUILD_DIR / "patched", metavar="FOLDER",
                        help="where the build left the files of the library's patched code")
    options = parser.parse_args()
    default_library = options.library is None
    if default_library:
        options.library = BUILD_DIR / "native" / f"gGP7E01_overlays_index{LIBRARY_SUFFIX}"
    if options.placements < 2 or options.rounds < 1 or options.jobs < 1:
        parser.error("needs at least two placements, one round and one job")

    every = sorted(REL_DIR.glob("*.rel"), key=lambda p: p.name.lower())
    wanted = {name.lower() for name in options.rel or ()}
    rels = [p for p in every if not wanted or p.name.lower() in wanted]
    if not options.library.is_file():
        print(f"error: {options.library} is missing; run tools/build_overlays.py", file=sys.stderr)
        return 2
    table = BUILD_DIR / "generated" / "overlays.c"
    if default_library and table.is_file() and \
            table.stat().st_mtime > options.library.stat().st_mtime:
        print(f"error: {options.library} is older than the generated code", file=sys.stderr)
        return 2

    started = time.time()
    options.deadline = started + options.time_limit if options.time_limit else float("inf")
    results, failed = [], False
    with tempfile.TemporaryDirectory(prefix="overlay-test-", ignore_cleanup_errors=True) as folder:
        # A loaded library can't be replaced by a build, so use a copy.
        os.environ["MP7_TEST_PACKS_ROOT"] = str(options.library.parent.resolve())
        library = shutil.copy2(options.library, folder)
        # In a process of its own, so that this one doesn't keep the copy open.
        with ProcessPoolExecutor(1) as pool:
            names = pool.submit(patch_names, str(library)).result()
        if wanted:
            names = [n for n in names if n.removeprefix("patched_").lower() in wanted]
        rels += [options.patched / name for name in names]
        unknown = wanted - {path.name.removeprefix("patched_").lower() for path in rels}
        if not rels or unknown:
            print(f"error: no such REL: {', '.join(sorted(unknown)) or REL_DIR}", file=sys.stderr)
            return 2
        missing = [str(path) for path in rels if not path.is_file()]
        if missing:
            print(f"error: missing {', '.join(missing)}", file=sys.stderr)
            return 2
        rels.sort(key=lambda p: -p.stat().st_size)
        with ProcessPoolExecutor(min(options.jobs, len(rels)), initializer=start_worker,
                                 initargs=(str(library), options)) as pool:
            futures = {pool.submit(test_rel, str(path)): path.name for path in rels}
            for future in as_completed(futures):
                try:
                    result = future.result()
                except Exception as error:  # a crash in native code ends up here too
                    result = {"name": futures[future], "stats": Counter(), "complete": False,
                              "errors": [f"{type(error).__name__}: {error}"], "unsupported": {}}
                results.append(result)
                for error in result["errors"][:options.details + 5]:
                    print(f"{result['name']}: {error}")
                failed |= bool(result["errors"]) or result["stats"]["mismatches"] > 0

    total = Counter()
    unsupported = Counter()
    for result in results:
        total.update(result["stats"])
        unsupported.update(result.get("unsupported", {}))
    report(total, results, time.time() - started)
    if unsupported:
        print("Unsupported words:", ", ".join(f"{w} x{n}" for w, n in unsupported.most_common(20)))
    partial = sum(not result["complete"] for result in results)
    if partial:
        print(f"Incomplete: {partial} REL(s) weren't run completely")
    print("FAILED" if failed else "PASSED" + (" (as far as it got)" if partial else ""),
          f"- {sum(not r['errors'] for r in results)} of {len(results)} RELs without errors, "
          f"seed {options.seed}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
