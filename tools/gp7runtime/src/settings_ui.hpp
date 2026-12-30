#pragma once

#include <filesystem>
#include <optional>
#include <string>

#include "pack_status.hpp"
#include "party_input.hpp"

namespace gp7 {

enum class SettingsResult {
  Play,
  Quit,
  Error,
  // Netplay buttons of the Multiplayer tab: config.ini is saved (nickname, port, buffer and,
  // for Join, the host address) and the caller opens the netplay lobby (lobby_ui.hpp).
  // Play still starts offline.
  Host,
  Join,
};

struct SettingsScreenOptions {
  // Host version string displayed in the sidebar (e.g. MP7_RECOMP_VERSION).
  std::string version;
  // The European game: the Display tab has its language.
  bool show_language = false;
  // Optional: when non-empty, automatically renders each tab, writes BMP screenshots
  // under this directory via SDL_RenderReadPixels, saves config.ini, and returns Play.
  std::filesystem::path screenshot_dir;
  // Optional: override initial window size in logical pixels (0 uses default).
  int window_width = 0;
  int window_height = 0;
  // Optional: when auto-capturing screenshots, capture only a single tab by name
  // ("display", "quality", "audio", "controls", "multiplayer") if non-empty.
  std::string only_tab;
  // Demo/screenshot helpers: show the "keyboard" or "gamepad" bindings on the Controls tab,
  // and optionally put row `demo_capture_row` (0-based) into its "Press a key..." state.
  std::string controls_view;
  int demo_capture_row = -1;
  int demo_capture_slot = 0;
  // Single-tab screenshots: the file name to write instead of the tab's usual one.
  std::string shot_name;
  // Demo/screenshot helper: show the "Copied!" state on the Multiplayer tab's Copy invite button.
  bool demo_copied = false;
  // Optional: path to MP7RecompPrepare (or test fake builder) and data dir for async --pack-status.
  std::filesystem::path prepare_exe;
  std::filesystem::path data_dir;
  int max_pack_jobs = 0;
  // Demo/screenshot helpers: fixed pack status (skips spawning prepare_exe), open (i) popup,
  // or open the Multiplayer "compile before multiplayer" modal.
  std::optional<PackStatus> demo_pack_status;
  bool demo_info_open = false;
  bool demo_multiplayer_modal = false;
  // Optional: pre-set the 8-Controller Split Mode toggle (e.g. when --8p / --no-8p was passed on CLI).
  std::optional<bool> initial_eight_controller_mode;
  // Optional: when non-null, RunSettingsScreen writes the configured 8-controller seat assignments
  // here on Play, Host, or Join (and keeps SDL_INIT_GAMEPAD alive so SDL_JoystickIDs stay valid).
  party::Seats *out_party_seats = nullptr;
};

// Opens a standalone SDL3 + Dear ImGui settings window, lets the player edit
// {user_dir}/config.ini, closes the window/renderer before returning, and returns
// Play (config saved), Host or Join (config saved), or Quit (cancelled).
SettingsResult RunSettingsScreen(const std::filesystem::path &user_dir,
                                 const SettingsScreenOptions &options = {});

}  // namespace gp7
