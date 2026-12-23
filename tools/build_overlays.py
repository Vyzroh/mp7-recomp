#!/usr/bin/env python3
"""Recompile overlays (REL files) into one native library for the runner.

Experimental and opt-in: the runner uses the library only with
--native-overlays <path>. Run setup.py first; this needs the built DolRecomp,
the extracted game, Clang and the same build tools as setup.py.

Usage:
    python tools/build_overlays.py bootDll.rel          one or more overlays
    python tools/build_overlays.py --all                every overlay
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT))
import setup  # noqa: E402

DOLPHIN_DIR = REPO_ROOT / "lib" / "ModernGekko" / "vendor" / "dolphin"
BUILD_DIR = REPO_ROOT / "build" / "overlays"
GAME_ID = "GP7E01"
CHUNK_INSTRUCTIONS = 1024  # same as mp7_prepare.cpp

# Linked addresses only name the generated functions, so every overlay gets its
# own range. They must not overlap main.dol and stay within branch range of it.
FIRST_BASE = 0x80500000
BASE_ALIGN = 0x1000
LAST_ADDRESS = 0x82000000

R_PPC_ADDR32, R_PPC_ADDR16_LO, R_PPC_ADDR16_HI, R_PPC_ADDR16_HA, R_PPC_REL24 = 1, 4, 5, 6, 10
R_DOLPHIN_NOP, R_DOLPHIN_SECTION, R_DOLPHIN_END = 201, 202, 203


# Code in main.dol that runs with address translation off: the OS copies it to
# low memory, or enters it by its physical address. It is recompiled like a REL,
# because it has to work at another address.
# name: (address, size, SHA-1, offset of the patched 16-bit value or None,
#        [(physical address, patched value)])
REAL_MODE_CODE = {
    "os_vector": (0x8009E244, 0x98, "ad0085fa71c343cfe39f077065b258b004d6e04e", 0x6A,
                  [(v, n) for n, v in enumerate((
                      0x100, 0x200, 0x300, 0x400, 0x500, 0x600, 0x700, 0x800, 0x900,
                      0xC00, 0xD00, 0xF00, 0x1300, 0x1400, 0x1700)) if v != 0xC00]),
    "os_syscall": (0x800A4BE8, 0x1C, "d4f8f6b99dcdb630f2d88a0528948377c375558e", None, [(0xC00, 0)]),
    "os_config24mb": (0x800A2E74, 0x80, "968792c4f1f16ff11bd8946576d9afb1f417059c", None, [(0xA2E74, 0)]),
    "os_config48mb": (0x800A2EF4, 0x80, "aae2af58f5bcd518888b1024adce0e1b6f7de3ba", None, [(0xA2EF4, 0)]),
}
REAL_MODE_BASE = 0x804F0000

# Patched main.dol code is recompiled in the pieces that the main module uses
# when DOLRECOMP_C_CHUNK_INSTRUCTIONS isn't set. Smaller pieces divide these.
MAIN_CHUNK_BYTES = 0x4000
# Inserted code goes where Dolphin puts its Gecko handler, which is off then.
# Dolphin hooks the first address of that area.
INSERT_ADDRESS, INSERT_END = 0x80001900, 0x80003000
HOOK_LIST = REPO_ROOT / "config" / "hle_functions.txt"
PATCH_INI = REPO_ROOT / "config" / "GameSettings" / "GP7E01.ini"
WRAPPED_TEXT = 0x58  # offset of the code in a file made by wrap_code()


class BuildError(Exception):
    pass


class Rel:
    def __init__(self, path: Path):
        self.path = path
        self.name = path.name
        self.data = data = path.read_bytes()
        self.module_id, = struct.unpack_from(">I", data, 0)
        count, table = struct.unpack_from(">2I", data, 0x0C)
        self.bss_size, = struct.unpack_from(">I", data, 0x20)
        self.sections = [struct.unpack_from(">2I", data, table + i * 8) for i in range(count)]
        code = [i for i, (offset, size) in enumerate(self.sections) if offset & 1 and size]
        if len(code) != 1:
            raise BuildError(f"{self.name}: expected one code section, found {len(code)}")
        self.text = code[0]
        self.text_offset = self.sections[self.text][0] & ~1
        self.text_size = self.sections[self.text][1]
        self.relocs = self._read_relocs()
        self.base = 0

    def _read_relocs(self) -> list[tuple[int, int, int, int]]:
        """(offset, type, target section or 0 for main.dol, addend) in the code section."""
        imports, size = struct.unpack_from(">2I", self.data, 0x28)
        relocs = []
        for entry in range(imports, imports + size, 8):
            module, cursor = struct.unpack_from(">2I", self.data, entry)
            if module not in (0, self.module_id):
                raise BuildError(f"{self.name}: refers to module {module}")
            section = offset = 0
            while True:
                delta, kind, target, addend = struct.unpack_from(">HBBI", self.data, cursor)
                cursor += 8
                if kind == R_DOLPHIN_END:
                    break
                if kind == R_DOLPHIN_SECTION:
                    section, offset = target, 0
                    continue
                offset += delta
                if section != self.text or kind in (0, R_DOLPHIN_NOP):
                    continue
                if kind not in (R_PPC_ADDR32, R_PPC_ADDR16_LO, R_PPC_ADDR16_HI,
                                R_PPC_ADDR16_HA, R_PPC_REL24):
                    raise BuildError(f"{self.name}: unsupported relocation type {kind}")
                if module != 0 and target == 0:
                    raise BuildError(f"{self.name}: relocation without a section")
                relocs.append((offset, kind, target if module else 0, addend))
        return sorted(relocs)

    def masked_text(self) -> bytes:
        """The code with every relocated bit cleared."""
        text = bytearray(self.data[self.text_offset:self.text_offset + self.text_size])
        for offset, kind, _, _ in self.relocs:
            if kind == R_PPC_ADDR32:
                text[offset:offset + 4] = bytes(4)
            elif kind == R_PPC_REL24:
                word, = struct.unpack_from(">I", text, offset)
                struct.pack_into(">I", text, offset, word & 0xFC000003)
            else:
                text[offset:offset + 2] = bytes(2)
        return bytes(text)


def fnv1a64(data: bytes) -> int:
    value = 0xCBF29CE484222325
    for byte in data:
        value = ((value ^ byte) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return value


def write_if_changed(path: Path, text: str) -> None:
    if not path.is_file() or path.read_text(encoding="ascii") != text:
        path.write_text(text, encoding="ascii", newline="\n")


def detect_region(game_dir: Path) -> str:
    boot_bin = game_dir / "sys" / "boot.bin"
    if boot_bin.is_file():
        raw = boot_bin.read_bytes()[:6]
        if len(raw) == 6:
            return raw.decode("ascii", errors="replace")
    return GAME_ID


def region_config(region: str) -> tuple[Path, Path, dict]:
    """Return (hook_list, patch_ini, real_mode_code) for a region ID."""
    if region == "GP7E01":
        return HOOK_LIST, PATCH_INI, REAL_MODE_CODE
    hook_list = REPO_ROOT / "config" / "regions" / f"{region}_hle_functions.txt"
    patch_ini = REPO_ROOT / "config" / "GameSettings" / f"{region}.ini"
    json_path = REPO_ROOT / "config" / "regions" / f"{region}.json"
    if not json_path.is_file():
        raise BuildError(f"unsupported region {region!r} (no {json_path.name})")
    data = json.loads(json_path.read_text(encoding="utf-8"))
    by_name = {e["name"]: e for e in data["entries"]["real_mode_code"]}
    vectors = REAL_MODE_CODE["os_vector"][4]
    rm = {}
    for name in ("os_vector", "os_syscall", "os_config24mb", "os_config48mb"):
        e = by_name[name]
        addr = int(e["ported"], 16)
        size = int(e["size"], 16)
        sha1 = e["sha1"]
        patched = int(e["patch_offset"], 16) if "patch_offset" in e else None
        if name == "os_vector":
            places = vectors
        elif name == "os_syscall":
            places = [(0xC00, 0)]
        else:
            places = [(addr & 0x3FFFFFFF, 0)]
        rm[name] = (addr, size, sha1, patched, places)
    return hook_list, patch_ini, rm


def expected_chunk_starts(text_size: int) -> list[int]:
    step = CHUNK_INSTRUCTIONS * 4
    return list(range(0, text_size, step))


def read_generated_starts(rel: Rel, output: Path) -> list[int]:
    header = (output / "generated" / "generated.h").read_text()
    linked_text = rel.base + rel.text_offset
    starts = sorted(int(a, 16) - linked_text
                    for a in re.findall(r"void func_([0-9A-F]{8})\(CPUState\* ctx\);", header))
    if not starts or starts[0] != 0 or f"u32 dolrecomp_rel_{rel.base:08X}[];" not in header:
        raise BuildError(f"{rel.name}: DolRecomp's output doesn't match the file")
    return starts


def recompile(rel: Rel, dolrecomp: Path, generated: Path, hook_list: Path = HOOK_LIST,
              build_dir: Path = BUILD_DIR, write_inline_table: bool = False) -> None:
    output = generated / rel.path.stem
    stamp = output / "stamp.txt"
    state = f"{rel.base:08X} {CHUNK_INSTRUCTIONS} {int(write_inline_table)} {hashlib.sha1(rel.data).hexdigest()} " \
            f"{dolrecomp.stat().st_mtime_ns} {hashlib.sha1(hook_list.read_bytes()).hexdigest()}\n"
    if not stamp.is_file() or stamp.read_text(encoding="ascii") != state:
        previous = build_dir / "previous_code" / output.name
        shutil.rmtree(previous, ignore_errors=True)
        if output.is_dir():
            previous.parent.mkdir(parents=True, exist_ok=True)
            output.rename(previous)
        output.mkdir(parents=True)
        result = subprocess.run(
            [str(dolrecomp), str(rel.path), str(output), "--gamecube", "--rel-relocatable",
             f"--rel-base=0x{rel.base:08X}", f"--hook-list={hook_list}"],
            capture_output=True, text=True,
            env={**os.environ, "DOLRECOMP_C_CHUNK_INSTRUCTIONS": str(CHUNK_INSTRUCTIONS)})
        if result.returncode:
            raise BuildError(f"{rel.name}: DolRecomp failed\n{result.stdout}{result.stderr}")
        if write_inline_table:
            write_table(rel, output)
        keep_times(previous, output)
        stamp.write_text(state, encoding="ascii")


def keep_times(previous: Path, output: Path) -> None:
    """A file with the same content keeps its time, so that it isn't compiled again."""
    for path in output.rglob("*"):
        old = previous / path.relative_to(output)
        if path.is_file() and old.is_file() and old.read_bytes() == path.read_bytes():
            os.utime(path, ns=(path.stat().st_atime_ns, old.stat().st_mtime_ns))
    shutil.rmtree(previous, ignore_errors=True)


