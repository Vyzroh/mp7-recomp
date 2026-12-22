#!/usr/bin/env python3
"""Turn the Gecko codes in an INI into a static patch description (JSON).

The recompiler can apply the result to main.dol and the overlays (REL files)
before recompiling, so that no code handler has to run while playing. Only the
code types that GP7E01.ini uses are supported; anything else is an error.

Every effect gets one class:
    static_write   a word in main.dol that can be patched once
    inserted_code  instructions to run in place of one main.dol instruction
    dynamic        can't be applied to main.dol or an overlay as it is
    overlay        a word or inserted code in an overlay, with the REL it targets

Overlays have no fixed address in the file. Their load address is worked out
from the codes' own guards: it's the one where every guard matches some REL.

The output holds single original words from the game, so keep it out of Git.

--table writes a short list of the resolved patches for MP7RecompPrepare, which
builds the overlays on the player's PC. It holds no words from the game: only
places, new values and the hashes of the files. Run it after every change of the
codes; tests/test_prepare_overlays.py checks that it is up to date.

Usage:
    python tools/gecko_patches.py                       writes build/gecko_patches.json
    python tools/gecko_patches.py codes.ini -o out.json
    python tools/gecko_patches.py --table config/overlay_patches.txt
"""
from __future__ import annotations

import argparse
import collections
import hashlib
import json
import re
import struct
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "tools"))
from build_overlays import (R_DOLPHIN_END, R_DOLPHIN_NOP, R_DOLPHIN_SECTION,  # noqa: E402
                            R_PPC_REL24, BuildError, Rel)

FORMAT_VERSION = 1
MEM1_END = 0x81800000
BLR = 0x4E800020
BCTRL = 0x4E800421
CODE_LINE = re.compile(r"([0-9A-Fa-f]{8})\s+([0-9A-Fa-f]{8})\s*(?:[#*].*)?$")
STORES = {36, 37, 38, 39, 44, 45, 47, 52, 53, 54, 55}


class PatchError(Exception):
    pass


def hex32(value: int) -> str:
    return f"0x{value:08X}"


def signed16(word: int) -> int:
    return ((word & 0xFFFF) ^ 0x8000) - 0x8000


class Dol:
    def __init__(self, data: bytes):
        self.data = data
        header = struct.unpack_from(">57I", data, 0)
        self.sections = [(i, header[i], header[18 + i], header[36 + i])
                         for i in range(18) if header[36 + i]]
        self.end = max([a + s for _, _, a, s in self.sections] + [header[54] + header[55]])
        self.start = min(a for _, _, a, _ in self.sections)

    def find(self, address: int) -> tuple[dict, int] | None:
        """(section description, original word), or None outside every section."""
        for index, offset, start, size in self.sections:
            if start <= address and address + 4 <= start + size:
                word, = struct.unpack_from(">I", self.data, offset + address - start)
                return {"index": index, "type": "text" if index < 7 else "data",
                        "offset": hex32(address - start)}, word
        return None

    def code(self):
        for index, offset, start, size in self.sections:
            if index < 7:
                for i, (word,) in enumerate(struct.iter_unpack(
                        ">I", self.data[offset:offset + (size & ~3)])):
                    yield start + i * 4, word

    def find_stores(self, address: int) -> list[int]:
        """Instructions that store to the word at address through r2, r13 or a nearby lis.

        Stores through other pointers aren't seen.
        """
        small_data, high, found = {}, {}, []
        instructions = list(self.code())
        for pc, word in instructions:  # lis+ori of r2/r13 in the startup code
            opcode, target, source = word >> 26, word >> 21 & 31, word >> 16 & 31
            if opcode == 15 and source == 0 and target in (2, 13):
                high[target] = (word & 0xFFFF) << 16
            elif opcode == 24 and target == source and source in high:
                small_data.setdefault(source, high[source] | word & 0xFFFF)
        recent: dict[int, tuple[int, int]] = {}
        for pc, word in instructions:
            opcode, target, source = word >> 26, word >> 21 & 31, word >> 16 & 31
            if opcode == 15 and source == 0:
                recent[target] = (pc, (word & 0xFFFF) << 16)
            elif opcode in STORES:
                base = small_data.get(source)
                if base is None and source in recent and pc - recent[source][0] <= 0x40:
                    base = recent[source][1]
                # A doubleword store can start four bytes earlier.
                if base is not None and address - 7 <= base + signed16(word) < address + 4:
                    found.append(pc)
        return found


