"""Unit tests for multi-region tables, generator, HLE hook lists, and 16:9 patch tables.

Run with: python -m unittest discover -s tests -p test_regions.py -v
"""
from __future__ import annotations

import json
import subprocess
import sys
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "tools"))
import generate_regions as gr  # noqa: E402
import gecko_patches as gp  # noqa: E402

REGIONS_DIR = REPO_ROOT / "config" / "regions"
EU_JSON = REGIONS_DIR / "GP7P01.json"
JP_JSON = REGIONS_DIR / "GP7J01.json"


class GenerateRegionsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.eu_json = json.loads(EU_JSON.read_text(encoding="utf-8"))
        cls.jp_json = json.loads(JP_JSON.read_text(encoding="utf-8"))
        cls.usa = gr.extract_region(cls.eu_json, use_usa=True, meta=gr.REGION_META["GP7E01"])
        cls.eu = gr.extract_region(cls.eu_json, use_usa=False, meta=gr.REGION_META["GP7P01"])
        cls.jp = gr.extract_region(cls.jp_json, use_usa=False, meta=gr.REGION_META["GP7J01"])

    def test_check_flag_is_up_to_date(self):
        result = subprocess.run(
            [sys.executable, str(REPO_ROOT / "tools" / "generate_regions.py"), "--check"],
            capture_output=True, text=True,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_usa_matches_original_code_constants(self):
        u = self.usa
        self.assertEqual((u["id"], u["revision"], u["name"], u["save_folder"], u["game_code"], u["pal"]),
                         ("GP7E01", 1, "USA", "USA", "GP7E", False))
        self.assertEqual(u["boot"], (0, 0x81566550, 0x81465CC0, 0x81465320))
        # disc
        self.assertEqual(u["disc"]["stop_at_next_interrupt"], -28328)
        self.assertEqual(u["disc"]["callback"], -28320)
        self.assertEqual(u["disc"]["breaking"], -28296)
        self.assertEqual(u["disc"]["last_command_was_read"], -28264)
        self.assertEqual(u["disc"]["run_callback"], 0x800A88D4)
        self.assertEqual(u["disc"]["dvd_interrupt_handler"], 0x800A8658)
        self.assertEqual(u["disc"]["dvd_low_read"], 0x800A8BBC)
        self.assertEqual(u["disc"]["dvd_check_disk"], 0x800AC258)
        # mic
        self.assertEqual(u["mic"]["initialized"], -26680)
        self.assertEqual(u["mic"]["blocks"], 0x802E7468)
        self.assertEqual(u["mic"]["block_size"], 104)
        self.assertEqual(u["mic"]["mic_init"], 0x80106AC8)
        self.assertEqual(u["mic"]["mic_get_samples"], 0x80107704)
        # pad
        self.assertEqual(u["pad"]["enabled_ports"], -27916)
        self.assertEqual(u["pad"]["pending_ports"], -27896)
        self.assertEqual(u["pad"]["sampling_rate"], -27552)
        self.assertEqual(u["pad"]["origins"], 0x802B95E0)
        self.assertEqual(u["pad"]["pad_read"], 0x800B0FB4)
        self.assertEqual(u["pad"]["si_init"], 0x800C7838)
        # card
        self.assertEqual(u["card"]["slot"], 0x802BA4B0)
        self.assertEqual(u["card"]["card_unlock"], 0x800BFCAC)
        self.assertEqual(u["card"]["card_mount"], 0x800C2D18)
        self.assertEqual(u["card"]["card_set_status"], 0x800C4E88)
        # time
        self.assertEqual(u["time"]["settings"], 0x802B8820)
        self.assertEqual(u["time"]["before_read"], 0x800A3D00)
        self.assertEqual(u["time"]["after_read"], 0x800A3DDC)
        self.assertEqual(u["time"]["before_write"], 0x800A40DC)
        self.assertEqual(u["time"]["after_write"], 0x800A41CC)
        # restart
        self.assertEqual(u["restart"]["after_drive_ready"], 0x800A119C)
        self.assertEqual(u["restart"]["after_loader"], 0x800A13D0)
        # audio
        self.assertEqual(u["audio"]["dsp_initialized"], -27736)
        self.assertEqual(u["audio"]["dsp_task_variables"], [-27720, -27708, -27716, -27712])
        self.assertEqual(u["audio"]["ai_tick_counts"], [-27844, -27836, -27828, -27820, -27812])
        self.assertEqual(u["audio"]["dsp_init_program"], 0x80265AA0)
        self.assertEqual(u["audio"]["ai_dma_handler"], 0x800B2328)
        self.assertEqual(u["audio"]["ai_init_dma"], 0x800B1D54)
        self.assertEqual(u["audio"]["os_init_audio_system"], 0x8009F5E8)
        # core
        self.assertEqual(u["core"]["idle_pc"], 0x800A5248)
        self.assertEqual(u["core"]["os_disable_interrupts"], 0x800A1958)
        self.assertEqual(u["core"]["os_restore_interrupts"], 0x800A1980)
        self.assertEqual(u["core"]["dvd_get_drive_status"], 0x800ABDF8)
        self.assertEqual(u["core"]["dvd_get_command_block_status"], 0x800ABDAC)
        self.assertEqual(u["core"]["dummy_command_block"], 0x802B9380)
        self.assertEqual(u["core"]["poll_block_wait_flag"], -29952)
        self.assertEqual(u["core"]["poll_dvd_executing"], -28224)
        # start_at
        self.assertEqual(u["start_at"]["overlay_table"], 0x80257264)
        self.assertEqual(u["start_at"]["current_overlay"], 0x802F2F3C)
        self.assertEqual(u["start_at"]["previous_overlay"], 0x802F2290)
        self.assertEqual(u["start_at"]["player_config"], 0x80290C48)
        self.assertEqual(u["start_at"]["minigame_table"], 0x80259DF0)
        # real_mode
        self.assertEqual([rm["address"] for rm in u["real_mode"]],
                         [0x8009E244, 0x800A4BE8, 0x800A2E74, 0x800A2EF4])

    def test_eu_and_jp_match_json_and_metadata(self):
        self.assertEqual((self.eu["id"], self.eu["revision"], self.eu["save_folder"],
                          self.eu["game_code"], self.eu["pal"], self.eu["mic"]["block_size"]),
                         ("GP7P01", 0, "EUR", "GP7P", True, 108))
        self.assertEqual((self.jp["id"], self.jp["revision"], self.jp["save_folder"],
                          self.jp["game_code"], self.jp["pal"], self.jp["mic"]["block_size"]),
                         ("GP7J01", 0, "JAP", "GP7J", False, 108))
        # Spot-check key ported addresses against the JSONs directly
        eu_rt = {e["name"]: int(e["ported"], 16) for e in self.eu_json["entries"]["runtime_code"]}
        jp_rt = {e["name"]: int(e["ported"], 16) for e in self.jp_json["entries"]["runtime_code"]}
        self.assertEqual(self.eu["core"]["idle_pc"], eu_rt["core.idle_pc"])
        self.assertEqual(self.jp["core"]["idle_pc"], jp_rt["core.idle_pc"])
        eu_data = {e["name"]: int(e["ported"], 16) for e in self.eu_json["entries"]["hle_aux_data"]}
        jp_data = {e["name"]: int(e["ported"], 16) for e in self.jp_json["entries"]["hle_aux_data"]}
        self.assertEqual(self.eu["card"]["slot"], eu_data["card.kSlot"])
        self.assertEqual(self.jp["card"]["slot"], jp_data["card.kSlot"])
        self.assertEqual(self.eu["mic"]["blocks"], eu_data["mic.kBlocks"])
        self.assertEqual(self.jp["mic"]["blocks"], jp_data["mic.kBlocks"])

    def test_hook_lists(self):
        eu_lines = [l for l in (REGIONS_DIR / "GP7P01_hle_functions.txt").read_text(encoding="utf-8").splitlines()
                    if l.startswith("0x")]
        jp_lines = [l for l in (REGIONS_DIR / "GP7J01_hle_functions.txt").read_text(encoding="utf-8").splitlines()
                    if l.startswith("0x")]
        self.assertEqual(len(eu_lines), 196)  # VIConfigurePan dead-stripped in EU
        self.assertEqual(len(jp_lines), 197)
        self.assertFalse(any("VIConfigurePan" in l for l in eu_lines))
        self.assertTrue(any("VIConfigurePan" in l for l in jp_lines))


class RegionPatchesTest(unittest.TestCase):
    def test_region_tables_match_inis_and_have_no_original_words(self):
        for region_id in ("GP7P01", "GP7J01"):
            ini = REPO_ROOT / "config" / "GameSettings" / f"{region_id}.ini"
            table = REGIONS_DIR / f"{region_id}_overlay_patches.txt"
            codes = gp.parse_ini(ini.read_text(encoding="utf-8"))
            table_text = table.read_text(encoding="ascii")
            self.assertIn(f"codes {gp.codes_sha1(codes)}\n", table_text, region_id)
            own = {w for code in codes for _, a, b in code["words"] for w in (a, b)}
            for line in table_text.splitlines():
                if line.startswith(("write ", "insert ")):
                    for word in line.split()[3:]:
                        self.assertIn(int(word, 16), own, f"{region_id}: {line}")

            dol = REPO_ROOT / "work" / "regions" / region_id / "sys" / "main.dol"
            rel_dir = REPO_ROOT / "work" / "regions" / region_id / "files" / "dll"
            if dol.is_file() and rel_dir.is_dir():
                rels = [gp.Overlay(p) for p in sorted(rel_dir.glob("*.rel"),
                                                      key=lambda p: p.name.lower())]
                result = gp.compile_codes(codes, gp.Dol(dol.read_bytes()), rels)
                self.assertEqual(table_text, gp.patch_table(codes, result), region_id)
                self.assertEqual(result["overlay_base"]["guards_matched"], 6, region_id)
                for effect in result["codes"][0]["effects"]:
                    if effect["class"] == "overlay":
                        self.assertEqual(effect["match"]["confidence"], "high", effect)


if __name__ == "__main__":
    unittest.main()
