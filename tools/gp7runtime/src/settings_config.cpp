#include "settings_config.hpp"

#include "default_config.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include <string_view>

namespace gp7 {
namespace {

std::string Trim(std::string_view sv) {
  std::size_t start = 0;
  while (start < sv.size() && std::isspace(static_cast<unsigned char>(sv[start])))
    ++start;
  std::size_t end = sv.size();
  while (end > start && std::isspace(static_cast<unsigned char>(sv[end - 1])))
    --end;
  return std::string(sv.substr(start, end - start));
}

std::string Lower(std::string_view sv) {
  std::string out(sv);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

bool ParseBool(std::string_view sv, bool *out) {
  const std::string low = Lower(Trim(sv));
  if (low == "true" || low == "1" || low == "yes" || low == "on") {
    *out = true;
    return true;
  }
  if (low == "false" || low == "0" || low == "no" || low == "off") {
    *out = false;
    return true;
  }
  return false;
}

bool ParseDecimal(std::string_view sv, int min, int max, int *out) {
  if (sv.empty() || sv.size() > 9)
    return false;
  int value = 0;
  for (char c : sv) {
    if (c < '0' || c > '9')
      return false;
    value = value * 10 + (c - '0');
  }
  if (value < min || value > max)
    return false;
  *out = value;
  return true;
}

std::string NormalizeBackend(std::string_view sv) {
  const std::string low = Lower(Trim(sv));
  if (low == "vulkan")
    return "Vulkan";
  if (low == "d3d12" || low == "dx12")
    return "D3D12";
  if (low == "d3d" || low == "d3d11" || low == "dx11")
    return "D3D";
  return {};
}

bool IsOneOf(std::string_view v, std::initializer_list<std::string_view> list) {
  return std::find(list.begin(), list.end(), v) != list.end();
}

std::string_view StripUtf8Bom(std::string_view sv) {
  if (sv.size() >= 3 && static_cast<unsigned char>(sv[0]) == 0xEF &&
      static_cast<unsigned char>(sv[1]) == 0xBB && static_cast<unsigned char>(sv[2]) == 0xBF)
    return sv.substr(3);
  return sv;
}

std::string PathToUtf8(const std::filesystem::path &p) {
  const std::u8string u8 = p.u8string();
  return std::string(reinterpret_cast<const char *>(u8.data()), u8.size());
}

void ParseSettingsFromText(const std::string &text, SettingsValues &values) {
  std::istringstream in(std::string(StripUtf8Bom(text)));
  std::string line;
  std::string section;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    const std::string trimmed = Trim(line);
    if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == ';')
      continue;
    if (trimmed.front() == '[' && trimmed.back() == ']' && trimmed.size() >= 2) {
      section = Lower(Trim(trimmed.substr(1, trimmed.size() - 2)));
      continue;
    }
    const std::size_t eq = trimmed.find('=');
    if (eq == std::string::npos)
      continue;
    const std::string key = Lower(Trim(trimmed.substr(0, eq)));
    const std::string raw_val = Trim(trimmed.substr(eq + 1));
    const std::string val = Lower(raw_val);

    if (section == "video" || section.empty()) {
      if (key == "backend" || key == "graphics_backend") {
        const std::string b = NormalizeBackend(raw_val);
        if (!b.empty())
          values.backend = b;
      } else if (key == "resolution") {
        if (IsOneOf(val, {"640x528", "1280x720", "1920x1080", "2560x1440",
                          "3840x2160", "5120x2880", "auto"}))
          values.resolution = val;
      } else if (key == "fullscreen") {
        ParseBool(val, &values.fullscreen);
      } else if (key == "aspect_ratio") {
        if (val == "4:3")
          values.aspect_ratio = "auto";
        else if (IsOneOf(val, {"auto", "16:9", "stretch"}))
          values.aspect_ratio = val;
      } else if (key == "vsync") {
        ParseBool(val, &values.vsync);
      } else if (key == "frame_rate_cap") {
        if (val == "30")
          values.frame_rate_cap = 30;
        else if (val == "60")
          values.frame_rate_cap = 60;
      } else if (key == "show_fps_in_title") {
        ParseBool(val, &values.show_fps_in_title);
      } else if (key == "antialiasing") {
        if (IsOneOf(val, {"none", "msaa2", "msaa4", "msaa8", "ssaa2", "ssaa4", "ssaa8"}))
          values.antialiasing = val;
      } else if (key == "anisotropic_filtering") {
        if (IsOneOf(val, {"default", "2x", "4x", "8x", "16x"}))
          values.anisotropic_filtering = val;
      } else if (key == "scaling_filter") {
        if (IsOneOf(val, {"default", "bilinear", "bicubic", "sharp_bilinear", "area"}))
          values.scaling_filter = val;
      } else if (key == "shader_mode") {
        if (val == "hybrid" || val == "async_skip")
          values.shader_mode = val;
      }
    } else if (section == "audio") {
      if (key == "volume") {
        try {
          std::size_t pos = 0;
          const int parsed = std::stoi(raw_val, &pos);
          if (pos == raw_val.size())
            values.audio_volume = std::clamp(parsed, 0, 100);
        } catch (...) {
        }
      } else if (key == "mute") {
        ParseBool(val, &values.audio_mute);
      } else if (key == "microphone") {
        ParseBool(val, &values.audio_microphone);
      }
    } else if (section == "netplay") {
      if (key == "nickname") {
        if (IsValidNetplayNickname(raw_val))
          values.netplay_nickname = raw_val;
      } else if (key == "address") {
        if (IsValidNetplayAddress(raw_val))
          values.netplay_address = raw_val;
      } else if (key == "port") {
        int port = 0;
        if (ParseDecimal(raw_val, 1, 65535, &port))
          values.netplay_port = port;
      } else if (key == "buffer") {
        if (IsValidNetplayBuffer(val))
          values.netplay_buffer = val;
      }
    } else if (section == "game") {
      if (key == "language" && ConsoleLanguage(val) >= 0)
        values.language = val;
    } else if (section == "setup") {
      if (key == "compile_mode") {
        if (val == "play" || val == "first")
          values.compile_mode = val;
        else
          values.compile_mode = "play";
      }
    } else if (section == "ui") {
      if (key == "settings_at_start") {
        ParseBool(val, &values.settings_at_start);
      }
    } else if (section == "controls") {
      if (key == "eight_controller_mode") {
        ParseBool(val, &values.eight_controller_mode);
      }
    } else if (section == "randomizer") {
      if (key == "enabled") {
        ParseBool(val, &values.randomizer_enabled);
      } else if (key == "seed") {
        try {
          std::size_t pos = 0;
          const unsigned long long parsed = std::stoull(raw_val, &pos);
          if (pos == raw_val.size() && parsed <= 0xFFFFFFFFull)
            values.randomizer_seed = parsed == 0 ? 1u : static_cast<std::uint32_t>(parsed);
        } catch (...) {
        }
      } else if (key == "shuffle_minigames") {
        ParseBool(val, &values.randomizer_shuffle_minigames);
      } else if (key == "shuffle_board_spaces") {
        ParseBool(val, &values.randomizer_shuffle_board_spaces);
      } else if (key == "randomize_orb_prices") {
        ParseBool(val, &values.randomizer_randomize_orb_prices);
      } else if (key == "randomize_starting_coins") {
        ParseBool(val, &values.randomizer_randomize_starting_coins);
      }
    }
  }
}

std::vector<std::string> SplitLines(std::string_view text) {
  std::vector<std::string> lines;
  std::size_t pos = 0;
  while (pos < text.size()) {
    const std::size_t nl = text.find('\n', pos);
    if (nl == std::string_view::npos) {
      std::string line(text.substr(pos));
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      lines.push_back(std::move(line));
      break;
    }
    std::string line(text.substr(pos, nl - pos));
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    lines.push_back(std::move(line));
    pos = nl + 1;
  }
  return lines;
}

}  // namespace

