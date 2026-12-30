#include "settings_config.hpp"

#include "default_config.hpp"
#include "local_addresses.hpp"
#include "pack_status.hpp"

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
  CHECK(def.compile_mode == "play");
  CHECK(def.settings_at_start == true);
  CHECK(def.eight_controller_mode == false);
  CHECK(def.randomizer_enabled == false);
  CHECK(def.randomizer_seed == 12345u);
  CHECK(def.randomizer_shuffle_minigames == true);
  CHECK(def.randomizer_shuffle_board_spaces == true);
  CHECK(def.randomizer_randomize_orb_prices == true);
  CHECK(def.randomizer_randomize_starting_coins == false);
  CHECK(gp7::DetectPerformancePreset(def) == gp7::PerformancePreset::Balanced);

  gp7::SettingsValues v = def;
  gp7::ApplyPerformancePreset(v, gp7::PerformancePreset::LowEnd);
  CHECK(v.resolution == "640x528");
  CHECK(v.antialiasing == "none");
  CHECK(v.anisotropic_filtering == "default");
  CHECK(v.frame_rate_cap == 60);
  CHECK(v.shader_mode == "hybrid");
  CHECK(gp7::DetectPerformancePreset(v) == gp7::PerformancePreset::LowEnd);

  gp7::ApplyPerformancePreset(v, gp7::PerformancePreset::High);
  CHECK(v.resolution == "2560x1440");
  CHECK(v.antialiasing == "msaa4");
  CHECK(v.anisotropic_filtering == "16x");
  CHECK(v.frame_rate_cap == 60);
  CHECK(v.shader_mode == "hybrid");
  CHECK(gp7::DetectPerformancePreset(v) == gp7::PerformancePreset::High);

  // Tweaking one field after High turns it into Custom (nullopt).
  v.anisotropic_filtering = "8x";
  CHECK(!gp7::DetectPerformancePreset(v).has_value());

  gp7::ApplyPerformancePreset(v, gp7::PerformancePreset::Ultra);
  CHECK(v.resolution == "3840x2160");
  CHECK(v.antialiasing == "msaa8");
  CHECK(v.anisotropic_filtering == "16x");
  CHECK(v.frame_rate_cap == 60);
  CHECK(v.shader_mode == "hybrid");
  CHECK(gp7::DetectPerformancePreset(v) == gp7::PerformancePreset::Ultra);

  // Tweaking any preset-controlled field after Ultra turns it into Custom (nullopt).
  v.antialiasing = "msaa4";
  CHECK(!gp7::DetectPerformancePreset(v).has_value());
  gp7::ApplyPerformancePreset(v, gp7::PerformancePreset::Ultra);
  v.resolution = "2560x1440";
  CHECK(!gp7::DetectPerformancePreset(v).has_value());
  gp7::ApplyPerformancePreset(v, gp7::PerformancePreset::Ultra);
  v.frame_rate_cap = 30;
  CHECK(!gp7::DetectPerformancePreset(v).has_value());
  gp7::ApplyPerformancePreset(v, gp7::PerformancePreset::Ultra);
  v.shader_mode = "async_skip";
  CHECK(!gp7::DetectPerformancePreset(v).has_value());

  // Changing a non-preset field keeps the preset highlighted.
  gp7::ApplyPerformancePreset(v, gp7::PerformancePreset::Ultra);
  v.backend = "D3D12";
  v.audio_volume = 40;
  v.show_fps_in_title = true;
  CHECK(gp7::DetectPerformancePreset(v) == gp7::PerformancePreset::Ultra);

  // Balanced also detects changes to scaling_filter.
  v = def;
  CHECK(gp7::DetectPerformancePreset(v) == gp7::PerformancePreset::Balanced);
  v.scaling_filter = "bicubic";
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
           "enabled=true\n"
           "[Game]\n"
           "language=Klingon\n"
           "[Setup]\n"
           "compile_mode=invalid_mode\n";
  }
  CHECK(gp7::ConsoleLanguage("english") == 0 && gp7::ConsoleLanguage("german") == 1 &&
        gp7::ConsoleLanguage("french") == 2 && gp7::ConsoleLanguage("spanish") == 3 &&
        gp7::ConsoleLanguage("italian") == 4 && gp7::ConsoleLanguage("japanese") == -1);

  std::string err;
  gp7::SettingsValues loaded = gp7::LoadSettingsFromUserDir(temp_dir, &err);
  CHECK(err.empty());
  CHECK(loaded.backend == "D3D");  // normalized from d3d11
  CHECK(loaded.resolution == "640x528");
  CHECK(loaded.frame_rate_cap == 60);  // default when absent
  CHECK(loaded.settings_at_start == true);
  CHECK(loaded.language == "english");  // unknown: the default
  CHECK(loaded.compile_mode == "play");  // unknown: falls back to play

  loaded.language = "italian";
  loaded.compile_mode = "first";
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
  loaded.eight_controller_mode = true;
  loaded.randomizer_enabled = true;
  loaded.randomizer_seed = 987654u;
  loaded.randomizer_shuffle_minigames = false;
  loaded.randomizer_shuffle_board_spaces = true;
  loaded.randomizer_randomize_orb_prices = false;
  loaded.randomizer_randomize_starting_coins = true;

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
  CHECK(raw.find("compile_mode=first\n") != std::string::npos);
  CHECK(raw.find("settings_at_start=false\n") != std::string::npos);
  CHECK(raw.find("eight_controller_mode=true\n") != std::string::npos);
  CHECK(raw.find("[Randomizer]\n") != std::string::npos);
  CHECK(raw.find("enabled=true\n") != std::string::npos);
  CHECK(raw.find("seed=987654\n") != std::string::npos);
  CHECK(raw.find("shuffle_minigames=false\n") != std::string::npos);
  CHECK(raw.find("randomize_starting_coins=true\n") != std::string::npos);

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
  CHECK(reloaded.eight_controller_mode == true);
  CHECK(reloaded.randomizer_enabled == true);
  CHECK(reloaded.randomizer_seed == 987654u);
  CHECK(reloaded.randomizer_shuffle_minigames == false);
  CHECK(reloaded.randomizer_shuffle_board_spaces == true);
  CHECK(reloaded.randomizer_randomize_orb_prices == false);
  CHECK(reloaded.randomizer_randomize_starting_coins == true);
  CHECK(reloaded.language == "italian");
  CHECK(reloaded.compile_mode == "first");

  // Also test creating config.ini from scratch in a fresh folder.
  const fs::path fresh_dir = temp_dir / "fresh";
  CHECK(gp7::SaveSettingsToUserDir(fresh_dir, gp7::DefaultSettingsValues(), &err));
  CHECK(fs::is_regular_file(fresh_dir / "config.ini", ec));
  const std::string fresh_raw = ReadAll(fresh_dir / "config.ini");
  CHECK(fresh_raw.find("[Netplay]\n") != std::string::npos);
  CHECK(fresh_raw.find("[Core]\n") != std::string::npos);
  CHECK(fresh_raw.find("[Setup]\n") != std::string::npos);
  CHECK(fresh_raw.find("compile_mode=play\n") != std::string::npos);
  CHECK(fresh_raw.find("[UI]\n") != std::string::npos);

  fs::remove_all(temp_dir, ec);
}

