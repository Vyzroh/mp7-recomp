"""Run with: python -m unittest discover -s tests

Uses small made-up files. The last test class needs the extracted game and is
skipped without it.
"""
import struct
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "tools"))
import gecko_patches as gp  # noqa: E402

NOP, BLR = 0x60000000, 0x4E800020
TEXT, DATA = 0x80003100, 0x80004000
BASE = 0x80100020


def make_dol(text: dict[int, int], data: dict[int, int]) -> gp.Dol:
    def section(start, words, fill):
        return b"".join(struct.pack(">I", words.get(start + i, fill)) for i in range(0, 0x80, 4))
    header = [0] * 57
    header[0], header[18], header[36] = 0x100, TEXT, 0x80
    header[7], header[25], header[43] = 0x180, DATA, 0x80
    header[54], header[55], header[56] = 0x80005000, 0x100, TEXT
    blob = struct.pack(">57I", *header).ljust(0x100, b"\0")
    return gp.Dol(blob + section(TEXT, text, NOP) + section(DATA, data, 0))


def make_rel(folder: Path, name: str, text: dict[int, int], rodata: dict[int, int],
             relocs: list[tuple[int, int, int, int]] = ()) -> gp.Overlay:
    """relocs: (text offset, type, section, addend), all against main.dol."""
    text_at, rodata_at, size = 0x60, 0x160, 0x100
    imports = rodata_at + size
    stream, position = struct.pack(">HBBI", 0, gp.R_DOLPHIN_SECTION, 1, 0), 0
    for offset, kind, section, addend in relocs:
        stream += struct.pack(">HBBI", offset - position, kind, section, addend)
        position = offset
    stream += struct.pack(">HBBI", 0, gp.R_DOLPHIN_END, 0, 0)
    header = bytearray(0x60)
    struct.pack_into(">I", header, 0, 1)
    struct.pack_into(">2I", header, 0x0C, 3, 0x48)
    struct.pack_into(">2I", header, 0x28, imports, 8)
    struct.pack_into(">6I", header, 0x48, 0, 0, text_at | 1, size, rodata_at, size)
    body = b"".join(struct.pack(">I", words.get(i, fill))
                    for words, fill in ((text, NOP), (rodata, 0)) for i in range(0, size, 4))
    path = folder / name
    path.write_bytes(bytes(header) + body + struct.pack(">2I", 0, imports + 8) + stream)
    return gp.Overlay(path)


def compile_text(lines: str, dol: gp.Dol, overlays=()) -> dict:
    return gp.compile_codes(gp.parse_ini(f"[Gecko]\n$Test\n{lines}"), dol, list(overlays))


class ParseTest(unittest.TestCase):
    def test_names_and_enabled_codes(self):
        codes = gp.parse_ini("[Core]\nCPUThread = True\n[Gecko]\n# comment\n$A [someone]\n"
                             "*note\n04003100 60000000\n$B\n04003104 60000000\n"
                             "[Gecko_Enabled]\n$A\n")
        self.assertEqual([(c["name"], c["enabled"]) for c in codes], [("A", True), ("B", False)])

    def test_rejects_junk(self):
        with self.assertRaisesRegex(gp.PatchError, "line 3"):
            gp.parse_ini("[Gecko]\n$A\n0400310 60000000\n")