int ConsoleLanguage(std::string_view language) {
  constexpr std::string_view kLanguages[] = {"english", "german", "french", "spanish", "italian"};
  for (int i = 0; i < 5; ++i)
    if (language == kLanguages[i])
      return i;
  return -1;
}

bool IsValidNetplayAddress(std::string_view address) {
  if (address.empty() || address.size() > 253)
    return false;
  return std::all_of(address.begin(), address.end(), [](unsigned char c) {
    return std::isalnum(c) || c == '.' || c == '-' || c == '_';
  });
}

bool IsValidNetplayNickname(std::string_view nickname) {
  if (nickname.empty() || nickname.size() > 30)
    return false;
  if (std::isspace(static_cast<unsigned char>(nickname.front())) ||
      std::isspace(static_cast<unsigned char>(nickname.back())))
    return false;
  return std::all_of(nickname.begin(), nickname.end(),
                     [](unsigned char c) { return c >= 0x20 && c < 0x7f; });
}

bool IsValidNetplayBuffer(std::string_view buffer) {
  int frames = 0;
  return buffer == "auto" || ParseDecimal(buffer, 1, 20, &frames);
}

bool ParseHostAddress(std::string_view text, std::string *address, int *port) {
  const std::string trimmed = Trim(text);
  const std::size_t colon = trimmed.rfind(':');
  std::string host = colon == std::string::npos ? trimmed : trimmed.substr(0, colon);
  int parsed_port = 0;
  if (colon != std::string::npos && !ParseDecimal(trimmed.substr(colon + 1), 1, 65535, &parsed_port))
    return false;
  if (!IsValidNetplayAddress(host))
    return false;
  if (address)
    *address = std::move(host);
  if (port)
    *port = parsed_port;
  return true;
}

