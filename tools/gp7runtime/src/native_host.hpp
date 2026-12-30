#pragma once

#include <map>
#include <algorithm>
#include <array>
#include <chrono>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "achievements.hpp"
#include "cheats.hpp"
#include "core.hpp"
#include "mp7_host.hpp"
#include "mp7_region.hpp"
#include "mp7_start_at_core.hpp"
#include "mic_cubeb.hpp"
#include "netplay.hpp"
#include "randomizer.hpp"
#include "save_paths.hpp"
#include "window_sdl.hpp"

namespace gp7 {

class NativeHost final : public mp7::host::Host {
public:
  // `save_root` is the folder holding GC/ (USA/Card A, SRAM.raw, Backups); empty for no card.
  // The files are the active region's (mp7::SetActiveRegion before this).
  NativeHost(Core &core, const std::filesystem::path &save_root);
  ~NativeHost() override;
  Core &GetCore() { return m_core; }
  // The pad lines and "end" of a replay script (tests/replay); the other lines
  // are left to the runner. False, with `error`, if it can't be read.
  bool LoadScript(const std::filesystem::path &script, std::string *error);
  // Saves a picture (the next presented frame) as a PNG at the path; used for the
  // script's "shot <name>" lines (as <shots>/<name>.png) and automation.
  void SetShot(void (*shot)(const std::string &path), std::string shots_folder) {
    m_shot = shot;
    m_shots_folder = std::move(shots_folder);
  }
  // Live input and the window's events at every VI field; closing the window
  // stops the run.
  void SetWindow(Window *window);
  // Slot B: Device opens the default recording device when the game starts the
  // microphone; TestWav (MP7_MIC_TEST_WAV) plugs it in without a device. Off in netplay
  // (the sound isn't sent to the other players).
  enum class Mic { Off, TestWav, Device };
  void SetMicrophone(Mic mic) { m_mic_mode = mic; }
  // In a window: F12 saves a PNG as <folder>/<date time>.png through SetShot's
  // callback; the title shows the field rate; `resized` is called after a size or
  // fullscreen change (the renderer needs to know).
  void SetWindowExtras(std::filesystem::path screenshot_folder, bool show_fps, void (*resized)(),
                       void (*toggle_overlay)() = nullptr) {
    m_screenshot_folder = std::move(screenshot_folder);
    m_show_fps = show_fps;
    m_resized = resized;
    m_toggle_overlay = toggle_overlay;
  }
  // --automation-dir, the part the batch script uses: status.txt with
  // present_count (VI fields), and commands/*.txt with command=stop or
  // command=screenshot + path=. Handled every 30 fields.
  void SetAutomation(const std::filesystem::path &folder);
  // --start-at: the overlay menu starts `target` (tools/mp7_start_at_core.hpp).
  void StartAt(const std::string &target, int humans);
  // False if --start-at was given and its target wasn't reached.
  bool StartAtReached() const { return !m_start_at || m_start_at->Reached(); }

  // Recomp Achievements (not in netplay; a no-op without RL_SESSION). Call once, before
  // Run; the library is polled at every VI field and stopped by ShutdownAchievements().
  bool StartAchievements() {
    return m_achievements.Start(m_core.Ram(), m_core.RamSize(), m_start_at ? "start-at" : nullptr,
                                m_cheats && m_cheats->Any() ? "cheats" : nullptr,
                                m_randomizer && m_randomizer->Config().enabled ? "randomizer" : nullptr);
  }
  // The field length of the picture mode the game runs in, from the VI (ViFieldCycles), for the
  // pace of a netplay window. Without it, 59.94 fields a second.
  void SetFieldCycles(std::function<u64()> cycles) { m_field_cycles = std::move(cycles); }
  // The console's language setting (the European game reads it), with the checksums the
  // console expects. 0 English, 1 German, 2 French, 3 Spanish, 4 Italian.
  void SetLanguage(u8 language);
  // Player cheat codes (cheats.hpp), applied first at every VI field. Null for none.
  void SetCheats(cheats::Engine *engine) {
    m_cheats = engine;
    m_core.SetFieldHook(OnField, this);
  }
  // Runtime randomizer (randomizer.hpp), applied at every VI field alongside cheats. Null for none.
  void SetRandomizer(Randomizer *randomizer) {
    m_randomizer = randomizer;
    m_core.SetFieldHook(OnField, this);
  }
  void ShutdownAchievements() { m_achievements.Shutdown(); }
  void MarkCasual(const char *reason) { m_achievements.MarkCasual(reason); }