void TestNetplaySettings() {
  namespace fs = std::filesystem;
  const gp7::SettingsValues def = gp7::DefaultSettingsValues();
  CHECK(def.netplay_nickname == "Player");
  CHECK(def.netplay_address == "127.0.0.1");
  CHECK(def.netplay_port == 2626);
  CHECK(def.netplay_buffer == "auto");

  CHECK(gp7::IsValidNetplayAddress("192.168.1.20"));
  CHECK(gp7::IsValidNetplayAddress("my-host_1.example.com"));
  CHECK(!gp7::IsValidNetplayAddress(""));
  CHECK(!gp7::IsValidNetplayAddress("1.2.3.4:2626"));
  CHECK(!gp7::IsValidNetplayAddress("a b"));
  CHECK(gp7::IsValidNetplayNickname("Mario"));
  CHECK(gp7::IsValidNetplayNickname("Player 1"));
  CHECK(!gp7::IsValidNetplayNickname(""));
  CHECK(!gp7::IsValidNetplayNickname("   "));
  CHECK(!gp7::IsValidNetplayNickname("\t "));
  CHECK(!gp7::IsValidNetplayNickname(" Mario"));
  CHECK(!gp7::IsValidNetplayNickname("Mario "));
  CHECK(!gp7::IsValidNetplayNickname(std::string(31, 'x')));
  CHECK(gp7::IsValidNetplayNickname(std::string(30, 'x')));
  CHECK(gp7::IsValidNetplayBuffer("auto") && gp7::IsValidNetplayBuffer("2") && gp7::IsValidNetplayBuffer("20"));
  CHECK(!gp7::IsValidNetplayBuffer("0") && !gp7::IsValidNetplayBuffer("21") && !gp7::IsValidNetplayBuffer("x"));

  std::string host;
  int port = -1;
  CHECK(gp7::ParseHostAddress("192.168.1.20", &host, &port) && host == "192.168.1.20" && port == 0);
  CHECK(gp7::ParseHostAddress("  10.0.0.5:3000 ", &host, &port) && host == "10.0.0.5" && port == 3000);
  CHECK(gp7::ParseHostAddress("friend.example.com:2626", &host, &port) && host == "friend.example.com" && port == 2626);
  CHECK(!gp7::ParseHostAddress("", &host, &port));
  CHECK(!gp7::ParseHostAddress(":2626", &host, &port));
  CHECK(!gp7::ParseHostAddress("10.0.0.5:", &host, &port));
  CHECK(!gp7::ParseHostAddress("10.0.0.5:70000", &host, &port));
  CHECK(!gp7::ParseHostAddress("10.0.0.5:0", &host, &port));
  CHECK(!gp7::ParseHostAddress("10.0.0.5:abc", &host, &port));
  CHECK(!gp7::ParseHostAddress("bad host", &host, &port));

  const fs::path dir = fs::temp_directory_path() / "gp7_settings_netplay_test";
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir, ec);
  {
    std::ofstream out(dir / "config.ini");
    out << "[Netplay]\nnickname=Luigi\naddress=10.1.2.3\nport=3333\nbuffer=6\n";
  }
  gp7::SettingsValues v = gp7::LoadSettingsFromUserDir(dir);
  CHECK(v.netplay_nickname == "Luigi" && v.netplay_address == "10.1.2.3" && v.netplay_port == 3333 &&
        v.netplay_buffer == "6");
  {
    std::ofstream out(dir / "config.ini");
    out << "[Netplay]\nnickname=\naddress=bad:addr\nport=99999\nbuffer=40\n";
  }
  v = gp7::LoadSettingsFromUserDir(dir);  // invalid values fall back to the defaults
  CHECK(v.netplay_nickname == "Player" && v.netplay_address == "127.0.0.1" && v.netplay_port == 2626 &&
        v.netplay_buffer == "auto");

  // Saving writes valid values and leaves what is in the file for invalid ones, so a typo
  // in the window can never make config.ini unreadable for the game.
  {
    std::ofstream out(dir / "config.ini");
    out << "[Netplay]\nnickname=Luigi\naddress=10.1.2.3\nport=3333\nbuffer=6\n";
  }
  v = gp7::LoadSettingsFromUserDir(dir);
  v.netplay_nickname = "Peach";
  v.netplay_address = "not valid!";
  v.netplay_port = 0;
  v.netplay_buffer = "4";
  std::string err;
  CHECK(gp7::SaveSettingsToUserDir(dir, v, &err));
  const gp7::SettingsValues r = gp7::LoadSettingsFromUserDir(dir);
  CHECK(r.netplay_nickname == "Peach" && r.netplay_address == "10.1.2.3" && r.netplay_port == 3333 &&
        r.netplay_buffer == "4");
  fs::remove_all(dir, ec);
}