SettingsValues DefaultSettingsValues() {
  SettingsValues values;
  ParseSettingsFromText(kDefaultConfigIni, values);
  return values;
}

void ApplyPerformancePreset(SettingsValues &values, PerformancePreset preset) {
  switch (preset) {
    case PerformancePreset::LowEnd:
      values.resolution = "640x528";
      values.antialiasing = "none";
      values.anisotropic_filtering = "default";
      values.frame_rate_cap = 60;  // a cap of 30 skips frames on screen, not CPU work
      values.shader_mode = "hybrid";
      break;
    case PerformancePreset::Balanced: {
      const SettingsValues def = DefaultSettingsValues();
      values.resolution = def.resolution;
      values.antialiasing = def.antialiasing;
      values.anisotropic_filtering = def.anisotropic_filtering;
      values.frame_rate_cap = def.frame_rate_cap;
      values.shader_mode = def.shader_mode;
      values.scaling_filter = def.scaling_filter;
      break;
    }
    case PerformancePreset::High:
      values.resolution = "2560x1440";
      values.antialiasing = "msaa4";
      values.anisotropic_filtering = "16x";
      values.frame_rate_cap = 60;
      values.shader_mode = "hybrid";
      break;
    case PerformancePreset::Ultra:
      values.resolution = "3840x2160";
      values.antialiasing = "msaa8";
      values.anisotropic_filtering = "16x";
      values.frame_rate_cap = 60;
      values.shader_mode = "hybrid";
      break;
  }
}