class DecodeTest(unittest.TestCase):
    def reject(self, lines: str, message: str):
        with self.assertRaisesRegex(gp.PatchError, message):
            gp.decode(gp.parse_ini(f"[Gecko]\n$Test\n{lines}")[0])

    def test_unsupported_types(self):
        for line, kind in (("00003100 00000001", "00"), ("02003100 00000001", "02"),
                           ("06003100 00000004", "06"), ("28003100 00000001", "28"),
                           ("48000000 80003100", "48"), ("C0000000 00000001", "C0"),
                           ("14003100 00000001", "14"), ("F0000000 00000000", "F0")):
            self.reject(line, f"line 3: code \"Test\": unsupported Gecko code type {kind}")

    def test_unsupported_forms(self):
        self.reject("E0000000 80008000", "code type E0")
        self.reject("E2000001 80008000", "without an open condition")
        self.reject("20100000 00000001\nE2100001 80008000", "form of the E2")
        self.reject("20100000 00000001\n20100004 00000001", "nested")
        self.reject("20100001 00000001", "address")
        self.reject("C2003100 00000002\n60000000 00000000", "longer")
        self.reject("C2003100 00000001\n60000000 60000000", "zero word")
        self.reject("C2003100 00000001\n48000100 00000000", "branch out")

    def test_guard_ends_at_terminator(self):
        effects = gp.decode(gp.parse_ini("[Gecko]\n$T\n20100000 00000001\n04100004 00000002\n"
                                         "E2000001 80008000\n04003100 00000003\n")[0])
        self.assertEqual(effects[0]["guard"]["address"], 0x80100000)
        self.assertIsNone(effects[1]["guard"])


class MainDolTest(unittest.TestCase):
    def test_write_and_insert(self):
        dol = make_dol({TEXT + 8: 0xC03F0014}, {DATA: 0x44200000})
        result = compile_text("04003104 38600001\nC2003108 00000002\nC03F0014 60000000\n"
                              "60000000 00000000\n04004000 44555555\n", dol)
        write, insert, data = result["codes"][0]["effects"]
        self.assertEqual((write["class"], write["original"], write["value"]),
                         ("static_write", "0x60000000", "0x38600001"))
        self.assertEqual(insert["class"], "inserted_code")
        self.assertEqual((insert["hook"], insert["return_address"], insert["original"]),
                         ("0x80003108", "0x8000310C", "0xC03F0014"))
        self.assertEqual(len(insert["instructions"]), 3)
        self.assertEqual((data["class"], data["section"]["type"]), ("static_write", "data"))

    def test_data_the_game_writes_is_dynamic(self):
        # lis r2,0x8000; ori r2,r2,0x4000; stfs f1,0x10(r2)
        dol = make_dol({TEXT: 0x3C408000, TEXT + 4: 0x60424000, TEXT + 0x20: 0xD0220010}, {})
        result = compile_text("04004010 44555555\n04004018 44555555\n", dol)
        self.assertEqual([e["class"] for e in result["codes"][0]["effects"]],
                         ["dynamic", "static_write"])

    def test_handler_branch_and_main_dol_guard_are_dynamic(self):
        result = compile_text("200018A8 9421FF58\nC6003110 800018A8\nE2000001 80008000\n"
                              "20003100 60000000\n04003104 38600001\nE2000001 80008000\n",
                              make_dol({}, {}))
        branch, write = result["codes"][0]["effects"]
        self.assertTrue(branch["drop_when_static"])
        self.assertEqual((branch["class"], write["class"]), ("dynamic", "dynamic"))
        self.assertIn("condition", write["reason"])

    def test_two_patches_of_one_word(self):
        with self.assertRaisesRegex(gp.PatchError, "second patch"):
            compile_text("04003104 38600001\n04003104 38600002\n", make_dol({}, {}))