def write_table(rel: Rel, output: Path) -> None:
    linked_text = rel.base + rel.text_offset
    starts = read_generated_starts(rel, output)
    ends = starts[1:] + [rel.text_size]

    masked = rel.masked_text()
    chunks, position = [], 0
    for start, end in zip(starts, ends):
        first = position
        while position < len(rel.relocs) and rel.relocs[position][0] < end:
            position += 1
        chunks.append(f"    {{0x{start:X}u, 0x{end:X}u, {first}u, {position - first}u, "
                      f"0x{fnv1a64(masked[start:end]):016X}ull, func_{linked_text + start:08X}}},")
    if position != len(rel.relocs):
        raise BuildError(f"{rel.name}: relocation outside the code")

    lines = [
        "// Generated by build_overlays.py. Do not edit.",
        '#include "generated/generated.h"',
        '#include "StaticRecompOverlayABI.h"',
        "",
        f"u32 dolrecomp_rel_{rel.base:08X}[{len(rel.sections)}];",
        "static const u32 s_sizes[] = {" + ", ".join(f"0x{s:X}u" for _, s in rel.sections) + "};",
        "static const StaticRecompOverlayReloc s_relocs[] = {",
        *(f"    {{0x{o:X}u, {k}, {t}, 0x{a:X}u}}," for o, k, t, a in rel.relocs or [(0, 0, 0, 0)]),
        "};",
        "static const StaticRecompOverlayChunk s_chunks[] = {",
        *chunks,
        "};",
        f"const StaticRecompOverlay overlay_{rel.base:08X} = {{",
        f'    "{rel.name}", s_sizes, {len(rel.sections)}u, {rel.text}u, 0x{linked_text:08X}u,',
        f"    dolrecomp_rel_{rel.base:08X}, s_chunks, {len(chunks)}u, s_relocs}};",
        "",
    ]
    write_if_changed(output / "table.c", "\n".join(lines))