std::optional<PerformancePreset> DetectPerformancePreset(const SettingsValues &values) {
  if (values.resolution == "640x528" && values.antialiasing == "none" &&
      values.anisotropic_filtering == "default" && values.frame_rate_cap == 60 &&
      values.shader_mode == "hybrid") {
    return PerformancePreset::LowEnd;
  }
  const SettingsValues def = DefaultSettingsValues();
  if (values.resolution == def.resolution && values.antialiasing == def.antialiasing &&
      values.anisotropic_filtering == def.anisotropic_filtering &&
      values.frame_rate_cap == def.frame_rate_cap &&
      values.shader_mode == def.shader_mode &&
      values.scaling_filter == def.scaling_filter) {
    return PerformancePreset::Balanced;
  }
  if (values.resolution == "2560x1440" && values.antialiasing == "msaa4" &&
      values.anisotropic_filtering == "16x" && values.frame_rate_cap == 60 &&
      values.shader_mode == "hybrid") {
    return PerformancePreset::High;
  }
  if (values.resolution == "3840x2160" && values.antialiasing == "msaa8" &&
      values.anisotropic_filtering == "16x" && values.frame_rate_cap == 60 &&
      values.shader_mode == "hybrid") {
    return PerformancePreset::Ultra;
  }
  return std::nullopt;
}

std::string ApplyIniUpdatesToText(const std::string &existing_text,
                                  const std::vector<IniUpdate> &updates) {
  std::vector<std::string> lines = SplitLines(StripUtf8Bom(existing_text));

  for (const IniUpdate &upd : updates) {
    const std::string target_sec = Lower(Trim(upd.section));
    const std::string target_key = Lower(Trim(upd.key));
    const std::string replacement = upd.key + "=" + upd.value;

    std::string cur_sec;
    bool section_found = false;
    bool key_updated = false;
    std::size_t section_last_content_line = 0;

    for (std::size_t i = 0; i < lines.size(); ++i) {
      const std::string trimmed = Trim(lines[i]);
      if (trimmed.empty())
        continue;
      if (trimmed.front() == '[' && trimmed.back() == ']' && trimmed.size() >= 2) {
        cur_sec = Lower(Trim(trimmed.substr(1, trimmed.size() - 2)));
        if (cur_sec == target_sec) {
          section_found = true;
          section_last_content_line = i;
        }
        continue;
      }
      if (cur_sec == target_sec) {
        section_last_content_line = i;
        if (trimmed[0] == '#' || trimmed[0] == ';')
          continue;
        const std::size_t eq = trimmed.find('=');
        if (eq != std::string::npos) {
          const std::string k = Lower(Trim(trimmed.substr(0, eq)));
          if (k == target_key) {
            lines[i] = replacement;
            key_updated = true;
            break;
          }
        }
      }
    }

    if (key_updated)
      continue;

    if (section_found) {
      lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(section_last_content_line + 1),
                   replacement);
    } else {
      if (!lines.empty() && !Trim(lines.back()).empty())
        lines.emplace_back();
      lines.push_back("[" + upd.section + "]");
      lines.push_back(replacement);
    }
  }

  std::string out;
  for (const std::string &l : lines) {
    out += l;
    out += '\n';
  }
  return out;
}

bool UpdateIniFileAtomic(const std::filesystem::path &ini_path,
                         const std::vector<IniUpdate> &updates,
                         const std::string &fallback_template,
                         std::string *error) {
  namespace fs = std::filesystem;
  std::error_code ec;
  if (ini_path.has_parent_path()) {
    fs::create_directories(ini_path.parent_path(), ec);
    if (ec) {
      if (error)
        *error = "could not create directory: " + ec.message();
      return false;
    }
  }

  std::string base_text;
  if (fs::is_regular_file(ini_path, ec)) {
    std::ifstream in(ini_path, std::ios::binary);
    if (!in) {
      if (error)
        *error = "could not read " + PathToUtf8(ini_path);
      return false;
    }
    base_text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  } else {
    base_text = fallback_template;
  }

  const std::string final_text = ApplyIniUpdatesToText(base_text, updates);

  fs::path tmp_path = ini_path;
  tmp_path += ".tmp";
  {
    std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
    out.write(final_text.data(), static_cast<std::streamsize>(final_text.size()));
    out.flush();
    if (!out.good()) {
      if (error)
        *error = "could not write " + PathToUtf8(tmp_path);
      fs::remove(tmp_path, ec);
      return false;
    }
  }

  fs::rename(tmp_path, ini_path, ec);
  if (ec) {
    if (error)
      *error = "could not replace " + PathToUtf8(ini_path) + ": " + ec.message();
    fs::remove(tmp_path, ec);
    return false;
  }
  return true;
}