  // Save-state helpers.
  void RestoreSram(const std::array<u8, 64> &sram) {
    m_sram = sram;
    m_sram_dirty = false;
  }
  void OnStateLoaded();
  void ShowStatusMessage(const std::string &message);
  void SetStateSlotCallback(std::function<void(int slot, bool save)> cb) {
    m_state_slot_cb = std::move(cb);
  }
  void SetFieldTrigger(std::function<void(u64 field)> cb) {
    m_field_trigger = std::move(cb);
    m_core.SetFieldHook(OnField, this);
  }

  u8 *Ram() override { return m_core.Ram(); }
  u32 RamSize() override { return m_core.RamSize(); }
  u64 Ticks() override { return m_core.Cycles(); }
  u32 TicksPerSecond() override { return Machine::kCyclesPerSecond; }
  void Throttle() override {}  // pacing happens at VI fields

  int RegisterEvent(const char *name, EventCallback callback) override;
  void ScheduleEvent(int event, s64 cycles_from_now) override;
  void RemoveEvent(int event) override;

  void SetInterrupt(mp7::host::Interrupt cause, bool pending) override {
    m_core.SetInterrupt(static_cast<u32>(cause), pending);
  }
  void TapResetButton() override;
  void ExecutableReloaded() override;

  // --netplay-host/--netplay-join (netplay.hpp): the pads come from the lockstep
  // exchange; the pad replacements stay on (no serial-interface model here).
  void SetNetplay(Netplay *netplay);
  bool NetplayActive() override { return m_netplay != nullptr; }
  bool PadsThroughSerialInterface() override { return false; }
  void UpdateInput() override {}
  GCPadStatus PadStatus(u32 port, bool with_replay) override;
  void Rumble(u32 port, bool on) override;
  void DetachSerialDevice(u32) override {}

  bool MicrophoneInSlotB() override { return m_mic_mode != Mic::Off && !m_netplay; }
  bool MicButton(u32) override { return m_window && m_window->MicButton(); }
  bool OpenMic(u32 rate, u32 frames, MicSink sink, void *user) override {
    if (m_mic_mode != Mic::Device || m_netplay)
      return false;
    m_mic = OpenCubebMic(rate, frames, sink, user);
    return m_mic != nullptr;
  }
  void CloseMic() override { m_mic.reset(); }

  // Slot A is a folder of save files, <save_root>/GC/USA/Card A/ (EUR, JAP), as the runner's
  // default; without a save root there is no card.
  bool SlotAIsGciFolder() override { return !m_save_root.empty(); }
  std::filesystem::path GciFolderPath() const {
    return m_card_folder.empty() ? m_save_root / "GC" / m_save_region.folder / "Card A" : m_card_folder;
  }
  std::string GciFolder() override {
    return PathToUtf8(GciFolderPath()) + '/';
  }
  // Netplay save sync (card_sync.hpp): the joiner plays on a session copy of the host's
  // card in `folder` (its own Card A is left alone) and with the host's settings memory.
  void UseCardFolder(std::filesystem::path folder) { m_card_folder = std::move(folder); }
  void SetSram(const std::array<u8, 64> &sram) {
    m_sram = sram;
    m_sram_writable = false;  // netplay joiner uses host's SRAM; never overwrite local SRAM.raw
  }
  const std::array<u8, 64> &Sram() const { return m_sram; }
  int MemoryCardSizeSetting() override { return 4; }
  bool SaveDataWritable() override { return !m_save_root.empty(); }
  bool GciFolderCurrentGameOnly() override { return true; }
  FlashId CardFlashId() override {
    FlashId id{};  // the first flash ID of the settings memory (offset 20)
    std::copy_n(m_sram.begin() + 20, id.size(), id.begin());
    return id;
  }
  void BackupSavesBeforeWrite() override;