std::uint32_t Ipv4(unsigned a, unsigned b, unsigned c, unsigned d) {
  return (a << 24) | (b << 16) | (c << 8) | d;
}

void TestLocalAddressesAndInvite() {
  using gp7::AdapterSample;
  using gp7::AddressKind;

  // Classification of individual samples.
  CHECK(gp7::ClassifyAdapterAddress({Ipv4(192, 168, 1, 195), "Ethernet", "Realtek PCIe GbE", false, false, true}) ==
        AddressKind::Lan);
  CHECK(gp7::ClassifyAdapterAddress({Ipv4(10, 0, 0, 42), "Wi-Fi", "Intel Wi-Fi 6E", false, false, true}) ==
        AddressKind::Lan);
  CHECK(gp7::ClassifyAdapterAddress({Ipv4(100, 101, 102, 103), "Tailscale", "Tailscale Tunnel", false, true, true}) ==
        AddressKind::Tailscale);
  CHECK(gp7::ClassifyAdapterAddress({Ipv4(100, 64, 0, 1), "Unknown", "Wintun Userspace Tunnel", false, true, true}) ==
        AddressKind::Tailscale);
  // Virtual / WSL / Hyper-V / VirtualBox / VMware / Docker / loopback / link-local / down.
  CHECK(!gp7::ClassifyAdapterAddress({Ipv4(172, 22, 240, 1), "vEthernet (WSL (Hyper-V firewall))",
                                      "Hyper-V Virtual Ethernet Adapter", false, false, true})
             .has_value());
  CHECK(!gp7::ClassifyAdapterAddress({Ipv4(192, 168, 56, 1), "Ethernet 2",
                                      "VirtualBox Host-Only Ethernet Adapter", false, false, true})
             .has_value());
  CHECK(!gp7::ClassifyAdapterAddress({Ipv4(192, 168, 100, 1), "VMware Network Adapter VMnet1",
                                      "VMware Virtual Ethernet Adapter", false, false, true})
             .has_value());
  CHECK(!gp7::ClassifyAdapterAddress({Ipv4(172, 17, 0, 1), "docker0", "Docker NAT", false, false, true}).has_value());
  CHECK(!gp7::ClassifyAdapterAddress({Ipv4(127, 0, 0, 1), "Loopback", "Loopback", true, false, true}).has_value());
  CHECK(!gp7::ClassifyAdapterAddress({Ipv4(169, 254, 10, 20), "Ethernet", "Realtek PCIe GbE", false, false, true})
             .has_value());
  CHECK(!gp7::ClassifyAdapterAddress({Ipv4(192, 168, 1, 50), "Ethernet", "Realtek PCIe GbE", false, false, false})
             .has_value());
  // Non-Tailscale tunnel is hidden.
  CHECK(!gp7::ClassifyAdapterAddress({Ipv4(10, 8, 0, 2), "VPN", "Some Tunnel", false, true, true}).has_value());

  const std::vector<AdapterSample> samples = {
      {Ipv4(172, 22, 240, 1), "vEthernet (WSL)", "Hyper-V Virtual Ethernet Adapter", false, false, true},
      {Ipv4(100, 101, 102, 103), "Tailscale", "Tailscale Tunnel", false, true, true},
      {Ipv4(192, 168, 1, 195), "Ethernet", "Realtek PCIe GbE", false, false, true},
      {Ipv4(127, 0, 0, 1), "Loopback", "Loopback", true, false, true},
      {Ipv4(192, 168, 1, 195), "Ethernet", "Duplicate", false, false, true},
  };
  const auto filtered = gp7::FilterAndSortAddresses(samples);
  CHECK(filtered.size() == 2);
  CHECK(filtered[0].ip == "192.168.1.195" && filtered[0].kind == AddressKind::Lan && filtered[0].label == "LAN");
  CHECK(filtered[1].ip == "100.101.102.103" && filtered[1].kind == AddressKind::Tailscale &&
        filtered[1].label == "Tailscale");

  // Invite formatting.
  const std::string invite = gp7::FormatNetplayInvite(filtered, 2626, "0.1.0");
  CHECK(invite.find("Mario Party 7 Recompiled netplay invite\n") == 0);
  CHECK(invite.find("Address: 192.168.1.195:2626   (LAN)\n") != std::string::npos);
  CHECK(invite.find("Tailscale: 100.101.102.103:2626\n") != std::string::npos);
  CHECK(invite.find("Internet: <your public IP>:2626") != std::string::npos);
  CHECK(invite.find("Version: 0.1.0\n") != std::string::npos);
  CHECK(invite.find("Paste this whole message into Join a party") != std::string::npos);

  // Invite with LAN only omits Tailscale line.
  const std::string lan_only = gp7::FormatNetplayInvite({filtered[0]}, 3000, "");
  CHECK(lan_only.find("Tailscale:") == std::string::npos);
  CHECK(lan_only.find("Version:") == std::string::npos);
  CHECK(lan_only.find("Address: 192.168.1.195:3000   (LAN)\n") != std::string::npos);

  // Invite parser: whole invite (prefer Tailscale vs LAN), bare ip, ip:port, garbage -> nullopt.
  CHECK(gp7::ExtractInviteAddress(invite, true, 2626) == "100.101.102.103:2626");
  CHECK(gp7::ExtractInviteAddress(invite, false, 2626) == "192.168.1.195:2626");
  CHECK(gp7::ExtractInviteAddress("192.168.1.20", false, 2626) == "192.168.1.20:2626");
  CHECK(gp7::ExtractInviteAddress("192.168.1.20", false, 0) == "192.168.1.20");
  CHECK(gp7::ExtractInviteAddress("10.0.0.5:4444", true, 2626) == "10.0.0.5:4444");
  CHECK(!gp7::ExtractInviteAddress("not an invite at all 0.1.0", true, 2626).has_value());
  CHECK(!gp7::ExtractInviteAddress("999.999.999.999:2626", false, 2626).has_value());
  CHECK(!gp7::ExtractInviteAddress("", false, 2626).has_value());
  // Unusable IPv4 addresses are skipped in favor of a usable one.
  CHECK(gp7::ExtractInviteAddress("bind 0.0.0.0 then 192.168.1.42:2626", false, 2626) == "192.168.1.42:2626");
  CHECK(!gp7::ExtractInviteAddress("0.0.0.0 255.255.255.255 127.0.0.1", false, 2626).has_value());
}