def append_index_metadata(rel: Rel, lines: list[str]) -> None:
    linked_text = rel.base + rel.text_offset
    starts = expected_chunk_starts(rel.text_size)
    if not starts:
        raise BuildError(f"{rel.name}: empty code section")
    ends = starts[1:] + [rel.text_size]
    masked = rel.masked_text()
    chunks, position = [], 0
    for start, end in zip(starts, ends):
        first = position
        while position < len(rel.relocs) and rel.relocs[position][0] < end:
            position += 1
        chunks.append(f"    {{0x{start:X}u, 0x{end:X}u, {first}u, {position - first}u, "
                      f"0x{fnv1a64(masked[start:end]):016X}ull, 0}},")
    if position != len(rel.relocs):
        raise BuildError(f"{rel.name}: relocation outside the code")
    lines += [
        f"static const u32 s_sizes_{rel.base:08X}[] = {{" +
        ", ".join(f"0x{s:X}u" for _, s in rel.sections) + "};",
        f"static const StaticRecompOverlayReloc s_relocs_{rel.base:08X}[] = {{",
        *(f"    {{0x{o:X}u, {k}, {t}, 0x{a:X}u}}," for o, k, t, a in rel.relocs or [(0, 0, 0, 0)]),
        "};",
        f"static const StaticRecompOverlayChunk s_chunks_{rel.base:08X}[] = {{",
        *chunks,
        "};",
        f"const StaticRecompOverlay overlay_{rel.base:08X} = {{",
        f'    "{rel.name}", s_sizes_{rel.base:08X}, {len(rel.sections)}u, {rel.text}u, 0x{linked_text:08X}u,',
        f"    0, s_chunks_{rel.base:08X}, {len(chunks)}u, s_relocs_{rel.base:08X}}};",
        "",
    ]


