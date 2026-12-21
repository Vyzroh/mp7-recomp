#include "settings_config.hpp"

#include "default_config.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

int g_failures = 0;

void Check(bool cond, const char *msg, int line) {
  if (!cond) {
    std::fprintf(stderr, "FAIL (line %d): %s\n", line, msg);
    ++g_failures;
  }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

std::string ReadAll(const std::filesystem::path &p) {
  std::ifstream in(p, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void TestDefaultsAndPresets() {
  gp7::SettingsValues def = gp7::DefaultSettingsValues();
  CHECK(def.backend == "Vulkan");
  CHECK(def.resolution == "1280x720");
  CHECK(def.fullscreen == true);
  CHECK(def.aspect_ratio == "auto");
  CHECK(def.vsync == false);
  CHECK(def.frame_rate_cap == 60);
  CHECK(def.show_fps_in_title == false);
  CHECK(def.antialiasing == "none");
  CHECK(def.anisotropic_filtering == "default");
  CHECK(def.scaling_filter == "default");
  CHECK(def.shader_mode == "hybrid");
  CHECK(def.audio_volume == 100);
  CHECK(def.audio_mute == false);
  CHECK(def.audio_microphone == true);
  CHECK(def.settings_at_start == true);
  CHECK(gp7::DetectPerformancePreset(def) == gp7::PerformancePreset::Balanced);

  gp7::SettingsValues v = def;
  gp7::ApplyPerformancePreset(v, gp7::PerformancePreset::LowEnd);
  CHECK(v.resolution == "640x528");
  CHECK(v.antialiasing == "none");
  CHECK(v.anisotropic_filtering == "default");
  CHECK(v.frame_rate_cap == 30);
  CHECK(v.shader_mode == "async_skip");
  CHECK(gp7::DetectPerformancePreset(v) == gp7::PerformancePreset::LowEnd);

  gp7::ApplyPerformancePreset(v, gp7::PerformancePreset::High);
  CHECK(v.resolution == "2560x1440");
  CHECK(v.antialiasing == "msaa4");
  CHECK(v.anisotropic_filtering == "16x");
  CHECK(v.frame_rate_cap == 60);
  CHECK(v.shader_mode == "hybrid");
  CHECK(gp7::DetectPerformancePreset(v) == gp7::PerformancePreset::High);

  // Tweaking after a preset turns it into Custom (nullopt).
  v.antialiasing = "msaa8";
  CHECK(!gp7::DetectPerformancePreset(v).has_value());
}

void TestPreserveUnknownKeysAndSections() {
  const std::string initial =
      "# User custom comment\n"
      "[Video]\n"
      "resolution=1280x720\n"
      "custom_video_flag=42\n"
      "backend=D3D11\n"
      "\n"
      "[CustomSection]\n"
      "foo=bar\n"
      "; another comment\n"
      "baz=qux\n";

  const std::string updated = gp7::ApplyIniUpdatesToText(
      initial, {
                   {"Video", "resolution", "1920x1080"},
                   {"Video", "frame_rate_cap", "30"},
                   {"UI", "settings_at_start", "false"},
               });

  CHECK(updated.find("# User custom comment\n") != std::string::npos);
  CHECK(updated.find("resolution=1920x1080\n") != std::string::npos);
  CHECK(updated.find("custom_video_flag=42\n") != std::string::npos);
  CHECK(updated.find("frame_rate_cap=30\n") != std::string::npos);
  CHECK(updated.find("[CustomSection]\nfoo=bar\n; another comment\nbaz=qux\n") != std::string::npos);
  CHECK(updated.find("[UI]\nsettings_at_start=false\n") != std::string::npos);
}

void TestAtomicRoundTrip() {
  namespace fs = std::filesystem;
  const fs::path temp_dir = fs::temp_directory_path() / "gp7_settings_config_test";
  std::error_code ec;
  fs::remove_all(temp_dir, ec);
  fs::create_directories(temp_dir, ec);

  const fs::path ini_path = temp_dir / "config.ini";
  {
    std::ofstream out(ini_path, std::ios::binary | std::ios::trunc);
    out << "# Keep me\n"
           "[Video]\n"
           "backend=d3d11\n"
           "resolution=640x528\n"
           "extra_key=keep_value\n"
           "\n"
           "[Netplay]\n"
           "nickname=Toad\n"
           "port=7777\n"
           "\n"
           "[MyMod]\n"
           "enabled=true\n";
  }

  std::string err;
  gp7::SettingsValues loaded = gp7::LoadSettingsFromUserDir(temp_dir, &err);
  CHECK(err.empty());
  CHECK(loaded.backend == "D3D");  // normalized from d3d11
  CHECK(loaded.resolution == "640x528");
  CHECK(loaded.frame_rate_cap == 60);  // default when absent
  CHECK(loaded.settings_at_start == true);

  loaded.backend = "D3D12";
  loaded.resolution = "2560x1440";
  loaded.fullscreen = false;
  loaded.aspect_ratio = "16:9";
  loaded.vsync = true;
  loaded.frame_rate_cap = 30;
  loaded.show_fps_in_title = true;
  loaded.antialiasing = "msaa4";
  loaded.anisotropic_filtering = "16x";
  loaded.scaling_filter = "sharp_bilinear";
  loaded.shader_mode = "async_skip";
  loaded.audio_volume = 65;
  loaded.audio_mute = true;
  loaded.audio_microphone = false;
  loaded.settings_at_start = false;

  CHECK(gp7::SaveSettingsToUserDir(temp_dir, loaded, &err));
  CHECK(err.empty());
  CHECK(!fs::exists(temp_dir / "config.ini.tmp", ec));

  const std::string raw = ReadAll(ini_path);
  CHECK(raw.find("# Keep me\n") != std::string::npos);
  CHECK(raw.find("extra_key=keep_value\n") != std::string::npos);
  CHECK(raw.find("[Netplay]\nnickname=Toad\nport=7777\n") != std::string::npos);
  CHECK(raw.find("[MyMod]\nenabled=true\n") != std::string::npos);
  CHECK(raw.find("frame_rate_cap=30\n") != std::string::npos);
  CHECK(raw.find("volume=65\n") != std::string::npos);
  CHECK(raw.find("mute=true\n") != std::string::npos);
  CHECK(raw.find("microphone=false\n") != std::string::npos);
  CHECK(raw.find("settings_at_start=false\n") != std::string::npos);

  gp7::SettingsValues reloaded = gp7::LoadSettingsFromUserDir(temp_dir, &err);
  CHECK(err.empty());
  CHECK(reloaded.backend == "D3D12");
  CHECK(reloaded.resolution == "2560x1440");
  CHECK(reloaded.fullscreen == false);
  CHECK(reloaded.aspect_ratio == "16:9");
  CHECK(reloaded.vsync == true);
  CHECK(reloaded.frame_rate_cap == 30);
  CHECK(reloaded.show_fps_in_title == true);
  CHECK(reloaded.antialiasing == "msaa4");
  CHECK(reloaded.anisotropic_filtering == "16x");
  CHECK(reloaded.scaling_filter == "sharp_bilinear");
  CHECK(reloaded.shader_mode == "async_skip");
  CHECK(reloaded.audio_volume == 65);
  CHECK(reloaded.audio_mute == true);
  CHECK(reloaded.audio_microphone == false);
  CHECK(reloaded.settings_at_start == false);

  // Also test creating config.ini from scratch in a fresh folder.
  const fs::path fresh_dir = temp_dir / "fresh";
  CHECK(gp7::SaveSettingsToUserDir(fresh_dir, gp7::DefaultSettingsValues(), &err));
  CHECK(fs::is_regular_file(fresh_dir / "config.ini", ec));
  const std::string fresh_raw = ReadAll(fresh_dir / "config.ini");
  CHECK(fresh_raw.find("[Netplay]\n") != std::string::npos);
  CHECK(fresh_raw.find("[Core]\n") != std::string::npos);
  CHECK(fresh_raw.find("[UI]\n") != std::string::npos);

  fs::remove_all(temp_dir, ec);
}

}  // namespace

int main() {
  TestDefaultsAndPresets();
  TestPreserveUnknownKeysAndSections();
  TestAtomicRoundTrip();
  if (g_failures == 0) {
    std::printf("PASS: settings_config_test\n");
    return 0;
  }
  std::fprintf(stderr, "FAILED: %d check(s)\n", g_failures);
  return 1;
}
