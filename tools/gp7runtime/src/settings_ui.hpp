#pragma once

#include <filesystem>
#include <string>

namespace gp7 {

enum class SettingsResult {
  Play,
  Quit,
  Error,
};

struct SettingsScreenOptions {
  // Host version string displayed in the sidebar (e.g. MP7_RECOMP_VERSION).
  std::string version;
  // Optional: when non-empty, automatically renders each tab, writes BMP screenshots
  // under this directory via SDL_RenderReadPixels, saves config.ini, and returns Play.
  std::filesystem::path screenshot_dir;
};

// Opens a standalone SDL3 + Dear ImGui settings window, lets the player edit
// {user_dir}/config.ini, closes the window/renderer before returning, and returns
// Play (config saved) or Quit (cancelled).
SettingsResult RunSettingsScreen(const std::filesystem::path &user_dir,
                                 const SettingsScreenOptions &options = {});

}  // namespace gp7