def write_index_metadata(rels: list[Rel], sets: list[PatchSet], generated: Path) -> None:
    lines = [
        "// Generated by build_overlays.py. Do not edit.",
        '#include "StaticRecompOverlayABI.h"',
        "",
    ]
    for rel in rels:
        append_index_metadata(rel, lines)
    for patch_set in sets:
        for _, patched in patch_set.overlays:
            append_index_metadata(patched, lines)
    lines.append("")
    write_if_changed(generated / "index_tables.c", "\n".join(lines))


def write_pack(pack_rels: list[Rel], generated: Path, path: Path, game_id: str) -> None:
    lines = [
        "// Generated by build_overlays.py. Do not edit.",
        '#include "StaticRecompOverlayABI.h"',
        "",
    ]
    entries = []
    for rel in pack_rels:
        output = generated / rel.path.stem
        linked_text = rel.base + rel.text_offset
        starts = read_generated_starts(rel, output)
        expected = expected_chunk_starts(rel.text_size)
        if starts != expected:
            raise BuildError(f"{rel.name}: DolRecomp chunk layout ({len(starts)}) differs from expected ({len(expected)})")
        lines.append(f"u32 dolrecomp_rel_{rel.base:08X}[{len(rel.sections)}];")
        for start in starts:
            lines.append(f"extern void func_{linked_text + start:08X}(CPUState* ctx);")
        lines.append(f"static const StaticRecompChunkFn s_funcs_{rel.base:08X}[] = {{")
        for start in starts:
            lines.append(f"    func_{linked_text + start:08X},")
        lines.append("};")
        entries.append(
            f'    {{"{rel.name}", 0x{linked_text:08X}u, {len(rel.sections)}u, '
            f"dolrecomp_rel_{rel.base:08X}, s_funcs_{rel.base:08X}, {len(starts)}u}},")
    lines += [
        "static const StaticRecompOverlayPackEntry s_entries[] = {",
        *entries,
        "};",
        "static const StaticRecompOverlayPack s_pack = {",
        "    STATICRECOMP_OVERLAY_ABI_VERSION, GXRUNTIME_CPU_ABI_VERSION, (u32)sizeof(CPUState),",
        f'    "{game_id}", s_entries, {len(pack_rels)}u}};',
        "",
        "#if defined(_WIN32)",
        "__declspec(dllexport)",
        "#else",
        '__attribute__((visibility("default")))',
        "#endif",
        "const StaticRecompOverlayPack* staticrecomp_get_overlay_pack(void)",
        "{",
        "  return &s_pack;",
        "}",
        "",
    ]
    write_if_changed(path, "\n".join(lines))


def read_dol(data: bytes, address: int, size: int) -> bytes:
    header = struct.unpack_from(">54I", data, 0)
    for offset, start, length in zip(header[:18], header[18:36], header[36:]):
        if start <= address and address + size <= start + length:
            return data[offset + address - start:offset + address - start + size]
    raise BuildError(f"main.dol has nothing at 0x{address:08X}")


def wrap_code(path: Path, code: bytes, relocs: list[tuple[int, int, int, int]]) -> Rel:
    """Writes code as a REL with three sections: none, the code, a value (4 bytes of bss).

    relocs: (offset, type, 2 for the value, addend)"""
    stream = imports = b""
    if relocs:
        stream, position = struct.pack(">HBBI", 0, R_DOLPHIN_SECTION, 1, 0), 0
        for offset, kind, section, addend in relocs:
            stream += struct.pack(">HBBI", offset - position, kind, section, addend)
            position = offset
        stream += struct.pack(">HBBI", 0, R_DOLPHIN_END, 0, 0)
        imports = struct.pack(">2I", 1, WRAPPED_TEXT + len(code))
    end = WRAPPED_TEXT + len(code)
    header = struct.pack(">12I", 1, 0, 0, 3, 0x40, 0, 0, 1, 4, end, end + len(stream),
                         len(imports)).ljust(0x40, b"\0")
    sections = struct.pack(">6I", 0, 0, WRAPPED_TEXT | 1, len(code), 0, 4)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(header + sections + code + stream + imports)
    return Rel(path)


def branch(source: int, target: int) -> int:
    return 0x48000000 | ((target - source) & 0x03FFFFFC)


