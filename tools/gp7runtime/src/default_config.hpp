#pragma once

namespace gp7 {

// Default config.ini written for portable installs and used by "Restore defaults"
// in the startup settings screen. Kept in sync with recomplauncher.json's
// config[0].ensure (checked by tests/test_default_config.py).
inline constexpr const char *kDefaultConfigIni =
    "[Video]\n"
    "resolution=1280x720\n"
    "backend=Vulkan\n"
    "fullscreen=true\n"
    "show_fps_in_title=false\n"
    "vsync=false\n"
    "frame_rate_cap=60\n"
    "shader_mode=hybrid\n"
    "aspect_ratio=auto\n"
    "antialiasing=none\n"
    "anisotropic_filtering=default\n"
    "scaling_filter=default\n"
    "\n"
    "[Netplay]\n"
    "nickname=Player\n"
    "address=127.0.0.1\n"
    "port=2626\n"
    "buffer=auto\n"
    "\n"
    "[Core]\n"
    "native_overlays=true\n"
    "\n"
    "[Audio]\n"
    "volume=100\n"
    "mute=false\n"
    "microphone=true\n"
    "\n"
    "[Game]\n"
    "language=english\n"
    "\n"
    "[Setup]\n"
    "compile_mode=play\n"
    "\n"
    "[UI]\n"
    "settings_at_start=true\n"
    "\n"
    "[Controls]\n"
    "eight_controller_mode=false\n";

}  // namespace gp7
