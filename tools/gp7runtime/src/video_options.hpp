#pragma once
// config.ini's [Video] graphics options (resolution, antialiasing, anisotropic_filtering,
// scaling_filter, vsync, shader_mode) for the renderer, mapped as the runner maps them
// (tools/mp7_run.cpp ApplyGraphicsOptions, dolphin_runtime.cpp). fullscreen, backend,
// aspect_ratio and show_fps_in_title are applied in main.cpp.
//
// All of them are host-side only: the renderer keeps EFB peeks off and EFB/XFB copies on the
// GPU, so nothing drawn reaches guest RAM and netplay stays in sync whatever each side picks.

#include <string>

#include "frontend_config.hpp"

namespace gp7 {

struct VideoOptions {
  int efb_scale = 1;                  // internal resolution: multiple of 640x528, 0 = fit the window
  unsigned int msaa = 1;              // 1 (off), 2, 4 or 8 samples
  bool ssaa = false;                  // supersample them
  int anisotropy_log2 = -1;           // 0 (1x) .. 4 (16x); -1 = the game's own
  std::string scaling_filter = "default";  // default, bilinear, bicubic, sharp_bilinear, area
  bool vsync = false;
  int frame_rate_cap = 60;            // present cap: 60 or 30; 30 shows every second field (25 on the 50 Hz
                                      // European game); the guest keeps its speed
  std::string shader_mode = "hybrid";  // hybrid or async_skip
  // --gpu / MP7_GPU: adapter index or part of its name; empty = the default adapter.
  std::string gpu;
  std::string gpu_source = "--gpu";    // what the log line names: "--gpu" or "MP7_GPU"
};

// The options a config.ini asks for. Prints one "[native] video: <key>=<value> -> <setting>"
// line per key, or "[native] config: <key>=<value> not supported, ignored".
// frame_rate_cap is config.ini's [Video] frame_rate_cap (read by settings_config): 30 or
// 60; anything else counts as 60.
VideoOptions VideoOptionsFromConfig(const moderngekko::frontend::ConfigResult &config,
                                    int frame_rate_cap = 60);

} // namespace gp7