class OverlayTest(unittest.TestCase):
    """The text starts at file offset 0x60 and the read-only data at 0x160."""

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        self.lines = (f"20{(BASE + 0x80) & 0xFFFFFF:06X} 38040040\n"
                      f"C2{(BASE + 0x90) & 0xFFFFFF:06X} 00000002\n"
                      "C3FF0004 EFE207F2\nEFE2F82A 00000000\nE2000001 80008000\n"
                      f"20{(BASE + 0xA0) & 0xFFFFFF:06X} 3800FFFF\n"
                      f"04{(BASE + 0x164) & 0xFFFFFF:06X} C1955555\nE2000001 80008000\n")

    def test_finds_base_rel_and_relocation(self):
        a = make_rel(self.folder, "a.rel", {0x20: 0x38040040, 0x30: 0xC3FF0004, 0x70: 0x3800FFFF},
                     {}, [(0x32, 4, 0, DATA)])
        b = make_rel(self.folder, "b.rel", {0x40: 0x3800FFFF}, {4: 0x42680000})
        # Passes the first guard, but the hooked word has nothing to do with the code.
        c = make_rel(self.folder, "c.rel", {0x20: 0x38040040, 0x30: 0xDBC10060}, {})
        result = compile_text(self.lines, make_dol({}, {}), [a, b, c])
        self.assertEqual(result["overlay_base"]["address"], gp.hex32(BASE))
        insert, write = result["codes"][0]["effects"]
        self.assertEqual((insert["class"], insert["target"]["rel"], insert["target"]["section"],
                          insert["target"]["section_offset"]), ("overlay", "a.rel", 1, "0x00000030"))
        self.assertEqual(insert["target"]["relocation_to_drop"], 4)
        self.assertEqual(insert["match"]["other_rels_passing_guard"], ["c.rel"])
        self.assertEqual((write["target"]["rel"], write["target"]["section"],
                          write["target"]["section_offset"]), ("b.rel", 2, "0x00000004"))
        self.assertIsNone(write["target"]["relocation_to_drop"])
        self.assertEqual({e["match"]["confidence"] for e in (insert, write)}, {"high"})

    def test_two_equal_rels_are_not_guessed(self):
        words = {0x20: 0x38040040, 0x30: 0xC3FF0004}
        rels = [make_rel(self.folder, n, words, {}) for n in ("a.rel", "b.rel")]
        rels.append(make_rel(self.folder, "c.rel", {0x40: 0x3800FFFF}, {4: 0x42680000}))
        insert = compile_text(self.lines, make_dol({}, {}), rels)["codes"][0]["effects"][0]
        self.assertIsNone(insert["target"])
        self.assertIn("several RELs fit: a.rel, b.rel", insert["match"]["reason"])

    def test_unguarded_or_unknown_overlay_write(self):
        result = compile_text("04100100 60000000\n", make_dol({}, {}))
        effect = result["codes"][0]["effects"][0]
        self.assertEqual((effect["class"], effect["target"]), ("overlay", None))

    def test_relocated_guard_word_does_not_match(self):
        rel = make_rel(self.folder, "a.rel", {0x20: 0x38040040}, {}, [(0x22, 4, 0, DATA)])
        self.assertEqual(rel.find_word(0x38040040), [])


DOL_PATH = REPO_ROOT / "work" / "game" / "sys" / "main.dol"
REL_DIR = REPO_ROOT / "work" / "game" / "files" / "dll"


@unittest.skipUnless(DOL_PATH.is_file() and REL_DIR.is_dir(), "needs the extracted game")
class RealGameTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        ini = REPO_ROOT / "config" / "GameSettings" / "GP7E01.ini"
        cls.dol = gp.Dol(DOL_PATH.read_bytes())
        cls.overlays = [gp.Overlay(p) for p in sorted(REL_DIR.glob("*.rel"))]
        cls.result = gp.compile_codes(gp.parse_ini(ini.read_text(encoding="utf-8")),
                                      cls.dol, cls.overlays)
        cls.effects = [e for c in cls.result["codes"] for e in c["effects"]]

    def test_every_address_is_resolved(self):
        for effect in self.effects:
            if effect["class"] == "overlay":
                self.assertEqual(effect["match"]["confidence"], "high", effect)
            else:
                section, word = self.dol.find(int(effect["address"], 16))
                self.assertEqual((effect["section"], effect["original"]),
                                 (section, gp.hex32(word)))

    def test_overlay_targets(self):
        info = self.result["overlay_base"]
        self.assertEqual((info["address"], info["guards_matched"]), ("0x804DCFA0", info["guards"]))
        self.assertEqual({e["target"]["rel"] for e in self.effects if e["class"] == "overlay"},
                         {"instdll.rel", "mgfreedll.rel", "mdsel7dll.rel", "fileseldll.rel",
                          "m701DLL.rel", "m769Dll.rel"})

    def test_caller_check_in_main_dol(self):
        insert, = [e for e in self.effects if e.get("hook") == "0x8004DFFC"]
        caller, = [a for a in insert["absolute_addresses"] if a["in"] == "overlay"]
        self.assertEqual(caller["return_address_in"]["rel"], "fileseldll.rel")


if __name__ == "__main__":
    unittest.main()
