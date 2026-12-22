#include "settings_ui.hpp"

#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>

int main(int argc, char **argv) {
  std::filesystem::path user_dir;
  gp7::SettingsScreenOptions options;
#ifdef MP7_RECOMP_VERSION
  options.version = MP7_RECOMP_VERSION;
#else
  options.version = "dev";
#endif

  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    if (arg == "--user-dir" && i + 1 < argc) {
      user_dir = argv[++i];
    } else if (arg == "--shots" && i + 1 < argc) {
      options.screenshot_dir = argv[++i];
    } else if (arg == "--version" && i + 1 < argc) {
      options.version = argv[++i];
    } else if (arg == "--width" && i + 1 < argc) {
      options.window_width = std::stoi(argv[++i]);
    } else if (arg == "--height" && i + 1 < argc) {
      options.window_height = std::stoi(argv[++i]);
    } else if (arg == "--tab" && i + 1 < argc) {
      options.only_tab = argv[++i];
    } else if (arg == "--controls-view" && i + 1 < argc) {
      options.controls_view = argv[++i];
    } else if (arg == "--capture-row" && i + 1 < argc) {
      options.demo_capture_row = std::stoi(argv[++i]);
    } else if (arg == "--capture-slot" && i + 1 < argc) {
      options.demo_capture_slot = std::stoi(argv[++i]);
    } else if (arg == "--shot-name" && i + 1 < argc) {
      options.shot_name = argv[++i];
    } else if (arg == "--european") {
      options.show_language = true;
    } else if (arg == "--copied") {
      options.demo_copied = true;
    } else {
      std::fprintf(stderr,
                   "usage: gp7-settings-ui-demo --user-dir <dir> [--shots <dir>] [--version <ver>]"
                   " [--width <px>] [--height <px>] [--tab <name>] [--controls-view keyboard|gamepad]"
                   " [--capture-row <n>] [--capture-slot 0|1] [--shot-name <file.bmp>] [--copied] [--european]\n");
      return 2;
    }
  }

  if (user_dir.empty()) {
    std::fprintf(stderr, "missing required --user-dir <dir>\n");
    return 2;
  }

  const gp7::SettingsResult res = gp7::RunSettingsScreen(user_dir, options);
  switch (res) {
    case gp7::SettingsResult::Play:
      std::printf("[settings-demo] result=Play user_dir=%s\n", user_dir.string().c_str());
      return 0;
    case gp7::SettingsResult::Quit:
      std::printf("[settings-demo] result=Quit\n");
      return 0;
    case gp7::SettingsResult::Host:
      std::printf("[settings-demo] result=Host user_dir=%s\n", user_dir.string().c_str());
      return 0;
    case gp7::SettingsResult::Join:
      std::printf("[settings-demo] result=Join user_dir=%s\n", user_dir.string().c_str());
      return 0;
    case gp7::SettingsResult::Error:
      std::fprintf(stderr, "[settings-demo] result=Error\n");
      return 1;
  }
  return 1;
}