void TestUtf8BomAndNonAsciiPath() {
  namespace fs = std::filesystem;
  // BOM-prefixed config.ini parses cleanly and saving strips the BOM without duplicating [Video].
  const std::string bom_ini =
      "\xEF\xBB\xBF[Video]\n"
      "resolution=1920x1080\n"
      "backend=D3D12\n";
  const std::string updated = gp7::ApplyIniUpdatesToText(bom_ini, {{"Video", "resolution", "2560x1440"}});
  CHECK(updated.rfind("\xEF\xBB\xBF", 0) != 0);
  const std::size_t first_video = updated.find("[Video]");
  CHECK(first_video == 0);
  CHECK(updated.find("[Video]", first_video + 1) == std::string::npos);
  CHECK(updated.find("resolution=2560x1440\n") != std::string::npos);

  // Round-trip through a non-ASCII user directory (Cyrillic + accented Latin).
  const fs::path base = fs::temp_directory_path() / "gp7_settings_unicode_test";
  const fs::path unicode_dir = base / std::filesystem::path(u8"игрок_Ж_café");
  std::error_code ec;
  fs::remove_all(base, ec);
  fs::create_directories(unicode_dir, ec);
  CHECK(!ec);
  const fs::path ini_path = unicode_dir / "config.ini";
  {
    std::ofstream out(ini_path, std::ios::binary | std::ios::trunc);
    out.write(bom_ini.data(), static_cast<std::streamsize>(bom_ini.size()));
  }
  std::string err;
  gp7::SettingsValues loaded = gp7::LoadSettingsFromUserDir(unicode_dir, &err);
  CHECK(err.empty());
  CHECK(loaded.resolution == "1920x1080");
  CHECK(loaded.backend == "D3D12");
  loaded.resolution = "2560x1440";
  CHECK(gp7::SaveSettingsToUserDir(unicode_dir, loaded, &err));
  CHECK(err.empty());
  const std::string saved = ReadAll(ini_path);
  CHECK(saved.rfind("\xEF\xBB\xBF", 0) != 0);
  CHECK(saved.find("[Video]") == 0);
  CHECK(saved.find("[Video]", 1) == std::string::npos);
  CHECK(saved.find("resolution=2560x1440\n") != std::string::npos);
  fs::remove_all(base, ec);
}