  u8 *SramSettings() override { return m_sram.data(); }
  void OnSramWritten() override;
  // Flushes pending SRAM changes to <save_root>/GC/SRAM.raw (called at clean exit).
  void FlushSram();

private:
  struct Event {
    NativeHost *host;
    EventCallback callback;
  };
  static void OnEvent(void *context, u64, s64);
  static void OnResetRelease(void *context, u64, s64);

  Core &m_core;
  std::deque<Event> m_events;  // stable addresses: each is its own context
  std::array<u8, 4> m_sram_prefix{};
  std::array<u8, 64> m_sram{};
  bool m_sram_dirty = false;
  bool m_sram_writable = true;
  std::chrono::steady_clock::time_point m_last_sram_write{};
  std::filesystem::path m_save_root;
  SaveRegion m_save_region{mp7::ActiveRegion().save_folder, mp7::ActiveRegion().game_code};
  std::filesystem::path m_card_folder;  // netplay joiner: the session copy; empty: Card A

  struct Press {
    u64 begin = 0, end = 0;
    u32 port = 0;
    std::vector<std::pair<std::string, double>> controls;
  };
  std::vector<Press> m_presses;
  u64 m_script_end = 0;
  std::vector<std::pair<u64, std::string>> m_shots;
  void (*m_shot)(const std::string &) = nullptr;
  std::string m_shots_folder;
  std::map<std::string, int> m_empty_command_checks;  // automation files that read as empty
  std::filesystem::path m_automation;
  Window *m_window = nullptr;
  Mic m_mic_mode = Mic::Off;
  std::unique_ptr<MicInput> m_mic;
  std::filesystem::path m_screenshot_folder;
  bool m_show_fps = false;
  std::string m_last_shot_stem;
  int m_shot_serial = 0;
  void (*m_resized)() = nullptr;
  void (*m_toggle_overlay)() = nullptr;
  std::chrono::steady_clock::time_point m_fps_start;
  u64 m_fps_field = 0;
  std::chrono::steady_clock::time_point m_status_until{};
  std::function<void(int slot, bool save)> m_state_slot_cb;
  std::function<void(u64 field)> m_field_trigger;
  void WindowExtras(u64 field);
  void Automate(u64 field);
  std::unique_ptr<mp7::StartAtCore> m_start_at;
  u16 m_start_buttons = 0;  // held by --start-at on port 1
  bool m_start_failed = false;
  Achievements m_achievements;
  cheats::Engine *m_cheats = nullptr;
  Randomizer *m_randomizer = nullptr;
  static void OnField(void *context, u64 field);
  // This side's pad at a local port for a field: window, replay script.
  GCPadStatus LocalPad(u32 port, u64 field);
  Netplay *m_netplay = nullptr;
  u64 m_poke_field = 0;  // GP7_NETPLAY_TEST_POKE: change one RAM byte at that field
  bool m_pace_started = false;
  std::chrono::steady_clock::time_point m_pace_start;
  std::function<u64()> m_field_cycles;
  u64 m_pace_field = 0;                    // the last field counted in m_pace_elapsed
  std::chrono::nanoseconds m_pace_elapsed{};  // the game's time up to that field
};

// Turns on the parts in `options` that the native host has, and attaches them.
void Install(NativeHost &host, mp7::hle::Options options);

} // namespace gp7