class PatchSet:
    """One Gecko code as patched code. Nothing is done if it needs a code handler."""

    def __init__(self, code: dict, main_dol: bytes, rels: list[Rel], folder: Path,
                 cursor: int, next_base: int):
        self.name = code["name"]
        self.main: list[Rel] = []      # patched parts of main.dol
        self.inserts: list[Rel] = []   # inserted code
        self.overlays: list[tuple[Rel, Rel]] = []  # original, patched
        # (original or None, patched or None, writes, inserts)
        self.groups: list[tuple[Rel | None, Rel | None, list, list]] = []
        self.folder, self.cursor, self.next_base = folder, cursor, next_base
        by_name = {rel.name: rel for rel in rels}
        effects: dict[str, list[dict]] = {}
        for effect in code["effects"]:
            if effect["class"] == "dynamic":
                if not effect.get("drop_when_static"):
                    raise BuildError(f"{self.name}: line {effect['line']} can't be static")
                continue
            file = effect["target"]["rel"] if effect["class"] == "overlay" else "main.dol"
            effects.setdefault(file, []).append(effect)
        self._main(effects.pop("main.dol", []), main_dol)
        for rel in rels:  # also for overlays that aren't built, so that bases stay the same
            if rel.name in effects:
                self._overlay(by_name[rel.name], effects.pop(rel.name))
        if effects:
            raise BuildError(f"{self.name}: missing {', '.join(effects)}")

    def all(self) -> list[Rel]:
        return self.main + self.inserts + [patched for _, patched in self.overlays]

    def _insert(self, effect: dict, section: int, offset: int) -> tuple[int, tuple]:
        words = [int(word, 16) for word in effect["instructions"]]
        if words[-1] == 0x60000000:  # padding
            words.pop()
        code = struct.pack(f">{len(words) + 1}I", *words, 0x48000000)
        rel = wrap_code(self.folder / f"insert_{self.cursor:08X}.rel", code,
                        [(len(words) * 4, R_PPC_REL24, 2, 0)])
        rel.base = self.cursor - WRAPPED_TEXT
        address, self.cursor = self.cursor, self.cursor + len(code)
        if self.cursor > INSERT_END:
            raise BuildError(f"{self.name}: too much inserted code")
        self.inserts.append(rel)
        return address, (rel, words, address, section, offset + 4)

    def _main(self, effects: list[dict], main_dol: bytes) -> None:
        header = struct.unpack_from(">54I", main_dol, 0)
        writes, inserts, patched = [], [], {}
        for effect in effects:
            address, original = int(effect["address"], 16), int(effect["original"], 16)
            if read_dol(main_dol, address, 4) != struct.pack(">I", original):
                raise BuildError(f"{self.name}: main.dol differs at 0x{address:08X}")
            if effect["kind"] == "insert":
                target, insert = self._insert(effect, 0, address)
                inserts.append(insert)
                writes.append((0, address, original, target, 1))
                patched[address] = branch(address, target)
            else:
                writes.append((0, address, original, int(effect["value"], 16), 0))
                patched[address] = int(effect["value"], 16)
        if not writes:
            return
        chunks = set()
        for address in patched:
            for start, size in zip(header[18:25], header[36:43]):
                if start <= address < start + size:
                    first = start + (address - start) // MAIN_CHUNK_BYTES * MAIN_CHUNK_BYTES
                    chunks.add((first, min(MAIN_CHUNK_BYTES, start + size - first)))
        for start, size in sorted(chunks):
            code = bytearray(read_dol(main_dol, start, size))
            for address, word in patched.items():
                if start <= address < start + size:
                    struct.pack_into(">I", code, address - start, word)
            rel = wrap_code(self.folder / f"main_{start:08X}.rel", bytes(code), [])
            rel.base = start - WRAPPED_TEXT
            self.main.append(rel)
        self.groups.append((None, None, writes, inserts))

    def _overlay(self, original: Rel, effects: list[dict]) -> None:
        data, writes, inserts, hooks = bytearray(original.data), [], [], []
        relocated = {offset & ~3 for offset, _, _, _ in original.relocs}
        for effect in effects:
            target = effect["target"]
            section, offset = target["section"], int(target["section_offset"], 16)
            word, position = int(target["original"], 16), int(target["file_offset"], 16)
            if struct.unpack_from(">I", data, position) != (word,):
                raise BuildError(f"{self.name}: {original.name} differs at 0x{position:X}")
            if section == original.text and offset in relocated:
                raise BuildError(f"{self.name}: {original.name} has a relocation at 0x{offset:X}")
            if effect["kind"] == "insert":
                address, insert = self._insert(effect, section, offset)
                inserts.append(insert)
                writes.append((section, offset, word, address, 1))
                hooks.append((offset, address))
                struct.pack_into(">I", data, position, 0x48000000)
            else:
                writes.append((section, offset, word, int(effect["value"], 16), 0))
                struct.pack_into(">I", data, position, int(effect["value"], 16))
        # One more import list, with the branches to the inserted code.
        imports, size = struct.unpack_from(">2I", data, 0x28)
        table = bytes(data[imports:imports + size])
        stream, position = struct.pack(">HBBI", 0, R_DOLPHIN_SECTION, original.text, 0), 0
        for offset, address in sorted(hooks):
            while offset - position > 0xFFFF:
                stream += struct.pack(">HBBI", 0xFFFF, R_DOLPHIN_NOP, 0, 0)
                position += 0xFFFF
            stream += struct.pack(">HBBI", offset - position, R_PPC_REL24, 0, address)
            position = offset
        stream += struct.pack(">HBBI", 0, R_DOLPHIN_END, 0, 0)
        data += bytes(-len(data) % 4)
        struct.pack_into(">2I", data, 0x28, len(data) + len(stream), size + 8)
        data += stream + table + struct.pack(">2I", 0, len(data))
        path = self.folder / f"patched_{original.path.stem}.rel"
        path.write_bytes(data)
        patched = Rel(path)
        patched.name = f"{original.name} (patched)"
        patched.base = self.next_base
        self.next_base += (len(data) + patched.bss_size + 0x100 + BASE_ALIGN - 1) & -BASE_ALIGN
        if self.next_base > LAST_ADDRESS:
            raise BuildError("the patched overlays don't fit the linked address range")
        self.overlays.append((original, patched))
        self.groups.append((original, patched, writes, inserts))