void TestPackStatusParsingAndFormatting() {
  const std::string sample =
      "ready 59\r\n"
      "total 129\n"
      "missing_boards 0\n"
      "missing_minigames 70\n"
      "eta_full 720\n"
      "eta_background 2700\n"
      "eta_median_minigame 10\n"
      "eta_largest_minigame 35\n";
  const gp7::PackStatus st = gp7::ParsePackStatusOutput(sample);
  CHECK(st.valid);
  CHECK(st.ready == 59);
  CHECK(st.total == 129);
  CHECK(st.missing_boards == 0);
  CHECK(st.missing_minigames == 70);
  CHECK(st.eta_full == 720);
  CHECK(st.eta_background == 2700);
  CHECK(st.eta_median_minigame == 10);
  CHECK(st.eta_largest_minigame == 35);
  CHECK(st.HasMissing());
  CHECK(!st.AllReady());

  const gp7::PackStatus done = gp7::ParsePackStatusOutput("ready 129\ntotal 129\n");
  CHECK(done.valid);
  CHECK(done.AllReady());
  CHECK(!done.HasMissing());

  const gp7::PackStatus bad = gp7::ParsePackStatusOutput("garbage\n");
  CHECK(!bad.valid);
  CHECK(!bad.AllReady());
  CHECK(!bad.HasMissing());

  CHECK(gp7::FormatApproxTime(-1) == "not measured yet");
  CHECK(gp7::FormatApproxTime(1) == "about 1 second");
  CHECK(gp7::FormatApproxTime(10) == "about 10 seconds");
  CHECK(gp7::FormatApproxTime(43) == "about 45 seconds");
  CHECK(gp7::FormatApproxTime(720) == "about 12 minutes");
  CHECK(gp7::FormatApproxTime(2700) == "about 45 minutes");
  CHECK(gp7::FormatApproxTime(3600) == "about 1 hour");
  CHECK(gp7::FormatApproxTime(5400) == "about 1 hour 30 minutes");
}

}  // namespace

int main() {
  TestNetplaySettings();
  TestLocalAddressesAndInvite();
  TestDefaultsAndPresets();
  TestPreserveUnknownKeysAndSections();
  TestAtomicRoundTrip();
  TestUtf8BomAndNonAsciiPath();
  TestPackStatusParsingAndFormatting();
  if (g_failures == 0) {
    const auto live = gp7::LocalAddresses();
    std::printf("PASS: settings_config_test\n");
    std::printf("--- live invite on this PC ---\n%s\n------------------------------\n",
                gp7::FormatNetplayInvite(live, 2626, "dev").c_str());
    return 0;
  }
  std::fprintf(stderr, "FAILED: %d check(s)\n", g_failures);
  return 1;
}