class Overlay:
    """A REL with the lookups needed here, for every section and not only the code."""

    def __init__(self, path: Path):
        self.rel = Rel(path)
        self.name, self.data = self.rel.name, self.rel.data
        self.sha1 = hashlib.sha1(self.data).hexdigest()
        self.relocs: dict[int, tuple[int, int, int, int]] = {}
        imports, size = struct.unpack_from(">2I", self.data, 0x28)
        for entry in range(imports, imports + size, 8):
            module, cursor = struct.unpack_from(">2I", self.data, entry)
            position = 0
            while True:
                delta, kind, section, addend = struct.unpack_from(">HBBI", self.data, cursor)
                cursor += 8
                if kind == R_DOLPHIN_END:
                    break
                if kind == R_DOLPHIN_SECTION:
                    position = self.rel.sections[section][0] & ~1
                    continue
                position += delta
                if kind not in (0, R_DOLPHIN_NOP):
                    self.relocs[position & ~3] = (kind, module, section, addend)

    def section_at(self, offset: int) -> tuple[int, int] | None:
        for index, (start, size) in enumerate(self.rel.sections):
            start &= ~1
            if start and start <= offset and offset + 4 <= start + size:
                return index, offset - start
        return None

    def word(self, offset: int) -> int:
        return struct.unpack_from(">I", self.data, offset)[0]

    def matches(self, offset: int, value: int) -> bool:
        """Relocated words change when the overlay is linked, so they never match."""
        return (self.section_at(offset) is not None and offset not in self.relocs
                and self.word(offset) == value)

    def find_word(self, value: int) -> list[int]:
        needle, offsets, at = struct.pack(">I", value), [], -1
        while (at := self.data.find(needle, at + 1)) >= 0:
            if at % 4 == 0 and self.matches(at, value):
                offsets.append(at)
        return offsets