def patch_sets(main_dol: bytes, rels: list[Rel], folder: Path,
               patch_ini: Path = PATCH_INI) -> list[PatchSet]:
    import gecko_patches as gecko  # imports this file
    try:
        result = gecko.compile_codes(gecko.parse_ini(patch_ini.read_text(encoding="utf-8")),
                                     gecko.Dol(main_dol), [gecko.Overlay(r.path) for r in rels])
    except (gecko.PatchError, gecko.BuildError) as error:
        raise BuildError(str(error)) from error
    if len(result["codes"]) > 1:  # two codes could change the same chunk
        raise BuildError(f"{patch_ini.name}: only one Gecko code can be built in")
    folder.mkdir(parents=True, exist_ok=True)
    last = rels[-1]
    cursor = INSERT_ADDRESS
    base = (last.base + len(last.data) + last.bss_size + 0x100 + BASE_ALIGN - 1) & -BASE_ALIGN
    sets = []
    for code in result["codes"]:
        sets.append(PatchSet(code, main_dol, rels, folder, cursor, base))
        cursor, base = sets[-1].cursor, sets[-1].next_base
    return sets


def patch_lines(sets: list[PatchSet]) -> list[str]:
    lines = []
    ref = lambda rel: f"&overlay_{rel.base:08X}" if rel else "0"  # noqa: E731
    for i, patch_set in enumerate(sets):
        lines += [f"extern const StaticRecompOverlay overlay_{rel.base:08X};"
                  for rel in patch_set.all()]
        lines += [f"static const StaticRecompOverlay* const s_main_{i}[] = {{",
                  *(f"    {ref(rel)}," for rel in patch_set.main), "    0};"]
        groups = []
        for k, (original, patched, writes, inserts) in enumerate(patch_set.groups):
            name = f"{i}_{k}"
            lines += [f"static const StaticRecompPatchWrite s_writes_{name}[] = {{",
                      *(f"    {{{s}u, 0x{o:X}u, 0x{a:08X}u, 0x{v:08X}u, {b}u}},"
                        for s, o, a, v, b in writes), "};"]
            for rel, words, address, _, _ in inserts:
                lines.append(f"static const u32 s_words_{address:08X}[] = {{"
                             + ", ".join(f"0x{w:08X}u" for w in words) + "};")
            lines += [f"static const StaticRecompPatchInsert s_inserts_{name}[] = {{",
                      *(f"    {{{ref(rel)}, s_words_{address:08X}, {len(words)}u, "
                        f"0x{address:08X}u, {section}u, 0x{offset:X}u}},"
                        for rel, words, address, section, offset in inserts), "    {0}};"]
            groups.append(f"    {{{ref(original)}, {ref(patched)}, s_writes_{name}, "
                          f"{len(writes)}u, s_inserts_{name}, {len(inserts)}u}},")
        lines += [f"static const StaticRecompPatchGroup s_groups_{i}[] = {{", *groups, "    {0}};"]
    lines += ["static const StaticRecompPatchSet s_patch_sets[] = {",
              *(f'    {{"{s.name}", s_main_{i}, {len(s.main)}u, s_groups_{i}, {len(s.groups)}u}},'
                for i, s in enumerate(sets)), "    {0}};",
              f"static const StaticRecompPatchSets s_patch_set_table = {{s_patch_sets, {len(sets)}u}};"]
    return lines


