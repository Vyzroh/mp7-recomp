// Pre-game compilation progress screen (SDL3 + Dear ImGui, matching settings_ui.cpp).
// Shown for Setup/compile_mode=first and for windowed netplay while packs are missing.
#pragma once

#include <filesystem>
#include <string>

#include "pack_manager.hpp"
#include "pack_status.hpp"

namespace gp7 {

enum class CompileResult {
  Ready,     // all packs compiled cleanly; continue to game/lobby
  StartNow,  // player chose "Start now" or "Start anyway" (never returned for netplay)
  Quit,      // player closed the window or pressed Quit / Esc / B
  Error,     // SDL or ImGui failed to open the window
};

struct CompileScreenOptions {
  std::string version;
  bool netplay = false;
  PackStatus initial_status;
  std::filesystem::path log_path;
  // Optional overrides for screenshots and tests.
  std::filesystem::path screenshot_path;
  int screenshot_after_ms = 0;
  bool screenshot_wait_failed = false;
  int window_width = 0;
  int window_height = 0;
};

// Drives `pack_manager` in Full mode until all packs are ready, the player starts early
// (offline only), or quits. Closes its SDL window before returning.
CompileResult RunCompileScreen(PackManager &pack_manager,
                               const CompileScreenOptions &options = {});

}  // namespace gp7
