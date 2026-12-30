#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gp7 {

enum class PerformancePreset {
  LowEnd,
  Balanced,
  High,
  Ultra,
};

struct SettingsValues {
  // [Video]
  std::string backend = "Vulkan";
  std::string resolution = "1280x720";
  bool fullscreen = true;
  std::string aspect_ratio = "auto";
  bool vsync = false;
  int frame_rate_cap = 60;  // 60 or 30
  bool show_fps_in_title = false;
  std::string antialiasing = "none";
  std::string anisotropic_filtering = "default";
  std::string scaling_filter = "default";
  std::string shader_mode = "hybrid";

  // [Audio]
  int audio_volume = 100;  // 0..100
  bool audio_mute = false;
  bool audio_microphone = true;

  // [Netplay]
  std::string netplay_nickname = "Player";
  std::string netplay_address = "127.0.0.1";
  int netplay_port = 2626;
  std::string netplay_buffer = "auto";  // "auto" or "1".."20" frames of input delay

  // [Game]
  std::string language = "english";  // the European game's: english, german, french, spanish, italian

  // [Setup]
  std::string compile_mode = "play";  // "play" (background while playing) or "first" (compile before play)

  // [UI]
  bool settings_at_start = true;

  // [Controls]
  bool eight_controller_mode = false;

  // [Randomizer]
  bool randomizer_enabled = false;
  std::uint32_t randomizer_seed = 12345;
  bool randomizer_shuffle_minigames = true;
  bool randomizer_shuffle_board_spaces = true;
  bool randomizer_randomize_orb_prices = true;
  bool randomizer_randomize_starting_coins = false;
};

constexpr int kDefaultNetplayPort = 2626;

// config.ini's Netplay/address accepts an IPv4 address or host name (letters, digits . - _).
bool IsValidNetplayAddress(std::string_view address);
// Netplay/nickname: 1 to 30 printable characters.
bool IsValidNetplayNickname(std::string_view nickname);
// Netplay/buffer: "auto" or 1 to 20.
bool IsValidNetplayBuffer(std::string_view buffer);
// What the "Join" field accepts: "address" or "address:port". `*port` is 0 when no port was
// given. False for an empty or invalid address, or a port outside 1..65535.
bool ParseHostAddress(std::string_view text, std::string *address, int *port);

// The console's number for a [Game] language (SRAM); -1 for anything else.
int ConsoleLanguage(std::string_view language);

struct IniUpdate {
  std::string section;
  std::string key;
  std::string value;
};

// Returns defaults parsed from kDefaultConfigIni.
SettingsValues DefaultSettingsValues();

// Applies a performance preset to the given settings (only touches preset fields).
void ApplyPerformancePreset(SettingsValues &values, PerformancePreset preset);

// Detects whether the current values match one of the built-in presets.
std::optional<PerformancePreset> DetectPerformancePreset(const SettingsValues &values);

// Modifies raw INI text in place: updates existing keys, inserts missing keys into
// existing sections, appends missing sections, and preserves unknown keys/comments.
std::string ApplyIniUpdatesToText(const std::string &existing_text,
                                  const std::vector<IniUpdate> &updates);

// Reads existing ini_path (or starts from fallback_template if absent), applies updates,
// and writes atomically via <ini_path>.tmp + rename.
bool UpdateIniFileAtomic(const std::filesystem::path &ini_path,
                         const std::vector<IniUpdate> &updates,
                         const std::string &fallback_template,
                         std::string *error = nullptr);

// Loads UI-managed settings from <user_dir>/config.ini, falling back to defaults for
// any missing file or missing keys.
SettingsValues LoadSettingsFromUserDir(const std::filesystem::path &user_dir,
                                       std::string *error = nullptr);

// Saves UI-managed settings to <user_dir>/config.ini atomically while preserving all
// other sections, unknown keys, and comments.
bool SaveSettingsToUserDir(const std::filesystem::path &user_dir,
                           const SettingsValues &values,
                           std::string *error = nullptr);

}  // namespace gp7