def real_mode_rels(main_dol: bytes, folder: Path,
                   real_mode_code: dict = REAL_MODE_CODE) -> list[Rel]:
    """Wraps each piece of real-mode code in a REL: no section, code, patched value."""
    rels = []
    for index, (name, (address, size, sha1, patched, _)) in enumerate(real_mode_code.items()):
        code = read_dol(main_dol, address, size)
        if hashlib.sha1(code).hexdigest() != sha1:
            raise BuildError(f"{name}: main.dol differs from the supported version")
        relocs = [] if patched is None else [(patched, R_PPC_ADDR16_LO, 2, 0)]
        rel = wrap_code(folder / f"{name}.rel", code, relocs)
        rel.base = REAL_MODE_BASE + index * BASE_ALIGN
        rels.append(rel)
    return rels


def write_library(rels: list[Rel], real_mode: list[Rel], generated: Path,
                  sets: list[PatchSet], game_id: str = GAME_ID,
                  real_mode_code: dict = REAL_MODE_CODE) -> None:
    entries = [f"    {{&overlay_{rel.base:08X}, 0x{address:X}u, {value}u}},  // {rel.path.stem}"
               for rel in real_mode
               for address, value in real_mode_code[rel.path.stem][4]]
    export = [
        "#if defined(_WIN32)",
        "__declspec(dllexport)",
        "#else",
        '__attribute__((visibility("default")))',
        "#endif",
    ]
    lines = [
        "// Generated by build_overlays.py. Do not edit.",
        '#include "StaticRecompOverlayABI.h"',
        "",
        *(f"extern const StaticRecompOverlay overlay_{rel.base:08X};" for rel in rels),
        *(f"extern const StaticRecompOverlay overlay_{rel.base:08X};" for rel in real_mode),
        "static const StaticRecompOverlay* const s_overlays[] = {",
        *(f"    &overlay_{rel.base:08X},  // {rel.name}" for rel in rels),
        "};",
        "static const StaticRecompOverlayLibrary s_library = {",
        "    STATICRECOMP_OVERLAY_ABI_VERSION, GXRUNTIME_CPU_ABI_VERSION, (u32)sizeof(CPUState),",
        f'    "{game_id}", s_overlays, {len(rels)}u}};',
        "static const StaticRecompRealModeCode s_real_mode[] = {",
        *entries,
        "};",
        "static const StaticRecompRealModeTable s_real_mode_table = {",
        f"    s_real_mode, {len(entries)}u}};",
        *patch_lines(sets),
        "",
        *export,
        "const StaticRecompOverlayLibrary* staticrecomp_get_overlays(void)",
        "{",
        "  return &s_library;",
        "}",
        "",
        *export,
        "const StaticRecompRealModeTable* staticrecomp_get_real_mode_code(void)",
        "{",
        "  return &s_real_mode_table;",
        "}",
        "",
        *export,
        "const StaticRecompPatchSets* staticrecomp_get_patch_sets(void)",
        "{",
        "  return &s_patch_set_table;",
        "}",
        "",
    ]
    write_if_changed(generated / "overlays.c", "\n".join(lines))