def parse_ini(text: str) -> list[dict]:
    codes, enabled, disabled, section = [], set(), set(), ""
    for number, raw in enumerate(text.splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith("["):
            section = line.strip("[]").lower()
            continue
        if section in ("gecko_enabled", "gecko_disabled") and line.startswith("$"):
            name = line[1:].split("[")[0].strip()
            (enabled if section == "gecko_enabled" else disabled).add(name)
        elif section == "gecko":
            if line.startswith("$"):
                codes.append({"name": line[1:].split("[")[0].strip(), "line": number, "words": []})
            elif line.startswith("*"):
                continue
            elif (match := CODE_LINE.match(line)) and codes:
                codes[-1]["words"].append((number, int(match[1], 16), int(match[2], 16)))
            else:
                raise PatchError(f"line {number}: not a Gecko code line: {line!r}")
    for code in codes:
        code["enabled"] = code["name"] in enabled and code["name"] not in disabled
    return codes


def decode(code: dict) -> list[dict]:
    """The code's writes, branches and inserts, each with the guard it runs under."""
    effects, guard, lines = [], None, code["words"]
    position = 0
    while position < len(lines):
        number, first, second = lines[position]
        position += 1
        kind, address = first >> 24 & 0xFE, 0x80000000 | first & 0x01FFFFFF

        def fail(why: str) -> PatchError:
            return PatchError(f"line {number}: code \"{code['name']}\": {why}: "
                              f"{first:08X} {second:08X}")

        effect = {"line": number, "address": address, "guard": guard}
        if kind == 0xE2:
            # Ends one condition and sets the base address back to 0x80000000.
            if (first, second) != (0xE2000001, 0x80008000):
                raise fail("unsupported form of the E2 terminator")
            if guard is None:
                raise fail("E2 terminator without an open condition")
            guard = None
            continue
        if kind not in (0x04, 0x20, 0xC2, 0xC6):
            raise fail(f"unsupported Gecko code type {kind:02X}")
        if address & 3 or address >= MEM1_END:
            raise fail("unsupported address (must be word-aligned and in main memory)")
        if kind == 0x20:
            if guard is not None:
                raise fail("unsupported nested condition")
            guard = {"line": number, "address": address, "value": second}
            continue
        if kind == 0x04:
            effect |= {"kind": "write", "value": second}
        elif kind == 0xC6:
            effect |= {"kind": "branch", "destination": second}
        else:
            rows = lines[position:position + second]
            if second == 0 or len(rows) != second:
                raise fail("C2 code is empty or longer than the code that holds it")
            position += second
            body = [word for _, a, b in rows for word in (a, b)]
            if body.pop() != 0:  # the handler puts the branch back here
                raise fail("C2 code doesn't end in a zero word")
            effect |= {"kind": "insert", "words": body}
            check_branches(body, fail)
        effects.append(effect)
    return effects


def check_branches(body: list[int], fail) -> None:
    for index, word in enumerate(body):
        opcode = word >> 26
        if opcode not in (16, 18):
            continue
        mask, sign = (0xFFFC, 0x8000) if opcode == 16 else (0x3FFFFFC, 0x2000000)
        target = index + (((word & mask) ^ sign) - sign) // 4
        if word & 2 or not 0 <= target <= len(body):
            raise fail(f"unsupported branch out of the inserted code at word {index}")


def absolute_addresses(body: list[int]) -> list[dict]:
    """Main memory addresses that the code builds with lis followed by ori or addi."""
    high, found = {}, []
    for index, word in enumerate(body):
        opcode, a, b = word >> 26, word >> 21 & 31, word >> 16 & 31
        if opcode == 15 and b == 0:
            high[a] = index, (word & 0xFFFF) << 16
            continue
        if opcode == 24 and a == b and a in high:
            first, value = high[a][0], high[a][1] | word & 0xFFFF
        elif opcode == 14 and a == b and a in high:
            first, value = high[a][0], high[a][1] + signed16(word) & 0xFFFFFFFF
        else:
            continue
        if 0x80000000 <= value < MEM1_END:
            found.append({"address": value, "words": [first, index]})
    return found


def result_register(word: int) -> tuple[str, int] | None:
    """The register an instruction sets, for the few kinds the codes replace."""
    opcode, target = word >> 26, word >> 21 & 31
    if opcode in (48, 50, 59) or opcode == 63 and word >> 1 & 0x3FF not in (0, 32):
        return "f", target
    return ("r", target) if opcode in (14, 15, 32, 34, 40, 42) and word != 0x60000000 else None


def is_float_constant(word: int) -> bool:
    return word == 0 or 0x35800000 <= word & 0x7FFFFFFF <= 0x4B000000


def replacement_evidence(effect: dict, original: int, in_code: bool) -> str | None:
    """Why a patch plausibly belongs at this word, or None if nothing supports it."""
    if effect["kind"] == "insert" and in_code:
        if original in effect["words"]:
            return "the inserted code repeats the original instruction"
        results = [r for r in map(result_register, effect["words"]) if r]
        if results and results[-1] == result_register(original):
            return "the inserted code sets the same register as the original instruction"
    elif effect["kind"] == "write":
        if not in_code and is_float_constant(original) and is_float_constant(effect["value"]):
            return "both words are float constants"
        if in_code and result_register(original) and \
                result_register(original) == result_register(effect["value"]):
            return "both instructions set the same register"
    return None


def find_base(groups: dict[tuple[int, int], list[dict]],
              overlays: list[Overlay]) -> tuple[int | None, dict]:
    """The overlay load address that satisfies the most guards."""
    votes: dict[int, set] = collections.defaultdict(set)
    for guard, effects in groups.items():
        for overlay in overlays:
            for offset in overlay.find_word(guard[1]):
                base = guard[0] - offset
                if all(overlay.section_at(e["address"] - base) for e in effects):
                    votes[base].add(guard)
    ranking = sorted(((len(g), b) for b, g in votes.items()), reverse=True)
    if not ranking:
        return None, {"address": None, "guards": len(groups), "guards_matched": 0}
    best, base = ranking[0]
    runner_up = ranking[1][0] if len(ranking) > 1 else 0
    info = {"address": hex32(base) if best > runner_up else None, "guards": len(groups),
            "guards_matched": best, "next_best_guards_matched": runner_up}
    return (base if best > runner_up else None), info


def overlay_word(overlay: Overlay, base: int, address: int) -> dict:
    offset = address - base
    section, section_offset = overlay.section_at(offset)
    relocation = overlay.relocs.get(offset)
    return {"rel": overlay.name, "sha1": overlay.sha1, "section": section,
            "section_offset": hex32(section_offset), "file_offset": hex32(offset),
            "original": hex32(overlay.word(offset)),
            # OSLink would write over the patched word, so the entry must be dropped.
            "relocation_to_drop": None if relocation is None else relocation[0]}


def match_group(guard: tuple[int, int], effects: list[dict], base: int | None, info: dict,
                overlays: list[Overlay]) -> dict:
    """Finds the REL that a guarded group of patches is meant for."""
    if base is None:
        return {"confidence": "none", "target": None,
                "reason": "no load address fits the guards better than all others"}
    consistent, others = [], []
    for overlay in overlays:
        if not overlay.matches(guard[0] - base, guard[1]):
            continue
        evidence = []
        for effect in effects:
            place = overlay.section_at(effect["address"] - base)
            evidence.append(place and replacement_evidence(
                effect, overlay.word(effect["address"] - base), place[0] == overlay.rel.text))
        (consistent if all(evidence) else others).append((overlay, evidence))
    # How many RELs would hold the guard word at this address by accident.
    chance = sum(4 * len(o.find_word(guard[1])) / len(o.data) for o in overlays)
    result = {"target": None, "other_rels_passing_guard": [o.name for o, _ in others],
              "expected_accidental_matches": round(chance, 4)}
    if len(consistent) != 1:
        names = ", ".join(o.name for o, _ in consistent)
        return result | {"confidence": "none",
                         "reason": f"several RELs fit: {names}" if names else "no REL fits"}
    overlay, evidence = consistent[0]
    agreed = info["guards_matched"] == info["guards"] > 1
    return result | {"confidence": "high" if agreed else "medium", "target": overlay,
                     "evidence": evidence}


def find_caller(overlays: list[Overlay], base: int | None, dol: Dol, address: int,
                hook: int) -> dict | None:
    """The overlay call to the hooked main.dol function that returns to address."""
    if base is None:
        return None
    found = []
    for overlay in overlays:
        kind, module, _, target = overlay.relocs.get(address - 4 - base, (0, 1, 0, 0))
        if kind != R_PPC_REL24 or module != 0 or not target <= hook or hook - target > 0x4000:
            continue
        words = [dol.find(a) for a in range(target, hook, 4)]
        if all(word is not None and word[1] != BLR for word in words):
            section, offset = overlay.section_at(address - 4 - base)
            found.append({"rel": overlay.name, "sha1": overlay.sha1, "section": section,
                          "section_offset": hex32(offset + 4), "called_function": hex32(target)})
    return found[0] if len(found) == 1 else None


def describe_insert(effect: dict, dol: Dol, base: int | None, overlays: list[Overlay]) -> dict:
    addresses = []
    for item in absolute_addresses(effect["words"]):
        address = item["address"]
        entry = {"address": hex32(address), "words": item["words"]}
        if dol.find(address):
            entry["in"] = "main.dol"
        else:
            # Only right while the overlay is loaded at the address the code assumes.
            entry["in"] = "overlay"
            entry["return_address_in"] = find_caller(overlays, base, dol, address,
                                                     effect["address"])
        addresses.append(entry)
    return {"hook": hex32(effect["address"]), "instructions": [hex32(w) for w in effect["words"]],
            "return_address": hex32(effect["address"] + 4), "absolute_addresses": addresses,
            # The call leaves a return address inside the inserted code in LR.
            "calls_out": BCTRL in effect["words"]}


def compile_codes(codes: list[dict], dol: Dol, overlays: list[Overlay]) -> dict:
    decoded = [(code, decode(code)) for code in codes]

    def in_heap(address: int) -> bool:
        return dol.end <= address < MEM1_END

    groups: dict[tuple[int, int], list[dict]] = {}
    for _, effects in decoded:
        for effect in effects:
            guard = effect["guard"]
            if guard and in_heap(guard["address"]) and in_heap(effect["address"]):
                groups.setdefault((guard["address"], guard["value"]), []).append(effect)
    base, info = find_base(groups, overlays)
    matches = {g: match_group(g, e, base, info, overlays) for g, e in groups.items()}

    output, taken = [], {}
    for code, effects in decoded:
        results = []
        for effect in effects:
            address, guard, kind = effect["address"], effect["guard"], effect["kind"]
            result = {"class": "dynamic", "kind": kind, "line": effect["line"],
                      "address": hex32(address)}
            if guard:
                result["guard"] = {"address": hex32(guard["address"]),
                                   "value": hex32(guard["value"])}
            if kind == "insert":
                result |= describe_insert(effect, dol, base, overlays)
            elif kind == "write":
                result["value"] = hex32(effect["value"])
            else:
                result["destination"] = hex32(effect["destination"])
            place = dol.find(address)
            if place:
                result |= {"file": "main.dol", "section": place[0], "original": hex32(place[1])}

            where = None
            if kind == "branch" and effect["destination"] < dol.start:
                result["reason"] = "branches into low memory, where only a code handler can be"
                result["drop_when_static"] = True
            elif kind == "branch":
                raise PatchError(f"line {effect['line']}: unsupported C6 branch to "
                                 f"{effect['destination']:08X}, which isn't a code handler")
            elif in_heap(address):
                result["class"] = "overlay"
                if guard and in_heap(guard["address"]):
                    match = dict(matches[guard["address"], guard["value"]])
                    target = match.pop("target")
                    evidence = match.pop("evidence", None)
                    if target:
                        result["target"] = overlay_word(target, base, address)
                        result["evidence"] = evidence[
                            groups[guard["address"], guard["value"]].index(effect)]
                        where = target.name, address
                    else:
                        result["target"] = None
                    result["match"] = match
                else:
                    result |= {"target": None, "match": {
                        "confidence": "none", "reason": "no guard on an overlay word"}}
            elif guard:
                result["reason"] = "depends on a condition checked every frame"
            elif not place:
                result["reason"] = "the address is in no section of main.dol"
            elif kind == "insert":
                if place[0]["type"] != "text":
                    raise PatchError(f"line {effect['line']}: code inserted outside the code "
                                     f"sections of main.dol")
                result["class"], where = "inserted_code", ("main.dol", address)
            else:
                stores = dol.find_stores(address) if place[0]["type"] == "data" else []
                if stores:
                    result["reason"] = "the game writes this word itself, for example at " \
                                       f"{hex32(stores[0])}, and the code overrides it every frame"
                else:
                    result["class"], where = "static_write", ("main.dol", address)
            if where and taken.setdefault(where, effect["line"]) != effect["line"]:
                raise PatchError(f"line {effect['line']}: unsupported second patch of "
                                 f"{hex32(address)}, first patched in line {taken[where]}")
            results.append(result)
        output.append({"name": code["name"], "line": code["line"],
                       "enabled_by_default": code["enabled"], "effects": results})
    return {"format_version": FORMAT_VERSION,
            "main_dol_sha1": hashlib.sha1(dol.data).hexdigest(),
            "overlay_base": info, "codes": output}


def codes_sha1(codes: list[dict]) -> str:
    """Changes with every code, but not with comments or other settings in the INI."""
    text = "".join(f"${code['name']}\n" + "".join(f"{a:08X} {b:08X}\n" for _, a, b in code["words"])
                   for code in codes)
    return hashlib.sha1(text.encode("utf-8")).hexdigest()


def patch_table(codes: list[dict], result: dict) -> str:
    """The resolved patches as text, without original words. Read by tools/mp7_overlays.cpp."""
    if len(result["codes"]) > 1:  # two codes could change the same chunk
        raise PatchError("only one Gecko code can be built in")
    lines = ["# Generated by tools/gecko_patches.py --table. Do not edit.",
             "# write: section, offset, new value. insert: section, offset, inserted words.",
             "# In main.dol the section is 0 and the offset is an address. Numbers are hexadecimal.",
             "format 1", f"codes {codes_sha1(codes)}"]
    for code in result["codes"]:
        files: dict[tuple[str, str], list[str]] = {("main.dol", result["main_dol_sha1"]): []}
        for effect in code["effects"]:
            if effect["class"] == "dynamic":
                if not effect.get("drop_when_static"):
                    raise PatchError(f"line {effect['line']}: can't be static")
                continue
            file, section, offset = ("main.dol", result["main_dol_sha1"]), 0, effect["address"]
            if effect["class"] == "overlay":
                target = effect["target"]
                if target is None:
                    raise PatchError(f"line {effect['line']}: no overlay found for this patch")
                file = target["rel"], target["sha1"]
                section, offset = target["section"], target["section_offset"]
            words = effect["instructions"] if effect["kind"] == "insert" else [effect["value"]]
            files.setdefault(file, []).append(
                " ".join([effect["kind"], f"{section:X}", offset[2:], *(w[2:] for w in words)]))
        lines.append(f"code {code['name']}")
        for (name, sha1), patches in files.items():
            lines += [f"file {sha1} {name}", *patches]
    return "\n".join(lines) + "\n"


def print_summary(result: dict) -> None:
    info = result["overlay_base"]
    print(f"overlay load address: {info['address']} "
          f"({info['guards_matched']} of {info['guards']} guards)")
    for code in result["codes"]:
        print(f"\n{code['name']} ({'on' if code['enabled_by_default'] else 'off'} by default)")
        for effect in code["effects"]:
            place = ""
            if effect["class"] == "overlay":
                target, match = effect["target"], effect["match"]
                place = f"{target['rel']} section {target['section']}+{target['section_offset']} " \
                        f"was {target['original']}" if target else match["reason"]
                place += f" [{match['confidence']}]"
                if match.get("other_rels_passing_guard"):
                    place += " guard also matches " + ", ".join(match["other_rels_passing_guard"])
            elif "original" in effect:
                section = effect["section"]
                place = f"main.dol {section['type']} section {section['index']}" \
                        f"+{section['offset']} was {effect['original']}"
            change = effect.get("value") or effect.get("destination") or \
                f"{len(effect['instructions'])} instructions"
            print(f"  line {effect['line']:3} {effect['class']:13} {effect['kind']:6} "
                  f"{effect['address']} {change:15} {place}")
            if "reason" in effect:
                print(f"           {effect['reason']}")


def region_paths(region: str) -> tuple[Path, Path, Path, Path]:
    """Default (ini, dol, rels, table) paths for a region ID."""
    ini = REPO_ROOT / "config" / "GameSettings" / f"{region}.ini"
    if region == "GP7E01":
        game = REPO_ROOT / "work" / "game"
        table = REPO_ROOT / "config" / "overlay_patches.txt"
    else:
        game = REPO_ROOT / "work" / "regions" / region
        table = REPO_ROOT / "config" / "regions" / f"{region}_overlay_patches.txt"
    return ini, game / "sys" / "main.dol", game / "files" / "dll", table


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("ini", nargs="?", type=Path, default=None)
    parser.add_argument("--region", default="GP7E01",
                        help="region ID (GP7E01, GP7P01, GP7J01; sets default ini/dol/rels/table)")
    parser.add_argument("--dol", type=Path, default=None)
    parser.add_argument("--rels", type=Path, default=None)
    parser.add_argument("-o", "--output", type=Path,
                        default=REPO_ROOT / "build" / "gecko_patches.json")
    parser.add_argument("--table", type=Path, nargs="?", const=Path(),
                        help="write the list for MP7RecompPrepare instead (default path for --region if omitted)")
    args = parser.parse_args()
    default_ini, default_dol, default_rels, default_table = region_paths(args.region)
    ini_path = args.ini or default_ini
    dol_path = args.dol or default_dol
    rels_path = args.rels or default_rels
    table_path = default_table if args.table == Path() else args.table
    try:
        codes = parse_ini(ini_path.read_text(encoding="utf-8"))
        paths = sorted(rels_path.glob("*.rel"), key=lambda p: p.name.lower())
        if not paths:
            raise PatchError(f"no .rel files in {rels_path}")
        result = compile_codes(codes, Dol(dol_path.read_bytes()), [Overlay(p) for p in paths])
        if table_path:
            table_path.write_text(patch_table(codes, result), encoding="ascii", newline="\n")
            print(f"wrote {table_path}")
            return 0
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(result, indent=2) + "\n", encoding="ascii", newline="\n")
    except (PatchError, BuildError, OSError, UnicodeDecodeError, struct.error) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    print_summary(result)
    print(f"\nwrote {args.output}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
