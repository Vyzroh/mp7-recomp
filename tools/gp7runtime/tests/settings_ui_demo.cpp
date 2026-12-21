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
    } else {
      std::fprintf(stderr,
                   "usage: gp7-settings-ui-demo --user-dir <dir> [--shots <dir>] [--version <ver>]\n");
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
    case gp7::SettingsResult::Error:
      std::fprintf(stderr, "[settings-demo] result=Error\n");
      return 1;
  }
  return 1;
}