def assign_bases(rels: list[Rel]) -> None:
    """Uses every file in the folder, so that a base doesn't depend on the selection."""
    cursor = FIRST_BASE
    for rel in rels:
        rel.base = cursor
        cursor += (len(rel.data) + rel.bss_size + 0x100 + BASE_ALIGN - 1) & ~(BASE_ALIGN - 1)
    if cursor > LAST_ADDRESS:
        raise BuildError("the overlays don't fit the linked address range")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("names", nargs="*", help="file names in files/dll of the game")
    parser.add_argument("--all", action="store_true")
    parser.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) - 2))
    parser.add_argument("--game-dir", type=Path, default=REPO_ROOT / "work" / "game",
                        help="extracted game (default: work/game)")
    parser.add_argument("--region", default=None,
                        help="region ID (GP7E01, GP7P01, GP7J01; default: auto from boot.bin)")
    parser.add_argument("--build-dir", type=Path, default=None,
                        help="output build folder (default: build/overlays)")
    args = parser.parse_args()
    suffix = ".exe" if os.name == "nt" else ""
    rel_dir = args.game_dir / "files" / "dll"
    dolrecomp = REPO_ROOT / "build" / "mg" / f"dolrecomp{suffix}"
    build_dir = args.build_dir or BUILD_DIR
    try:
        if bool(args.names) == args.all:
            raise BuildError("name at least one overlay, or use --all")
        if not dolrecomp.is_file():
            raise BuildError(f"{dolrecomp} is missing; run setup.py first")
        region = args.region or detect_region(args.game_dir)
        hook_list, patch_ini, real_mode_code = region_config(region)
        every = [Rel(p) for p in sorted(rel_dir.glob("*.rel"), key=lambda p: p.name.lower())]
        assign_bases(every)
        wanted = {name.lower() for name in args.names}
        rels = [rel for rel in every if args.all or rel.name.lower() in wanted]
        missing = wanted - {rel.name.lower() for rel in rels}
        if missing or not rels:
            raise BuildError(f"not found in {rel_dir}: {', '.join(sorted(missing)) or 'any .rel'}")

        generated = build_dir / "generated"
        generated.mkdir(parents=True, exist_ok=True)
        main_dol = (args.game_dir / "sys" / "main.dol").read_bytes()
        real_mode = real_mode_rels(main_dol, build_dir / "real_mode", real_mode_code)
        sets = patch_sets(main_dol, every, build_dir / "patched", patch_ini)
        # A part of a patch set would silently replace the whole Gecko code.
        built = {rel.name for rel in rels}
        sets = [s for s in sets if all(original.name in built for original, _ in s.overlays)]
        inline_rels = real_mode + [rel for patch_set in sets for rel in patch_set.main + patch_set.inserts]
        patched_rels = [patched for patch_set in sets for _, patched in patch_set.overlays]
        inline_set = set(inline_rels)
        extra = inline_rels + patched_rels
        keep = {rel.path.stem for rel in rels + extra}
        keep_packs = {f"pack_{rel.path.stem.lower()}.c" for rel in rels}
        for old in generated.iterdir():
            if old.is_dir() and old.name not in keep:
                shutil.rmtree(old)
            elif old.is_file() and old.name.startswith("pack_") and old.name.endswith(".c") and old.name not in keep_packs:
                old.unlink()
        with ThreadPoolExecutor(args.jobs) as pool:
            list(pool.map(lambda rel: recompile(rel, dolrecomp, generated, hook_list, build_dir,
                                                write_inline_table=(rel in inline_set)),
                          rels + extra))
        write_index_metadata(rels, sets, generated)
        write_library(rels, real_mode, generated, sets, region, real_mode_code)
        patched_by_orig = {orig: patched for s in sets for orig, patched in s.overlays}
        for rel in rels:
            pack_rels = [rel]
            if rel in patched_by_orig:
                pack_rels.append(patched_by_orig[rel])
            write_pack(pack_rels, generated, generated / f"pack_{rel.path.stem.lower()}.c", region)
    except (BuildError, OSError, struct.error) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1

    native = build_dir / "native"
    setup.run_in_build_env([
        ["cmake", "-G", "Ninja", "-S", str(REPO_ROOT / "tools" / "overlays"), "-B", str(native),
         "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_C_COMPILER=clang",
         "-DCMAKE_NINJA_FORCE_RESPONSE_FILE=1", f"-DGAME_ID={region}",
         f"-DGENERATED_DIR={generated.as_posix()}", f"-DDOLPHIN_DIR={DOLPHIN_DIR.as_posix()}"],
        ["cmake", "--build", str(native), "-j", str(args.jobs)],
    ])
    library = next(p for p in native.iterdir()
                   if p.stem == f"g{region}_overlays_index" and p.suffix in (".dll", ".so", ".dylib"))
    # Input-only stamp for netplay and save-state headers.
    game_list = f"main.dol {hashlib.sha1(main_dol).hexdigest()}\n" + "".join(
        f"{r.name} {hashlib.sha1(r.data).hexdigest()}\n" for r in every)
    game_sha = hashlib.sha1(game_list.encode("ascii")).hexdigest()
    hooks_sha = hashlib.sha1(hook_list.read_bytes().replace(b"\r", b"")).hexdigest() if hook_list.is_file() else "none"
    patches_sha = hashlib.sha1(patch_ini.read_bytes().replace(b"\r", b"")).hexdigest() if patch_ini.is_file() else "none"
    stamp = f"mp7-overlays-dev-v3 region={region} hooks={hooks_sha} patches={patches_sha} game={game_sha}\n"
    (native / f"g{region}_overlays_index.version").write_text(stamp, encoding="ascii", newline="\n")
    packs_dir = native / f"g{region}_packs"
    pack_count = len([p for p in packs_dir.iterdir() if p.suffix in (".dll", ".so", ".dylib")]) if packs_dir.is_dir() else 0
    print(f"{library}: {len(rels)} overlay(s), {library.stat().st_size / 1e6:.1f} MB index, {pack_count} pack(s)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
