// Save-state coordinator for MP7NativeHost: captures and restores the complete
// running machine between dispatches in Core::Run, validates every field before
// mutating live state, refuses in netplay, marks casual achievements on load,
// and reports results via OSD/window title/stderr.
#pragma once

#include <filesystem>
#include <functional>
#include <string>

#include "core.hpp"
#include "devices.hpp"
#include "native_host.hpp"
#include "savestate_format.hpp"

namespace gp7 {

class SaveStateManager {
public:
  struct Config {
    Core *core = nullptr;
    Devices *devices = nullptr;
    VideoPort *video = nullptr;
    NativeHost *host = nullptr;
    std::filesystem::path state_dir;  // {data}/StateSaves
    std::string region_id;
    std::uint8_t revision = 0;
    bool widescreen_16_9 = false;
    std::string initial_aspect = "auto";
    std::string app_version;
    std::string internal_resolution;
    std::string antialiasing;
    std::string renderer;
    std::string overlay_stamp;
    bool netplay = false;
    std::function<void(const std::string &, int)> show_osd;
  };

  explicit SaveStateManager(Config config);

  // Queues a save or load to run at the next safe point in Core::Run.
  void QueueSaveSlot(int slot);
  void QueueLoadSlot(int slot);
  void QueueSaveFile(const std::filesystem::path &path, const std::string &label = {});
  void QueueLoadFile(const std::filesystem::path &path, const std::string &label = {},
                     bool stop_on_fail = false);

  // Called by Core::Run's state hook between two dispatches.
  void RunPending();

  bool SaveToFile(const std::filesystem::path &path, std::string *error);
  bool LoadFromFile(const std::filesystem::path &path, std::string *error);

  bool LastFailed() const { return m_last_failed; }
  const std::string &LastError() const { return m_last_error; }

private:
  savestate::Header MakeExpectedHeader() const;
  savestate::Meta MakeCurrentMeta() const;
  void Notify(const std::string &message, int duration_ms = 3000);
  bool LoadFromFileImpl(const std::filesystem::path &path, int slot, const std::string &label,
                        std::string *error, bool *awaiting_confirm,
                        std::string *switched_format_note);

  struct Pending {
    bool active = false;
    bool save = false;
    bool stop_on_fail = false;
    int slot = 0;
    std::filesystem::path path;
    std::string label;
  };

  Config m_cfg;
  bool m_widescreen_16_9 = false;
  std::string m_current_aspect;
  savestate::ConfirmTracker m_confirm;
  Pending m_pending;
  bool m_last_failed = false;
  std::string m_last_error;
};

} // namespace gp7
