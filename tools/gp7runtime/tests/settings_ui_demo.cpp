#include "compile_ui.hpp"
#include "pack_manager.hpp"
#include "pack_status.hpp"
#include "settings_ui.hpp"

#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>

int main(int argc, char **argv) {
  std::filesystem::path user_dir;
  gp7::SettingsScreenOptions options;
  bool compile_screen = false;
  gp7::CompileScreenOptions compile_opts;
  std::filesystem::path prepare_exe;
  std::filesystem::path data_dir;
  gp7::PackStatus demo_status;
  bool has_demo_status = false;
#ifdef MP7_RECOMP_VERSION
  options.version = MP7_RECOMP_VERSION;
  compile_opts.version = MP7_RECOMP_VERSION;
#else
  options.version = "dev";
  compile_opts.version = "dev";
#endif

  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    if (arg == "--user-dir" && i + 1 < argc) {
      user_dir = argv[++i];
    } else if (arg == "--shots" && i + 1 < argc) {
      options.screenshot_dir = argv[++i];
    } else if (arg == "--version" && i + 1 < argc) {
      options.version = argv[++i];
      compile_opts.version = options.version;
    } else if (arg == "--width" && i + 1 < argc) {
      options.window_width = std::stoi(argv[++i]);
      compile_opts.window_width = options.window_width;
    } else if (arg == "--height" && i + 1 < argc) {
      options.window_height = std::stoi(argv[++i]);
      compile_opts.window_height = options.window_height;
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
    } else if (arg == "--pack-ready" && i + 1 < argc) {
      demo_status.ready = std::stoi(argv[++i]);
      has_demo_status = true;
    } else if (arg == "--pack-total" && i + 1 < argc) {
      demo_status.total = std::stoi(argv[++i]);
      has_demo_status = true;
    } else if (arg == "--eta-full" && i + 1 < argc) {
      demo_status.eta_full = std::stoi(argv[++i]);
      has_demo_status = true;
    } else if (arg == "--eta-bg" && i + 1 < argc) {
      demo_status.eta_background = std::stoi(argv[++i]);
      has_demo_status = true;
    } else if (arg == "--eta-minigame" && i + 1 < argc) {
      demo_status.eta_median_minigame = std::stoi(argv[++i]);
      has_demo_status = true;
    } else if (arg == "--open-info") {
      options.demo_info_open = true;
    } else if (arg == "--mp-compile-modal") {
      options.demo_multiplayer_modal = true;
    } else if (arg == "--compile-screen") {
      compile_screen = true;
    } else if (arg == "--netplay") {
      compile_opts.netplay = true;
    } else if (arg == "--prepare-exe" && i + 1 < argc) {
      prepare_exe = argv[++i];
    } else if (arg == "--data-dir" && i + 1 < argc) {
      data_dir = argv[++i];
    } else if (arg == "--log-path" && i + 1 < argc) {
      compile_opts.log_path = argv[++i];
    } else if (arg == "--shot-path" && i + 1 < argc) {
      compile_opts.screenshot_path = argv[++i];
    } else if (arg == "--shot-after-ms" && i + 1 < argc) {
      compile_opts.screenshot_after_ms = std::stoi(argv[++i]);
    } else if (arg == "--wait-failed") {
      compile_opts.screenshot_wait_failed = true;
    } else {
      std::fprintf(stderr, "unknown option: %s\n", argv[i]);
      return 2;
    }
  }

  if (has_demo_status) {
    demo_status.valid = demo_status.total > 0;
    options.demo_pack_status = demo_status;
    compile_opts.initial_status = demo_status;
  }

  if (compile_screen) {
    gp7::PackManager::Options pm_opts;
    pm_opts.prepare_exe = prepare_exe;
    pm_opts.data_dir = data_dir.empty() ? user_dir : data_dir;
    pm_opts.initial_mode = gp7::PackManager::Mode::Full;
    gp7::PackManager pm(std::move(pm_opts));
    const gp7::CompileResult res = gp7::RunCompileScreen(pm, compile_opts);
    pm.Stop();
    std::printf("[compile-demo] result=%d\n", static_cast<int>(res));
    return res == gp7::CompileResult::Error ? 1 : 0;
  }

  if (user_dir.empty()) {
    std::fprintf(stderr, "missing required --user-dir <dir>\n");
    return 2;
  }

  if (!prepare_exe.empty())
    options.prepare_exe = prepare_exe;
  if (!data_dir.empty())
    options.data_dir = data_dir;
  else
    options.data_dir = user_dir;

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
