#!/usr/bin/env python3
"""Generate tools/mp7_region.cpp and per-region HLE hook lists from config/regions/*.json.

The generated C++ file holds only addresses, r13 offsets, struct sizes, SHA-1
hashes and region metadata (never game code or assets).

Usage:
    python tools/generate_regions.py           write tools/mp7_region.cpp & config/regions/*_hle_functions.txt
    python tools/generate_regions.py --check   exit 0 if all generated files are up to date, else 1
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
REGIONS_DIR = REPO_ROOT / "config" / "regions"
USA_HOOK_LIST = REPO_ROOT / "config" / "hle_functions.txt"
OUT_CPP = REPO_ROOT / "tools" / "mp7_region.cpp"

# Per-region metadata and constants not encoded in the stage-1 porting JSONs.
# All addresses/offsets verified against main.dol in Stage 1 and Stage 2a.
REGION_META = {
    "GP7E01": {
        "id": "GP7E01",
        "revision": 1,
        "name": "USA",
        "save_folder": "USA",
        "game_code": "GP7E",
        "pal": False,
        "dol_sha1": "d4e5a0f8b4b1a6b6ab67d0514b7696e64072167e",
        "boot": (0, 0x81566550, 0x81465CC0, 0x81465320),
        "mic_block_size": 104,
        "status_watch_table": 0x80244B30,
        "block_wait_helper": 0x8000E864,
        "randomizer": {
            "minigame_table": 0x80259DF0,
            "capsule_table": 0x80274488,
            "space_array": 0x802F3B70,
            "space_count": 0x802F3B78,
            "space_group": 0x802F3B7C,
            "gw_player": 0x80290C98,
        },
        "real_mode_sha1": {
            "os_vector": "ad0085fa71c343cfe39f077065b258b004d6e04e",
            "os_syscall": "d4f8f6b99dcdb630f2d88a0528948377c375558e",
            "os_config24mb": "968792c4f1f16ff11bd8946576d9afb1f417059c",
            "os_config48mb": "aae2af58f5bcd518888b1024adce0e1b6f7de3ba",
        },
    },
    "GP7P01": {
        "id": "GP7P01",
        "revision": 0,
        "name": "Europe",
        "save_folder": "EUR",
        "game_code": "GP7P",
        "pal": True,
        "boot": (1, 0x815EDCA8, 0x814B5B20, 0x814B4FC0),
        "mic_block_size": 108,
        "status_watch_table": 0x80249D30,
        "block_wait_helper": 0x8000E838,
        "randomizer": {
            "minigame_table": 0x8025F28C,
            "capsule_table": 0x80296F88,
            "space_array": 0x80316930,
            "space_count": 0x80316938,
            "space_group": 0x8031693C,
            "gw_player": 0x802B3798,
        },
    },
    "GP7J01": {
        "id": "GP7J01",
        "revision": 0,
        "name": "Japan",
        "save_folder": "JAP",
        "game_code": "GP7J",
        "pal": False,
        "boot": (0, 0x81566550, 0x81465CC0, 0x81465320),
        "mic_block_size": 108,
        "status_watch_table": 0x802456B0,
        "block_wait_helper": 0x8000E864,
        "randomizer": {
            "minigame_table": 0x8025AB2C,
            "capsule_table": 0x80275228,
            "space_array": 0x802F4970,
            "space_count": 0x802F4978,
            "space_group": 0x802F497C,
            "gw_player": 0x80291A38,
        },
    },
}


def parse_u32(val: str | int) -> int:
    return int(val, 16) if isinstance(val, str) else int(val)


def hex32(val: int) -> str:
    return f"0x{val:08X}u"


def extract_region(json_data: dict, use_usa: bool, meta: dict) -> dict:
    key = "usa" if use_usa else "ported"
    entries = json_data["entries"]

    def by_name(cat: str) -> dict[str, dict]:
        return {e["name"]: e for e in entries[cat]}

    hle = by_name("hle_functions")
    aux_code = by_name("hle_aux_code")
    aux_data = by_name("hle_aux_data")
    r13 = by_name("hle_r13_offsets")
    rt_code = by_name("runtime_code")
    rt_data = by_name("runtime_data")
    rt_r13 = by_name("runtime_r13_offsets")
    start_at = by_name("start_at_data")
    real_mode = by_name("real_mode_code")

    def addr(tbl: dict[str, dict], name: str) -> int:
        e = tbl[name]
        if not use_usa and e.get("status") != "matched":
            raise ValueError(f"{meta['id']}: entry {name!r} is not matched ({e.get('status')})")
        return parse_u32(e[key])

    def off(tbl: dict[str, dict], name: str) -> int:
        e = tbl[name]
        if not use_usa and e.get("status") != "matched":
            raise ValueError(f"{meta['id']}: entry {name!r} is not matched ({e.get('status')})")
        return int(e[key])

    dol_sha1 = meta["dol_sha1"] if use_usa else json_data["region"]["dol_sha1"]

    rm_list = []
    for rm_name in ("os_vector", "os_syscall", "os_config24mb", "os_config48mb"):
        e = real_mode[rm_name]
        sha1 = meta["real_mode_sha1"][rm_name] if use_usa else e["sha1"]
        patch_offset = parse_u32(e["patch_offset"]) if "patch_offset" in e else -1
        rm_list.append({
            "name": rm_name,
            "address": parse_u32(e[key]),
            "size": parse_u32(e["size"]),
            "sha1": sha1,
            "patch_offset": patch_offset,
        })

    return {
        "id": meta["id"],
        "revision": meta["revision"],
        "name": meta["name"],
        "save_folder": meta["save_folder"],
        "game_code": meta["game_code"],
        "pal": meta["pal"],
        "dol_sha1": dol_sha1,
        "boot": meta["boot"],
        "disc": {
            "stop_at_next_interrupt": off(r13, "disc.kStopAtNextInterrupt"),
            "callback": off(r13, "disc.kCallback"),
            "breaking": off(r13, "disc.kBreaking"),
            "last_command_was_read": off(r13, "disc.kLastCommandWasRead"),
            "run_callback": addr(aux_code, "disc.kRunCallback"),
            "dvd_interrupt_handler": addr(hle, "__DVDInterruptHandler"),
            "dvd_low_read": addr(hle, "DVDLowRead"),
            "dvd_low_seek": addr(hle, "DVDLowSeek"),
            "dvd_low_read_disk_id": addr(hle, "DVDLowReadDiskID"),
            "dvd_low_stop_motor": addr(hle, "DVDLowStopMotor"),
            "dvd_low_audio_stream": addr(hle, "DVDLowAudioStream"),
            "dvd_low_audio_buffer_config": addr(hle, "DVDLowAudioBufferConfig"),
            "dvd_low_reset": addr(hle, "DVDLowReset"),
            "dvd_check_disk": addr(hle, "DVDCheckDisk"),
        },
        "mic": {
            "initialized": off(r13, "mic.kInitialized"),
            "blocks": addr(aux_data, "mic.kBlocks"),
            "block_size": meta["mic_block_size"],
            "mic_init": addr(hle, "MICInit"),
            "mic_probe_ex": addr(hle, "MICProbeEx"),
            "mic_mount_async": addr(hle, "MICMountAsync"),
            "mic_unmount": addr(hle, "MICUnmount"),
            "mic_set_gain_async": addr(hle, "MICSetGainAsync"),
            "mic_get_button": addr(hle, "MICGetButton"),
            "mic_start_async": addr(hle, "MICStartAsync"),
            "mic_stop_async": addr(hle, "MICStopAsync"),
            "mic_get_current_top": addr(hle, "MICGetCurrentTop"),
            "mic_get_samples_left": addr(hle, "MICGetSamplesLeft"),
            "mic_get_samples": addr(hle, "MICGetSamples"),
        },
        "pad": {
            "enabled_ports": off(r13, "pad.kEnabledPorts"),
            "pending_ports": off(r13, "pad.kPendingPorts"),
            "sampling_rate": off(r13, "pad.kSamplingRate"),
            "origins": addr(aux_data, "pad.kOrigins"),
            "pad_reset": addr(hle, "PADReset"),
            "pad_recalibrate": addr(hle, "PADRecalibrate"),
            "pad_read": addr(hle, "PADRead"),
            "pad_control_motor": addr(hle, "PADControlMotor"),
            "si_init": addr(hle, "SIInit"),
            "si_get_type": addr(hle, "SIGetType"),
            "si_set_sampling_rate": addr(hle, "SISetSamplingRate"),
            "si_refresh_sampling_rate": addr(hle, "SIRefreshSamplingRate"),
        },
        "card": {
            "slot": addr(aux_data, "card.kSlot"),
            "card_unlock": addr(hle, "__CARDUnlock"),
            "card_check": addr(hle, "CARDCheck"),
            "card_probe_ex": addr(hle, "CARDProbeEx"),
            "card_mount": addr(hle, "CARDMount"),
            "card_unmount": addr(hle, "CARDUnmount"),
            "card_format": addr(hle, "CARDFormat"),
            "card_create": addr(hle, "CARDCreate"),
            "card_read": addr(hle, "CARDRead"),
            "card_write_async": addr(hle, "CARDWriteAsync"),
            "card_write": addr(hle, "CARDWrite"),
            "card_delete": addr(hle, "CARDDelete"),
            "card_set_status": addr(hle, "CARDSetStatus"),
        },
        "time": {
            "settings": addr(aux_data, "time.kSettings"),
            "before_read": addr(hle, "__OSInitSram, before the read"),
            "after_read": addr(aux_code, "time.kAfterRead"),
            "before_write": addr(hle, "UnlockSram, before the write"),
            "after_write": addr(aux_code, "time.kAfterWrite"),
        },
        "restart": {
            "after_drive_ready": addr(hle, "__OSBootDolSimple, after the disc drive is ready"),
            "after_loader": addr(aux_code, "restart.kAfterLoader"),
        },
        "audio": {
            "dsp_initialized": off(r13, "audio.kDspInitialized"),
            "dsp_task_variables": [
                off(r13, "audio.kDspTaskFirst"),
                off(r13, "audio.kDspTaskLast"),
                off(r13, "audio.kDspTaskCurrent"),
                off(r13, "audio.kDspTaskTmp"),
            ],
            "ai_initialized": off(r13, "audio.kAiInitialized"),
            "ai_stream_callback": off(r13, "audio.kAiStreamCallback"),
            "ai_dma_callback": off(r13, "audio.kAiDmaCallback"),
            "ai_callback_stack": off(r13, "audio.kAiCallbackStack"),
            "ai_tick_counts": [
                off(r13, f"audio.kAiTickCount{i}") for i in range(5)
            ],
            "ar_initialized": off(r13, "audio.kArInitialized"),
            "ar_dma_callback": off(r13, "audio.kArDmaCallback"),
            "ar_stack_pointer": off(r13, "audio.kArStackPointer"),
            "ar_stack_entries": off(r13, "audio.kArStackEntries"),
            "ar_next_free": off(r13, "audio.kArNextFree"),
            "ar_size": off(r13, "audio.kArSize"),
            "ar_internal_size": off(r13, "audio.kArInternalSize"),
            "ar_expansion_size": off(r13, "audio.kArExpansionSize"),
            "interrupt_table": off(r13, "audio.kInterruptTable"),
            "arena_hi": off(r13, "audio.kArenaHi"),
            "dsp_init_program": addr(aux_data, "audio.kDspInitProgram"),
            "ai_dma_handler": addr(aux_code, "audio.kAiDmaHandler"),
            "ai_stream_handler": addr(aux_code, "audio.kAiStreamHandler"),
            "aram_handler": addr(aux_code, "audio.kAramHandler"),
            "dsp_handler": addr(aux_code, "audio.kDspHandler"),
            "ai_init_dma": addr(hle, "AIInitDMA"),
            "ai_init": addr(hle, "AIInit"),
            "dsp_init": addr(hle, "DSPInit"),
            "dsp_check_mail_to_dsp": addr(hle, "DSPCheckMailToDSP"),
            "dsp_send_mail_to_dsp": addr(hle, "DSPSendMailToDSP"),
            "ai_start_dma": addr(hle, "AIStartDMA"),
            "ai_stop_dma": addr(hle, "AIStopDMA"),
            "ai_get_dma_start_addr": addr(hle, "AIGetDMAStartAddr"),
            "ar_start_dma": addr(hle, "ARStartDMA"),
            "ar_get_dma_status": addr(hle, "ARGetDMAStatus"),
            "dsp_check_mail_from_dsp": addr(hle, "DSPCheckMailFromDSP"),
            "dsp_read_mail_from_dsp": addr(hle, "DSPReadMailFromDSP"),
            "os_init_audio_system": addr(hle, "__OSInitAudioSystem"),
            "os_stop_audio_system": addr(hle, "__OSStopAudioSystem"),
            "ar_init": addr(hle, "ARInit"),
        },
        "core": {
            "idle_pc": addr(rt_code, "core.idle_pc"),
            "os_disable_interrupts": addr(rt_code, "core.OSDisableInterrupts"),
            "os_restore_interrupts": addr(rt_code, "core.OSRestoreInterrupts"),
            "dvd_get_drive_status": addr(rt_code, "core.DVDGetDriveStatus"),
            "dvd_get_command_block_status": addr(rt_code, "core.DVDGetCommandBlockStatus"),
            "watch_loop": addr(rt_code, "core.kWatchLoop"),
            "watch_loop_return": addr(rt_code, "core.kWatchLoopReturn"),
            "status_watch": addr(rt_code, "core.kStatusWatch"),
            "status_watch_lr": addr(rt_code, "core.kStatusWatchLr"),
            "status_watch_end": addr(rt_code, "core.kStatusWatchEnd"),
            "wait_9c50": addr(rt_code, "core.kWait9C50"),
            "wait_9c50_lr": addr(rt_code, "core.kWait9C50Lr"),
            "wait_9dac": addr(rt_code, "core.kWait9DAC"),
            "wait_9dac_lr": addr(rt_code, "core.kWait9DACLr"),
            "wait_a0b4": addr(rt_code, "core.kWaitA0B4"),
            "wait_a0b4_lr": addr(rt_code, "core.kWaitA0B4Lr"),
            "wait_a324": addr(rt_code, "core.kWaitA324"),
            "wait_a324_lr": addr(rt_code, "core.kWaitA324Lr"),
            "status_watch_table": meta["status_watch_table"],
            "block_wait_helper": meta["block_wait_helper"],
            "dummy_command_block": addr(rt_data, "core.kDummyCommandBlock"),
            "poll_block_wait_flag": off(rt_r13, "core.poll.kBlockWaitFlag"),
            "poll_watch_callback_flag": off(rt_r13, "core.poll.kWatchCallbackFlag"),
            "poll_watch_last_status": off(rt_r13, "core.poll.kWatchLastStatus"),
            "poll_dvd_fatal": off(rt_r13, "core.poll.kDvdFatal"),
            "poll_dvd_pausing": off(rt_r13, "core.poll.kDvdPausing"),
            "poll_dvd_executing": off(rt_r13, "core.poll.kDvdExecuting"),
        },
        "start_at": {
            "overlay_table": addr(start_at, "start_at.kOverlayTable"),
            "current_overlay": addr(start_at, "start_at.kCurrentOverlay"),
            "previous_overlay": addr(start_at, "start_at.kPreviousOverlay"),
            "player_config": addr(start_at, "start_at.kPlayerConfig"),
            "minigame_table": addr(start_at, "start_at.kMinigameTable"),
        },
        "randomizer": meta["randomizer"],
        "real_mode": rm_list,
    }


def format_region_cpp(var_name: str, r: dict) -> str:
    b_tv, b_r1, b_r2, b_r13 = r["boot"]
    d = r["disc"]
    m = r["mic"]
    p = r["pad"]
    c = r["card"]
    t = r["time"]
    rs = r["restart"]
    a = r["audio"]
    co = r["core"]
    sa = r["start_at"]
    rz = r["randomizer"]

    lines = [
        f"constexpr Region {var_name} = {{",
        f'    "{r["id"]}", {r["revision"]}, "{r["name"]}", "{r["save_folder"]}", "{r["game_code"]}", '
        f'{"true" if r["pal"] else "false"},',
        f'    "{r["dol_sha1"]}",',
        f"    // boot",
        f"    {{{b_tv}u, {hex32(b_r1)}, {hex32(b_r2)}, {hex32(b_r13)}}},",
        f"    // disc",
        f"    {{{d['stop_at_next_interrupt']}, {d['callback']}, {d['breaking']}, {d['last_command_was_read']},",
        f"     {hex32(d['run_callback'])},",
        f"     {hex32(d['dvd_interrupt_handler'])}, {hex32(d['dvd_low_read'])}, {hex32(d['dvd_low_seek'])},",
        f"     {hex32(d['dvd_low_read_disk_id'])}, {hex32(d['dvd_low_stop_motor'])}, {hex32(d['dvd_low_audio_stream'])},",
        f"     {hex32(d['dvd_low_audio_buffer_config'])}, {hex32(d['dvd_low_reset'])}, {hex32(d['dvd_check_disk'])}}},",
        f"    // mic",
        f"    {{{m['initialized']}, {hex32(m['blocks'])}, {m['block_size']}u,",
        f"     {hex32(m['mic_init'])}, {hex32(m['mic_probe_ex'])}, {hex32(m['mic_mount_async'])},",
        f"     {hex32(m['mic_unmount'])}, {hex32(m['mic_set_gain_async'])}, {hex32(m['mic_get_button'])},",
        f"     {hex32(m['mic_start_async'])}, {hex32(m['mic_stop_async'])}, {hex32(m['mic_get_current_top'])},",
        f"     {hex32(m['mic_get_samples_left'])}, {hex32(m['mic_get_samples'])}}},",
        f"    // pad",
        f"    {{{p['enabled_ports']}, {p['pending_ports']}, {p['sampling_rate']}, {hex32(p['origins'])},",
        f"     {hex32(p['pad_reset'])}, {hex32(p['pad_recalibrate'])}, {hex32(p['pad_read'])}, {hex32(p['pad_control_motor'])},",
        f"     {hex32(p['si_init'])}, {hex32(p['si_get_type'])}, {hex32(p['si_set_sampling_rate'])}, {hex32(p['si_refresh_sampling_rate'])}}},",
        f"    // card",
        f"    {{{hex32(c['slot'])},",
        f"     {hex32(c['card_unlock'])}, {hex32(c['card_check'])}, {hex32(c['card_probe_ex'])},",
        f"     {hex32(c['card_mount'])}, {hex32(c['card_unmount'])}, {hex32(c['card_format'])},",
        f"     {hex32(c['card_create'])}, {hex32(c['card_read'])}, {hex32(c['card_write_async'])},",
        f"     {hex32(c['card_write'])}, {hex32(c['card_delete'])}, {hex32(c['card_set_status'])}}},",
        f"    // time",
        f"    {{{hex32(t['settings'])}, {hex32(t['before_read'])}, {hex32(t['after_read'])},",
        f"     {hex32(t['before_write'])}, {hex32(t['after_write'])}}},",
        f"    // restart",
        f"    {{{hex32(rs['after_drive_ready'])}, {hex32(rs['after_loader'])}}},",
        f"    // audio",
        f"    {{{a['dsp_initialized']}, {{{', '.join(str(x) for x in a['dsp_task_variables'])}}},",
        f"     {a['ai_initialized']}, {a['ai_stream_callback']}, {a['ai_dma_callback']}, {a['ai_callback_stack']},",
        f"     {{{', '.join(str(x) for x in a['ai_tick_counts'])}}},",
        f"     {a['ar_initialized']}, {a['ar_dma_callback']}, {a['ar_stack_pointer']}, {a['ar_stack_entries']},",
        f"     {a['ar_next_free']}, {a['ar_size']}, {a['ar_internal_size']}, {a['ar_expansion_size']},",
        f"     {a['interrupt_table']}, {a['arena_hi']},",
        f"     {hex32(a['dsp_init_program'])}, {hex32(a['ai_dma_handler'])}, {hex32(a['ai_stream_handler'])},",
        f"     {hex32(a['aram_handler'])}, {hex32(a['dsp_handler'])},",
        f"     {hex32(a['ai_init_dma'])}, {hex32(a['ai_init'])}, {hex32(a['dsp_init'])},",
        f"     {hex32(a['dsp_check_mail_to_dsp'])}, {hex32(a['dsp_send_mail_to_dsp'])},",
        f"     {hex32(a['ai_start_dma'])}, {hex32(a['ai_stop_dma'])}, {hex32(a['ai_get_dma_start_addr'])},",
        f"     {hex32(a['ar_start_dma'])}, {hex32(a['ar_get_dma_status'])},",
        f"     {hex32(a['dsp_check_mail_from_dsp'])}, {hex32(a['dsp_read_mail_from_dsp'])},",
        f"     {hex32(a['os_init_audio_system'])}, {hex32(a['os_stop_audio_system'])}, {hex32(a['ar_init'])}}},",
        f"    // core",
        f"    {{{hex32(co['idle_pc'])}, {hex32(co['os_disable_interrupts'])}, {hex32(co['os_restore_interrupts'])},",
        f"     {hex32(co['dvd_get_drive_status'])}, {hex32(co['dvd_get_command_block_status'])},",
        f"     {hex32(co['watch_loop'])}, {hex32(co['watch_loop_return'])},",
        f"     {hex32(co['status_watch'])}, {hex32(co['status_watch_lr'])}, {hex32(co['status_watch_end'])},",
        f"     {hex32(co['wait_9c50'])}, {hex32(co['wait_9c50_lr'])}, {hex32(co['wait_9dac'])}, {hex32(co['wait_9dac_lr'])},",
        f"     {hex32(co['wait_a0b4'])}, {hex32(co['wait_a0b4_lr'])}, {hex32(co['wait_a324'])}, {hex32(co['wait_a324_lr'])},",
        f"     {hex32(co['status_watch_table'])}, {hex32(co['block_wait_helper'])}, {hex32(co['dummy_command_block'])},",
        f"     {co['poll_block_wait_flag']}, {co['poll_watch_callback_flag']}, {co['poll_watch_last_status']},",
        f"     {co['poll_dvd_fatal']}, {co['poll_dvd_pausing']}, {co['poll_dvd_executing']}}},",
        f"    // start_at",
        f"    {{{hex32(sa['overlay_table'])}, {hex32(sa['current_overlay'])}, {hex32(sa['previous_overlay'])},",
        f"     {hex32(sa['player_config'])}, {hex32(sa['minigame_table'])}}},",
        f"    // randomizer",
        f"    {{{hex32(rz['minigame_table'])}, {hex32(rz['capsule_table'])},",
        f"     {hex32(rz['space_array'])}, {hex32(rz['space_count'])},",
        f"     {hex32(rz['space_group'])}, {hex32(rz['gw_player'])}}},",
        f"    // real_mode",
        f"    {{{{",
    ]
    for rm in r["real_mode"]:
        lines.append(
            f'        {{"{rm["name"]}", {hex32(rm["address"])}, 0x{rm["size"]:X}u, '
            f'"{rm["sha1"]}", {rm["patch_offset"]}}},'
        )
    lines.append("    }},")
    lines.append("};")
    return "\n".join(lines)


def generate_cpp(eu_json: dict, jp_json: dict) -> str:
    usa = extract_region(eu_json, use_usa=True, meta=REGION_META["GP7E01"])
    usa_from_jp = extract_region(jp_json, use_usa=True, meta=REGION_META["GP7E01"])
    if usa != usa_from_jp:
        raise RuntimeError("GP7P01.json and GP7J01.json disagree on USA baseline values")
    eu = extract_region(eu_json, use_usa=False, meta=REGION_META["GP7P01"])
    jp = extract_region(jp_json, use_usa=False, meta=REGION_META["GP7J01"])

    parts = [
        "// Generated by tools/generate_regions.py from config/regions/*.json. Do not edit.",
        "// Holds addresses, r13 offsets, struct sizes and metadata only.",
        '#include "mp7_region.hpp"',
        "",
        "namespace mp7 {",
        "namespace {",
        "",
        format_region_cpp("kUsa", usa),
        "",
        format_region_cpp("kEurope", eu),
        "",
        format_region_cpp("kJapan", jp),
        "",
        "constexpr std::array<const Region *, 3> kAllRegions = {&kUsa, &kEurope, &kJapan};",
        "const Region *s_active = &kUsa;",
        "",
        "} // namespace",
        "",
        "const Region *FindRegion(std::string_view id, int revision) {",
        "  for (const Region *region : kAllRegions) {",
        "    if (id == region->id && revision == region->revision)",
        "      return region;",
        "  }",
        "  return nullptr;",
        "}",
        "",
        "const Region *FindRegionById(std::string_view id) {",
        "  for (const Region *region : kAllRegions) {",
        "    if (id == region->id)",
        "      return region;",
        "  }",
        "  return nullptr;",
        "}",
        "",
        "const Region &ActiveRegion() { return *s_active; }",
        "",
        "void SetActiveRegion(const Region &region) { s_active = &region; }",
        "",
        "const std::array<const Region *, 3> &AllRegions() { return kAllRegions; }",
        "",
        "} // namespace mp7",
        "",
    ]
    return "\n".join(parts)


def generate_hook_list(json_data: dict, region_id: str, label: str) -> str:
    """Derive a per-region HLE hook list from config/hle_functions.txt and the region JSON."""
    by_usa_addr: dict[int, dict] = {}
    for entry in json_data["entries"]["hle_functions"]:
        by_usa_addr[parse_u32(entry["usa"])] = entry

    out_lines = [
        f"# Generated by tools/generate_regions.py from config/hle_functions.txt and "
        f"config/regions/{region_id}.json.",
        f"# Functions of the console library that the host can replace, in Mario Party 7 ({label}).",
        "# DolRecomp reads this file with --hook-list.",
    ]
    raw_lines = USA_HOOK_LIST.read_text(encoding="utf-8").splitlines()
    # Skip the 3-line USA header comment
    start_idx = 0
    while start_idx < len(raw_lines) and (raw_lines[start_idx].startswith("#") or not raw_lines[start_idx].strip()):
        start_idx += 1
        if start_idx > 0 and not raw_lines[start_idx - 1].strip():
            break

    out_lines.append("")
    for line in raw_lines[start_idx:]:
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            out_lines.append(line)
            continue
        parts = stripped.split(None, 1)
        usa_addr = int(parts[0], 16)
        name = parts[1] if len(parts) > 1 else ""
        entry = by_usa_addr.get(usa_addr)
        if entry is None:
            raise RuntimeError(f"{region_id}: USA hook 0x{usa_addr:08X} ({name}) missing from JSON")
        if entry.get("status") != "matched":
            out_lines.append(f"# omitted ({entry.get('status')}): {name}")
            continue
        ported = parse_u32(entry["ported"])
        out_lines.append(f"0x{ported:08X} {name}")
    return "\n".join(out_lines) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true",
                        help="Verify generated files are up to date without writing them")
    args = parser.parse_args()

    eu_json = json.loads((REGIONS_DIR / "GP7P01.json").read_text(encoding="utf-8"))
    jp_json = json.loads((REGIONS_DIR / "GP7J01.json").read_text(encoding="utf-8"))

    targets = [
        (OUT_CPP, generate_cpp(eu_json, jp_json)),
        (REGIONS_DIR / "GP7P01_hle_functions.txt",
         generate_hook_list(eu_json, "GP7P01", "GP7P01, Europe revision 0")),
        (REGIONS_DIR / "GP7J01_hle_functions.txt",
         generate_hook_list(jp_json, "GP7J01", "GP7J01, Japan revision 0")),
    ]

    if args.check:
        stale = []
        for path, expected in targets:
            if not path.is_file() or path.read_text(encoding="utf-8") != expected:
                stale.append(path.relative_to(REPO_ROOT).as_posix())
        if stale:
            print("FAIL: generated region files are out of date:", ", ".join(stale),
                  file=sys.stderr)
            print("Run: python tools/generate_regions.py", file=sys.stderr)
            return 1
        print(f"OK: {len(targets)} generated region files are up to date.")
        return 0

    for path, content in targets:
        path.write_text(content, encoding="utf-8", newline="\n")
        print(f"wrote {path.relative_to(REPO_ROOT).as_posix()}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