SettingsValues LoadSettingsFromUserDir(const std::filesystem::path &user_dir,
                                       std::string *error) {
  namespace fs = std::filesystem;
  SettingsValues values = DefaultSettingsValues();
  const fs::path ini_path = user_dir / "config.ini";
  std::error_code ec;
  if (!fs::is_regular_file(ini_path, ec))
    return values;
  std::ifstream in(ini_path, std::ios::binary);
  if (!in) {
    if (error)
      *error = "could not open " + PathToUtf8(ini_path);
    return values;
  }
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  ParseSettingsFromText(text, values);
  return values;
}

bool SaveSettingsToUserDir(const std::filesystem::path &user_dir,
                           const SettingsValues &values,
                           std::string *error) {
  const std::vector<IniUpdate> updates = {
      {"Video", "resolution", values.resolution},
      {"Video", "backend", values.backend},
      {"Video", "fullscreen", values.fullscreen ? "true" : "false"},
      {"Video", "show_fps_in_title", values.show_fps_in_title ? "true" : "false"},
      {"Video", "vsync", values.vsync ? "true" : "false"},
      {"Video", "frame_rate_cap", values.frame_rate_cap == 30 ? "30" : "60"},
      {"Video", "shader_mode", values.shader_mode},
      {"Video", "aspect_ratio", values.aspect_ratio},
      {"Video", "antialiasing", values.antialiasing},
      {"Video", "anisotropic_filtering", values.anisotropic_filtering},
      {"Video", "scaling_filter", values.scaling_filter},
      {"Audio", "volume", std::to_string(std::clamp(values.audio_volume, 0, 100))},
      {"Audio", "mute", values.audio_mute ? "true" : "false"},
      {"Audio", "microphone", values.audio_microphone ? "true" : "false"},
      {"Game", "language", values.language},
      {"Setup", "compile_mode", values.compile_mode == "first" ? "first" : "play"},
      {"UI", "settings_at_start", values.settings_at_start ? "true" : "false"},
      {"Controls", "eight_controller_mode", values.eight_controller_mode ? "true" : "false"},
      {"Randomizer", "enabled", values.randomizer_enabled ? "true" : "false"},
      {"Randomizer", "seed", std::to_string(values.randomizer_seed == 0 ? 1u : values.randomizer_seed)},
      {"Randomizer", "shuffle_minigames", values.randomizer_shuffle_minigames ? "true" : "false"},
      {"Randomizer", "shuffle_board_spaces", values.randomizer_shuffle_board_spaces ? "true" : "false"},
      {"Randomizer", "randomize_orb_prices", values.randomizer_randomize_orb_prices ? "true" : "false"},
      {"Randomizer", "randomize_starting_coins", values.randomizer_randomize_starting_coins ? "true" : "false"},
  };
  std::vector<IniUpdate> all = updates;
  // Netplay: only what config.ini's reader accepts (a bad value would stop the game from
  // starting), so an invalid entry keeps the value already in the file.
  if (IsValidNetplayNickname(values.netplay_nickname))
    all.push_back({"Netplay", "nickname", values.netplay_nickname});
  if (IsValidNetplayAddress(values.netplay_address))
    all.push_back({"Netplay", "address", values.netplay_address});
  if (values.netplay_port >= 1 && values.netplay_port <= 65535)
    all.push_back({"Netplay", "port", std::to_string(values.netplay_port)});
  if (IsValidNetplayBuffer(values.netplay_buffer))
    all.push_back({"Netplay", "buffer", values.netplay_buffer});
  return UpdateIniFileAtomic(user_dir / "config.ini", all, kDefaultConfigIni, error);
}

}  // namespace gp7
