#!/usr/bin/env python3
"""Tests for tools/port_addresses.py and config/regions/{GP7P01,GP7J01}.json.

Disc-backed tests skip cleanly when work/game or work/regions/{GP7P01,GP7J01}
are not present on disk.
"""
from __future__ import annotations

import json
import sys
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "tools"))
import port_addresses as pa  # noqa: E402

USA_DIR = REPO_ROOT / "work" / "game"
EU_DIR = REPO_ROOT / "work" / "regions" / "GP7P01"
JP_DIR = REPO_ROOT / "work" / "regions" / "GP7J01"
REGIONS_DIR = REPO_ROOT / "config" / "regions"


class MaskingUnitTests(unittest.TestCase):
    def test_masks_branches_r13_r2_and_mem1_lis_pairs(self) -> None:
        words = [
            0x48001235,  # bl +0x1234
            0x800D8AFC,  # lwz r0, -29956(r13)
            0xC04280C0,  # lfs f2, -32576(r2)
            0x3C60802B,  # lis r3, 0x802B
            0x3863A4B0,  # addi r3, r3, -23376 (0x802BA4B0)
            0x9421FFD8,  # stwu r1, -40(r1)  -> stack offset preserved
            0x38600001,  # li r3, 1          -> small constant preserved
        ]
        masked = pa.mask_instruction_sequence(words)
        self.assertEqual(masked[0], 0x48000001)
        self.assertEqual(masked[1], 0x800D0000)
        self.assertEqual(masked[2], 0xC0420000)
        self.assertEqual(masked[3], 0x3C600000)
        self.assertEqual(masked[4], 0x38630000)
        self.assertEqual(masked[5], 0x9421FFD8)
        self.assertEqual(masked[6], 0x38600001)

    def test_opcode_signature_ignores_register_reallocation(self) -> None:
        # mr r3, r30 vs mr r3, r29
        w_usa = [0x7FC3F378, 0x3880007F]
        w_eu = [0x7FA3EB78, 0x3880007F]
        self.assertEqual(pa.opcode_signature(w_usa), pa.opcode_signature(w_eu))


class RegionJsonSchemaTests(unittest.TestCase):
    def _check_region_json(self, path: Path, expected_id: str, expected_missing: int) -> None:
        self.assertTrue(path.is_file(), f"Missing {path}")
        data = json.loads(path.read_text(encoding="utf-8"))
        self.assertEqual(data["schema_version"], 1)
        self.assertEqual(data["region"]["game_id"], expected_id)

        total = matched = ambiguous = missing = 0
        for sec, items in data["entries"].items():
            for e in items:
                total += 1
                self.assertIn("name", e)
                self.assertIn("usa", e)
                self.assertIn("ported", e)
                self.assertIn("status", e)
                self.assertIn("method", e)
                self.assertIn("confidence", e)
                # Ensure no raw game bytes/disassembly leaked into config JSON.
                self.assertNotIn("words", e)
                self.assertNotIn("bytes", e)
                self.assertNotIn("disasm", e)
                if e["status"] == "matched":
                    matched += 1
                    self.assertIsNotNone(e["ported"], f"{sec}.{e['name']} matched with None ported")
                    self.assertIn(e["confidence"], ("high", "medium", "low"))
                elif e["status"] == "ambiguous":
                    ambiguous += 1
                    self.assertIsNone(e["ported"])
                    self.assertEqual(e["confidence"], "none")
                elif e["status"] == "missing":
                    missing += 1
                    self.assertIsNone(e["ported"])
                    self.assertEqual(e["confidence"], "none")
                else:
                    self.fail(f"Unexpected status {e['status']} in {sec}.{e['name']}")

        s = data["summary"]
        self.assertEqual(s["total"], total)
        self.assertEqual(s["matched"], matched)
        self.assertEqual(s["ambiguous"], ambiguous)
        self.assertEqual(s["missing"], missing)
        self.assertEqual(ambiguous, 0)
        self.assertEqual(missing, expected_missing)

    def test_gp7p01_json_valid(self) -> None:
        self._check_region_json(REGIONS_DIR / "GP7P01.json", "GP7P01", expected_missing=1)

    def test_gp7j01_json_valid(self) -> None:
        self._check_region_json(REGIONS_DIR / "GP7J01.json", "GP7J01", expected_missing=0)


class DiscBackedPortingTests(unittest.TestCase):
    @unittest.skipUnless((USA_DIR / "sys" / "main.dol").is_file(), "work/game/sys/main.dol not present")
    def test_usa_to_usa_identity(self) -> None:
        self.assertTrue(pa.verify_identity(USA_DIR))

    @unittest.skipUnless(
        (USA_DIR / "sys" / "main.dol").is_file() and (EU_DIR / "sys" / "main.dol").is_file(),
        "USA or GP7P01 extracted files not present",
    )
    def test_gp7p01_reproducible(self) -> None:
        expected = json.loads((REGIONS_DIR / "GP7P01.json").read_text(encoding="utf-8"))
        actual, _, _, _ = pa.port_region(USA_DIR, EU_DIR)
        self.assertEqual(actual["summary"], expected["summary"])
        self.assertEqual(actual["entries"], expected["entries"])

    @unittest.skipUnless(
        (USA_DIR / "sys" / "main.dol").is_file() and (JP_DIR / "sys" / "main.dol").is_file(),
        "USA or GP7J01 extracted files not present",
    )
    def test_gp7j01_reproducible(self) -> None:
        expected = json.loads((REGIONS_DIR / "GP7J01.json").read_text(encoding="utf-8"))
        actual, _, _, _ = pa.port_region(USA_DIR, JP_DIR)
        self.assertEqual(actual["summary"], expected["summary"])
        self.assertEqual(actual["entries"], expected["entries"])


if __name__ == "__main__":
    unittest.main()
