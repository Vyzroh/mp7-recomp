#pragma once

#include <algorithm>
#include <array>
#include <deque>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "core.hpp"
#include "mp7_host.hpp"
#include "mp7_start_at_core.hpp"
#include "window_sdl.hpp"

namespace gp7 {

class NativeHost final : public mp7::host::Host {
public:
  // `user` is the user folder (for GC/SRAM.raw); empty for the defaults.
  NativeHost(Core &core, const std::filesystem::path &user);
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
  // --automation-dir, the part the batch script uses: status.txt with
  // present_count (VI fields), and commands/*.txt with command=stop or
  // command=screenshot + path=. Handled every 30 fields.
  void SetAutomation(const std::filesystem::path &folder);
  // --start-at: the overlay menu starts `target` (tools/mp7_start_at_core.hpp).
  void StartAt(const std::string &target, int humans);
  // False if --start-at was given and its target wasn't reached.
  bool StartAtReached() const { return !m_start_at || m_start_at->Reached(); }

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

  bool NetplayActive() override { return false; }
  void UpdateInput() override {}
  GCPadStatus PadStatus(u32 port, bool with_replay) override;
  void Rumble(u32, bool) override {}
  void DetachSerialDevice(u32) override {}

  bool MicrophoneInSlotB() override { return false; }
  bool MicButton(u32) override { return false; }
  bool OpenMic(u32, u32, MicSink, void *) override { return false; }
  void CloseMic() override {}

  // Slot A is a folder of save files, <user>/GC/USA/Card A/, as the runner's
  // default; without a user folder there is no card.
  bool SlotAIsGciFolder() override { return !m_user.empty(); }
  std::string GciFolder() override { return (m_user / "GC" / "USA" / "Card A").string() + '/'; }
  int MemoryCardSizeSetting() override { return 4; }
  bool SaveDataWritable() override { return !m_user.empty(); }
  bool GciFolderCurrentGameOnly() override { return true; }
  FlashId CardFlashId() override {
    FlashId id{};  // the first flash ID of the settings memory (offset 20)
    std::copy_n(m_sram.begin() + 20, id.size(), id.begin());
    return id;
  }

  u8 *SramSettings() override { return m_sram.data(); }

private:
  struct Event {
    NativeHost *host;
    EventCallback callback;
  };
  static void OnEvent(void *context, u64, s64);

  Core &m_core;
  std::deque<Event> m_events;  // stable addresses: each is its own context
  std::array<u8, 64> m_sram{};
  std::filesystem::path m_user;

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
  std::filesystem::path m_automation;
  Window *m_window = nullptr;
  void Automate(u64 field);
  std::unique_ptr<mp7::StartAtCore> m_start_at;
  u16 m_start_buttons = 0;  // held by --start-at on port 1
  bool m_start_failed = false;
  static void OnField(void *context, u64 field);
};

// Turns on the parts in `options` that the native host has, and attaches them.
void Install(NativeHost &host, mp7::hle::Options options);

} // namespace gp7
