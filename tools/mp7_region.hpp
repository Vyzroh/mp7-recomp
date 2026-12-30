// Per-region addresses, r13 offsets, struct sizes and metadata for Mario Party 7
// (USA Rev 1 GP7E01, Europe Rev 0 GP7P01, Japan Rev 0 GP7J01).
//
// The region tables in mp7_region.cpp are generated from config/regions/*.json
// by tools/generate_regions.py (addresses and metadata only; no JSON at runtime).
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace mp7 {

struct Region {
  const char *id;           // "GP7E01", "GP7P01", "GP7J01"
  int revision;             // 1 (USA), 0 (EU/JP)
  const char *name;         // "USA", "Europe", "Japan"
  const char *save_folder;  // "USA", "EUR", "JAP"
  const char *game_code;    // "GP7E", "GP7P", "GP7J"
  bool pal;                 // true for Europe (GP7P01)
  const char *dol_sha1;

  struct Boot {
    std::uint32_t default_tv_mode;  // 0 = NTSC, 1 = PAL (EURGB60 = 5 when enabled)
    std::uint32_t gpr1;
    std::uint32_t gpr2;
    std::uint32_t gpr13;
  } boot;

  struct Disc {
    std::int32_t stop_at_next_interrupt;
    std::int32_t callback;
    std::int32_t breaking;
    std::int32_t last_command_was_read;
    std::uint32_t run_callback;
    // HLE hook addresses
    std::uint32_t dvd_interrupt_handler;
    std::uint32_t dvd_low_read;
    std::uint32_t dvd_low_seek;
    std::uint32_t dvd_low_read_disk_id;
    std::uint32_t dvd_low_stop_motor;
    std::uint32_t dvd_low_audio_stream;
    std::uint32_t dvd_low_audio_buffer_config;
    std::uint32_t dvd_low_reset;
    std::uint32_t dvd_check_disk;
  } disc;

  struct Mic {
    std::int32_t initialized;
    std::uint32_t blocks;
    std::uint32_t block_size;  // 104 in USA Rev 1, 108 in EU/JP Rev 0
    // HLE hook addresses
    std::uint32_t mic_init;
    std::uint32_t mic_probe_ex;
    std::uint32_t mic_mount_async;
    std::uint32_t mic_unmount;
    std::uint32_t mic_set_gain_async;
    std::uint32_t mic_get_button;
    std::uint32_t mic_start_async;
    std::uint32_t mic_stop_async;
    std::uint32_t mic_get_current_top;
    std::uint32_t mic_get_samples_left;
    std::uint32_t mic_get_samples;
  } mic;

  struct Pad {
    std::int32_t enabled_ports;
    std::int32_t pending_ports;
    std::int32_t sampling_rate;
    std::uint32_t origins;
    // HLE hook addresses
    std::uint32_t pad_reset;
    std::uint32_t pad_recalibrate;
    std::uint32_t pad_read;
    std::uint32_t pad_control_motor;
    std::uint32_t si_init;
    std::uint32_t si_get_type;
    std::uint32_t si_set_sampling_rate;
    std::uint32_t si_refresh_sampling_rate;
  } pad;

  struct Card {
    std::uint32_t slot;
    // HLE hook addresses
    std::uint32_t card_unlock;
    std::uint32_t card_check;
    std::uint32_t card_probe_ex;
    std::uint32_t card_mount;
    std::uint32_t card_unmount;
    std::uint32_t card_format;
    std::uint32_t card_create;
    std::uint32_t card_read;
    std::uint32_t card_write_async;
    std::uint32_t card_write;
    std::uint32_t card_delete;
    std::uint32_t card_set_status;
  } card;

  struct Time {
    std::uint32_t settings;
    std::uint32_t before_read;
    std::uint32_t after_read;
    std::uint32_t before_write;
    std::uint32_t after_write;
  } time;

  struct Restart {
    std::uint32_t after_drive_ready;
    std::uint32_t after_loader;
  } restart;

  struct Audio {
    std::int32_t dsp_initialized;
    std::array<std::int32_t, 4> dsp_task_variables;  // first, last, current, tmp
    std::int32_t ai_initialized;
    std::int32_t ai_stream_callback;
    std::int32_t ai_dma_callback;
    std::int32_t ai_callback_stack;
    std::array<std::int32_t, 5> ai_tick_counts;
    std::int32_t ar_initialized;
    std::int32_t ar_dma_callback;
    std::int32_t ar_stack_pointer;
    std::int32_t ar_stack_entries;
    std::int32_t ar_next_free;
    std::int32_t ar_size;
    std::int32_t ar_internal_size;
    std::int32_t ar_expansion_size;
    std::int32_t interrupt_table;
    std::int32_t arena_hi;
    std::uint32_t dsp_init_program;
    std::uint32_t ai_dma_handler;
    std::uint32_t ai_stream_handler;
    std::uint32_t aram_handler;
    std::uint32_t dsp_handler;
    // HLE hook addresses
    std::uint32_t ai_init_dma;
    std::uint32_t ai_init;
    std::uint32_t dsp_init;
    std::uint32_t dsp_check_mail_to_dsp;
    std::uint32_t dsp_send_mail_to_dsp;
    std::uint32_t ai_start_dma;
    std::uint32_t ai_stop_dma;
    std::uint32_t ai_get_dma_start_addr;
    std::uint32_t ar_start_dma;
    std::uint32_t ar_get_dma_status;
    std::uint32_t dsp_check_mail_from_dsp;
    std::uint32_t dsp_read_mail_from_dsp;
    std::uint32_t os_init_audio_system;
    std::uint32_t os_stop_audio_system;
    std::uint32_t ar_init;
  } audio;

  struct Core {
    std::uint32_t idle_pc;
    std::uint32_t os_disable_interrupts;
    std::uint32_t os_restore_interrupts;
    std::uint32_t dvd_get_drive_status;
    std::uint32_t dvd_get_command_block_status;
    std::uint32_t watch_loop;
    std::uint32_t watch_loop_return;
    std::uint32_t status_watch;
    std::uint32_t status_watch_lr;
    std::uint32_t status_watch_end;
    std::uint32_t wait_9c50;
    std::uint32_t wait_9c50_lr;
    std::uint32_t wait_9dac;
    std::uint32_t wait_9dac_lr;
    std::uint32_t wait_a0b4;
    std::uint32_t wait_a0b4_lr;
    std::uint32_t wait_a324;
    std::uint32_t wait_a324_lr;
    std::uint32_t status_watch_table;  // string/status table loaded in status_watch
    std::uint32_t block_wait_helper;   // helper called when block_wait_flag != 0
    std::uint32_t dummy_command_block;
    std::int32_t poll_block_wait_flag;
    std::int32_t poll_watch_callback_flag;
    std::int32_t poll_watch_last_status;
    std::int32_t poll_dvd_fatal;
    std::int32_t poll_dvd_pausing;
    std::int32_t poll_dvd_executing;
  } core;

  struct StartAt {
    std::uint32_t overlay_table;
    std::uint32_t current_overlay;
    std::uint32_t previous_overlay;
    std::uint32_t player_config;
    std::uint32_t minigame_table;
  } start_at;

  struct Randomizer {
    std::uint32_t minigame_table;
    std::uint32_t capsule_table;
    std::uint32_t space_array;
    std::uint32_t space_count;
    std::uint32_t space_group;
    std::uint32_t gw_player;
  } randomizer;

  struct RealModeSnippet {
    const char *name;
    std::uint32_t address;
    std::uint32_t size;
    const char *sha1;
    int patch_offset;  // offset of patched 16-bit value, or -1
  };
  std::array<RealModeSnippet, 4> real_mode;
};

// Returns the region table for (id, revision), or nullptr if unsupported.
const Region *FindRegion(std::string_view id, int revision);
// Returns the region table for id (matching its supported revision), or nullptr.
const Region *FindRegionById(std::string_view id);
// Active region for the current run (defaults to USA Rev 1 until SetActiveRegion is called).
const Region &ActiveRegion();
// Sets the active region; call once before Boot / Install.
void SetActiveRegion(const Region &region);
// All supported regions (USA, Europe, Japan).
const std::array<const Region *, 3> &AllRegions();

} // namespace mp7
