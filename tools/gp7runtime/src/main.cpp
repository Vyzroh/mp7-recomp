// MP7NativeHost: runs the recompiled game on the native machine, without the
// emulator core. Headless for now: no picture and no sound yet.
//
//   MP7NativeHost --game <extracted game> --module <gGP7E01_recomp.dll>
//                 (or GP7P01, GP7J01: the region comes from the game's sys/boot.bin)
//                 [--native-overlays <overlay library>] [--native-io <parts>]
//                 [--user-dir <folder>] [--seconds <guest seconds>] [--deterministic]
//                 [--rtc <seconds since 2000>] [--pace] [--watchdog <seconds>]
//                 [--no-poll-skip]  (no skip of the disc poll loops: core.cpp)
//                 [--video <Null|Vulkan|D3D12|D3D|Metal>]  (only with GP7RUNTIME_WITH_GP7VIDEO)
//                 [--start-at <overlay> [--start-players <people, default 1>]]  (as the runner's)
//                 [--gpu-thread | --no-gpu-thread]  (GPU on its own thread: the default,
//                 except with --deterministic, which always draws on the CPU thread)
//                 [--pin-threads | --no-pin-threads]  (guest and GPU thread on their own
//                 physical cores: thread_placement.hpp; on by default with --window)
//                 [--gpu <index|name part>]  (which graphics adapter; env MP7_GPU, the flag wins)
//                 [--allow-power-throttling]  (don't opt out of Windows EcoQoS; for A/B tests)
//                 [--window [--unthrottled]]  (needs --video: a window with live input, real time)
//                 [--automation-dir <folder>]  (status.txt, stop and screenshot commands)
//                 [--replay <script>]  (its pad lines and end; tests/replay)
//                 [--audio <none|cubeb|sdl>]  (with --native-io audio; none mixes without playing;
//                 sdl is an alias of cubeb: the sound goes through Cubeb, output only)
//                 [--netplay-host [<port>] | --netplay-join <address:port>]  (2 to 4 PCs in
//                 lockstep, netplay.hpp; forces --deterministic) [--netplay-delay <fields|auto>]
//                 [--netplay-check <fields between RAM checks, 60>]
//                 [--netplay-players <2-4, default 2>]  (host: start with so many PCs)
//                 [--netplay-pads <1-4>]  (this PC's controllers; default: those connected)
//                 [--netplay-lobby]  (meet in the lobby window first, lobby_ui.hpp; the
//                 host starts the party) [--netplay-lobby-script <file>]  (lobby_script.hpp)
//
// As a player's program (RecompLauncher): MP7NativeHost --game <{data}/Game> --user-dir <{data}>
// --window. With only --user-dir the game, module and overlay library are found as the
// runner does (default-game.txt or {user}/Game, {user}/StaticRecompModules), config.ini
// supplies fullscreen, backend, aspect_ratio, show_fps_in_title and the netplay port
// (command-line flags win), audio is on (--mute turns it off), F11 toggles fullscreen,
// F12 saves {user}/ScreenShots/<time>.png, and {user}/Logs/host.log tees the output.
// The microphone (slot B) is the PC's default recording device, only with --window
// and not in netplay; --no-mic takes it out. Headless runs have no microphone unless
// MP7_MIC_TEST_WAV names a WAV file, which is then the microphone's sound.
// The runner's flags --allow-interpreter, --auto-controllers, --no-mods and
// --no-fallback are accepted and ignored (the host has no interpreter and always runs
// the recompiled code).
//
// The same environment variables as the runner give comparable traces, for
// example MP7_DISC_TRACE=<file> for the disc reads.
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <string_view>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#include "audio_gp7.hpp"
#include "Common/MsgHandler.h"
#include "boot.hpp"
#include "cheats.hpp"
#include "crash_report.hpp"
#include "default_config.hpp"
#include "exit_codes.hpp"
#include "core.hpp"
#include "devices.hpp"
#include "frontend_config.hpp"
#include "host_log.hpp"
#include "session_log.hpp"
#include "lobby_script.hpp"
#include "mp7_hle.hpp"
#include "mp7_region.hpp"
#include "native_host.hpp"
#include "netplay.hpp"
#include "netplay_config.hpp"
#include "pack_manager.hpp"
#include "pack_status.hpp"
#include "randomizer.hpp"
#include "save_paths.hpp"
#include "savestate.hpp"
#include "settings_config.hpp"
#include "video_options.hpp"
#ifdef GP7RUNTIME_WITH_GP7VIDEO
#include "compile_ui.hpp"
#include "gp7video/video_core.hpp"
#include "lobby_sdl.hpp"
#include "lobby_ui.hpp"
#include "diag.hpp"
#include "settings_ui.hpp"
#include "thread_placement.hpp"
#include "shader_cache.hpp"
#include "video_gp7.hpp"
#include "window_sdl.hpp"
#endif

namespace {

constexpr std::int64_t kGcEpoch = 0x386D4380;  // 2000-01-01 00:00:00 in Unix time
constexpr std::uint64_t kDeterministicRtc = 157'766'400;  // 2005-01-01, seconds since 2000

// Thrown instead of std::exit so that main can write the exit-code line to the log.
struct ExitRequest {
  int code;
};

// The exit codes are in exit_codes.hpp (the launcher's recomplauncher.json "exit_codes").
constexpr int kCouldNotStart = gp7::kExitCouldNotStart;
constexpr int kBadGame = gp7::kExitBadGame;
constexpr int kNativeCodeMissing = gp7::kExitNativeCodeMissing;

// The default config.ini text lives in default_config.hpp (shared with settings_config.cpp
// and checked against recomplauncher.json's config[0].ensure by tests/test_default_config.py).
void WriteDefaultConfig(const std::filesystem::path& user) {
  namespace fs = std::filesystem;
  std::error_code ec;
  fs::create_directories(user, ec);
  const fs::path tmp = user / "config.ini.tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    out << gp7::kDefaultConfigIni;
    if (!out.good()) {
      std::fprintf(stderr, "could not write the default config.ini\n");
      return;
    }
  }
  fs::rename(tmp, user / "config.ini", ec);
  if (ec) {
    std::fprintf(stderr, "could not write the default config.ini: %s\n", ec.message().c_str());
    fs::remove(tmp, ec);
  } else {
    std::printf("[native] wrote the default config.ini\n");
  }
}

// After a usage error (exit 1, on stderr), or for --help (exit 0, on stdout).
int Usage(std::FILE *out = stderr) {
  std::fprintf(out,
               "usage: MP7NativeHost --game <folder> [--module <file>] [--native-overlays <file>]\n"
               "       (--module is optional: the host finds it in {user}/StaticRecompModules or next to\n"
               "        the program)  [--no-mic]  [--netplay-port <port>]\n"
               "       [--native-io <parts>] [--user-dir <folder>] [--save-dir <folder>] [--seconds <n>]\n"
               "       (--save-dir is the folder that contains GC/; overrides the default save location)\n"
               "       [--deterministic] [--rtc <seconds since 2000>] [--pace]\n"
               "       [--watchdog <seconds, 0 = off>] [--audio <none|cubeb|sdl>] [--no-gpu-thread]\n"
               "       [--no-poll-skip]  (run every iteration of the disc poll loops)\n"
               "       [--aspect <auto|4:3|16:9|stretch>]  (16:9 turns on the library's patch set)\n"
               "       [--volume <0-100, default 100>]\n"
               "       [--language <english|german|french|spanish|italian>]  (European game only; config.ini's\n"
               "        Game/language is the default)\n"
               "       [--pin-threads | --no-pin-threads]  (guest and GPU thread on separate cores;\n"
               "        on by default with --window)\n"
               "       [--gpu <index|name part>]  (graphics adapter, e.g. --gpu radeon; env MP7_GPU,\n"
               "        the flag wins; the log lists the adapters)\n"
               "       [--allow-power-throttling]  (keep Windows' EcoQoS power throttling on; off by default)\n"
               "       [--fps-overlay]  (on-screen FPS and frame times; F10 toggles them in --window)\n"
               "       [--frame-rate-cap <30|60>]  (30 presents every second picture; the game keeps its\n"
               "        speed; wins over config.ini)\n"
               "       [--window] [--video <backend>] [--mute] [--fullscreen | --no-fullscreen]\n"
               "       [--settings | --skip-settings]  (show or skip the startup settings window)\n"
               "       [--show-fps | --no-show-fps]  (with --user-dir, config.ini is read)\n"
               "       [--netplay-menu | --netplay-host [<port>] | --netplay-join [<address:port>]]\n"
               "       [--netplay-delay <fields|auto>] [--netplay-check <fields>]\n"
               "       [--netplay-players <2-4>]  (host: start as soon as so many PCs are there, default 2)\n"
               "       [--netplay-pads <1-4>]  (controllers this PC brings; default: those connected)\n"
               "       [--netplay-lobby]  (meet in the lobby first: ports, chat, ready, Start Party)\n"
               "       [--netplay-lobby-script <file>]  (drives the lobby, for tests)\n"
               "       [--netplay-nickname <name>]  (config.ini Netplay/address, port, nickname, buffer\n"
               "        are the defaults; flags win)\n"
               "       [--precompile-shaders]  (with --user-dir: compile the shader caches for config.ini's\n"
               "        backend and options, then exit; no game)\n"
               "       [--shader-seed <folder>]  (pipeline lists to merge, default <exe dir>/ShaderSeed)\n"
               "       [--load-state <file>]  (load a native .gp7state file at startup; off in netplay)\n"
               "       [--randomizer | --no-randomizer] [--randomizer-seed <n>]\n"
               "       [--test-crash <segv|abort|terminate|thread|stack>]  (for tests: trigger a crash)\n"
               "       [--test-freeze]  (for tests: pause the guest once so the watchdog fires)\n");
  return out == stdout ? gp7::kExitOk : kCouldNotStart;
}

// Seconds since 2000 in local time, as the emulator's clock chip.
std::uint64_t LocalRtc() {
  const std::time_t now = std::time(nullptr);
  std::tm local{};
#ifdef _WIN32
  localtime_s(&local, &now);
  const std::int64_t offset = static_cast<std::int64_t>(_mkgmtime(&local)) - now;
#else
  localtime_r(&now, &local);
  const std::int64_t offset = local.tm_gmtoff;
#endif
  return static_cast<std::uint64_t>(now + offset - kGcEpoch);
}

// The emulator code's alerts (asserts, panics) never open a window here: each
// goes to stderr and makes the run fail with exit code 9 at the end.
bool s_alerted = false;
bool LogAlert(const char *caption, const char *text, bool, Common::MsgType) {
  s_alerted = true;
  std::fprintf(stderr, "[alert] %s: %s\n", caption, text);
  return true;  // go on, as "Ignore" would
}

std::uint32_t Be32(gp7::Core &core, std::uint32_t address) {
  address &= 0x01FFFFFF;
  if (address + 4 > core.RamSize())
    return 0;
  const std::uint8_t *p = core.Ram() + address;
  return std::uint32_t{p[0]} << 24 | std::uint32_t{p[1]} << 16 | std::uint32_t{p[2]} << 8 | p[3];
}

// GP7_THREADS=1: the library's thread list at the end, each with its state,
// priority, saved pc and the first return addresses of its stack.
void DumpThreads(gp7::Core &core) {
  std::uint32_t thread = Be32(core, 0x800000DC);
  const std::uint32_t current = Be32(core, 0x800000E4);
  for (int n = 0; thread && n < 32; ++n) {
    const std::uint32_t state_word = Be32(core, thread + 0x2C8);
    std::fprintf(stderr, "[threads] %08X%s state %u prio %u pc %08X lr %08X stack:", thread,
                 thread == current ? " (current)" : "", state_word >> 16, Be32(core, thread + 0x2D0),
                 Be32(core, thread + 0x198), Be32(core, thread + 0x84));
    std::uint32_t sp = Be32(core, thread + 4);
    for (int f = 0; f < 10 && sp >= 0x80000000 && sp < 0x81800000; ++f) {
      sp = Be32(core, sp);
      if (sp < 0x80000000 || sp >= 0x81800000)
        break;
      std::fprintf(stderr, " %08X", Be32(core, sp + 4));
    }
    std::fprintf(stderr, "\n");
    thread = Be32(core, thread + 0x2FC);
  }
}

std::string Hex(std::uint64_t value) {
  char text[17];
  std::snprintf(text, sizeof(text), "%016llX", static_cast<unsigned long long>(value));
  return text;
}

std::uint64_t HashFile(const std::filesystem::path &path) {
  std::ifstream file(path, std::ios::binary);
  const std::string bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  return gp7::Netplay::HashRam(reinterpret_cast<const std::uint8_t *>(bytes.data()), bytes.size());
}

// Every file of a folder (relative name, size, contents), sorted; for small folders.
std::uint64_t HashFolder(const std::filesystem::path &folder, bool contents) {
  namespace fs = std::filesystem;
  std::vector<fs::path> files;
  std::error_code ec;
  for (auto it = fs::recursive_directory_iterator(folder, ec); !ec && it != fs::end(it); it.increment(ec))
    if (it->is_regular_file(ec))
      files.push_back(it->path());
  std::sort(files.begin(), files.end());
  std::string all;
  for (const fs::path &file : files) {
    all += fs::relative(file, folder, ec).generic_string() + ' ' + std::to_string(fs::file_size(file, ec));
    if (contents)
      all += ' ' + Hex(HashFile(file));
    all += '\n';
  }
  return gp7::Netplay::HashRam(reinterpret_cast<const std::uint8_t *>(all.data()), all.size());
}

// The overlay library's stamp file (<library>.version), as the runner's check.
std::string OverlayStamp(const std::filesystem::path &library) {
  if (library.empty())
    return "none";
  std::filesystem::path stamp = library;
  stamp.replace_extension(".version");
  std::ifstream in(stamp);
  std::string line;
  if (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    if (!line.empty())
      return line;
  }
  std::error_code ec;
  return "unstamped size=" + std::to_string(std::filesystem::file_size(library, ec)) +
         " hash=" + Hex(HashFile(library));
}

std::string Printable(std::string text) {
  for (char &c : text)
    if (!std::isprint(static_cast<unsigned char>(c)))
      c = '?';
  return text;
}

// The disc's region from its ID and revision in sys/boot.bin. Null if there is no such file
// or the disc isn't supported.
const mp7::Region *DiscRegion(const std::filesystem::path &game) {
  std::ifstream in(game / "sys" / "boot.bin", std::ios::binary);
  char header[8] = {};
  if (!in.read(header, sizeof(header)))
    return nullptr;
  return mp7::FindRegion(std::string_view(header, 6), static_cast<unsigned char>(header[7]));
}

// Prints the reason and returns kBadGame if DiscRegion doesn't know the disc.
int CheckDisc(const std::filesystem::path &game) {
  std::ifstream in(game / "sys" / "boot.bin", std::ios::binary);
  char header[8] = {};
  if (!in.read(header, sizeof(header))) {
    std::fprintf(stderr, "invalid game: %s has no sys/boot.bin\n", gp7::PathToUtf8(game).c_str());
    return kBadGame;
  }
  if (DiscRegion(game))
    return 0;
  std::string supported;
  for (const mp7::Region *region : mp7::AllRegions())
    supported += std::string(supported.empty() ? "" : ", ") + region->name + " (" + region->id + ") Rev " +
                 std::to_string(region->revision);
  std::fprintf(stderr, "unsupported disc: found %s Rev %d; supported Mario Party 7 discs: %s\n",
               Printable(std::string(header, 6)).c_str(), static_cast<unsigned char>(header[7]), supported.c_str());
  return kBadGame;
}

// The runner's default game: the first line of {user}/default-game.txt (relative to the
// program), else {user}/Game, where the launcher's setup puts the extracted disc.
std::filesystem::path DefaultGame(const std::filesystem::path &user, const std::filesystem::path &exe_dir) {
  std::ifstream file(user / "default-game.txt");
  std::string line;
  std::getline(file, line);
  if (!line.empty() && line.back() == '\r')
    line.pop_back();
  if (!line.empty()) {
    std::filesystem::path path(line);
    return path.is_relative() ? exe_dir / path : path;
  }
  std::error_code ec;
  if (std::filesystem::is_directory(user / "Game", ec))
    return user / "Game";
  return {};
}

// The directory of the running program, not of argv[0] (which is only a name when the
// program was found through PATH); as tools/mp7_run.cpp's ExecutableDirectory.
std::filesystem::path ExecutableDirectory(const char *argv0) {
  namespace fs = std::filesystem;
  std::error_code ec;
#if defined(_WIN32)
  wchar_t path[32768];
  const DWORD length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
  if (length > 0 && length < std::size(path))
    return fs::path(std::wstring(path, length)).parent_path();
#elif defined(__linux__)
  const fs::path proc_exe = fs::read_symlink("/proc/self/exe", ec);
  if (!ec)
    return proc_exe.parent_path();
  ec.clear();
#elif defined(__APPLE__)
  std::uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::string raw(size, '\0');
  if (size > 0 && _NSGetExecutablePath(raw.data(), &size) == 0) {
    const fs::path self = fs::weakly_canonical(raw.c_str(), ec);
    if (!ec)
      return self.parent_path();
    ec.clear();
  }
#endif
  const fs::path exe = fs::weakly_canonical(argv0, ec);
  return ec ? fs::current_path() : exe.parent_path();
}

// A TCP port from the command line; anything but 1..65535 is a usage error.
int ParsePort(const std::string &text, const char *what) {
  std::size_t used = 0;
  long port = 0;
  try {
    port = std::stol(text, &used);
  } catch (const std::exception &) {
    used = 0;
  }
  if (used == 0 || used != text.size() || port < 1 || port > 65535) {
    std::fprintf(stderr, "%s: the port must be a number from 1 to 65535, not \"%s\"\n", what, text.c_str());
    throw ExitRequest{Usage()};
  }
  return static_cast<int>(port);
}

// A small number from the command line; anything outside the range is a usage error.
int ParseCount(const std::string &text, const char *what, int low, int high) {
  if (text.size() != 1 || text[0] < '0' + low || text[0] > '0' + high) {
    std::fprintf(stderr, "%s: a number from %d to %d, not \"%s\"\n", what, low, high, text.c_str());
    throw ExitRequest{Usage()};
  }
  return text[0] - '0';
}

const char *LibrarySuffix() {
#if defined(_WIN32)
  return ".dll";
#elif defined(__APPLE__)
  return ".dylib";
#else
  return ".so";
#endif
}

// The recompiled module: STATICRECOMP_MODULE, then {user}/StaticRecompModules, then next to the
// program. Checking {user}/StaticRecompModules first matches FindOverlays and ensures an updated
// setup's module wins over a stale copy left next to the program by an older install.
std::filesystem::path FindModule(const std::filesystem::path &user, const std::filesystem::path &exe_dir) {
  namespace fs = std::filesystem;
  std::error_code ec;
  if (const char *env = std::getenv("STATICRECOMP_MODULE"); env && *env)  // empty counts as unset
    return fs::is_regular_file(env, ec) ? fs::path(env) : fs::path();
  const std::string name = std::string("g") + mp7::ActiveRegion().id + "_recomp" + LibrarySuffix();
  for (const fs::path &folder : {user.empty() ? fs::path() : user / "StaticRecompModules", exe_dir})
    if (!folder.empty() && fs::is_regular_file(folder / name, ec))
      return folder / name;
  return {};
}

// Player cheat codes from {user}/GameSettings/GP7E01.ini, or the other region's ID (Dolphin's file and format).
// Writes into main.dol's recompiled code or a linked REL's code are refused.
void LoadCheats(gp7::cheats::Engine &engine, const gp7::Core &core, const std::filesystem::path &user) {
  if (user.empty())
    return;
  const std::string name = std::string(mp7::ActiveRegion().id) + ".ini";
  const std::filesystem::path ini = user / "GameSettings" / name;
  std::ifstream in(ini);
  if (!in)
    return;
  std::vector<std::string> messages;
  const std::vector<gp7::cheats::Code> codes = gp7::cheats::ParseIni(in, &messages);
  for (const std::string &m : messages)
    std::fprintf(stderr, "%s\n", m.c_str());
  std::vector<gp7::cheats::Range> fixed;
  if (const StaticRecompModuleDesc *desc = core.Module()) {
    const auto add = [&fixed](const StaticRecompRange *r, std::uint32_t n) {
      for (std::uint32_t i = 0; r && i < n; ++i)
        fixed.push_back({r[i].start & 0x1FFFFFFFu, r[i].end & 0x1FFFFFFFu});
    };
    add(desc->code_ranges, desc->num_code_ranges);
    add(desc->chunk_ranges, desc->num_chunk_ranges);
  }
  engine.SetFixedCode(std::move(fixed));
  engine.SetLinkedCode(gp7::cheats::LinkedRelCode);
  engine.Load(codes);
  if (engine.Any())
    std::fprintf(stderr, "[codes] %zu code(s) on from GameSettings/%s\n", engine.ActiveCount(), name.c_str());
}

// Code mods (.mgm) were the runner's; their hooks need the emulator's fallback to
// interpreted code, which the native host doesn't have. Say so instead of ignoring them.
void ReportMods(const std::filesystem::path &user, const std::filesystem::path &exe_dir) {
  std::vector<std::filesystem::path> folders{exe_dir / "Mods"};
  if (!user.empty())
    folders.push_back(user / "Mods");
  for (const std::filesystem::path &folder : folders) {
    std::error_code ec;
    for (const auto &entry : std::filesystem::directory_iterator(folder, ec)) {
      const std::string name = entry.path().filename().string();
      if (name.find(".mgm") != std::string::npos)
        std::fprintf(stderr, "[mods] %s: code mods (.mgm) aren't supported by the recompiled version; not loaded\n",
                     name.c_str());
    }
  }
}

// The overlay index library: {user}/StaticRecompModules, then the module's folder.
std::filesystem::path FindOverlays(const std::filesystem::path &user, const std::filesystem::path &module) {
  namespace fs = std::filesystem;
  std::error_code ec;
  const std::string name = std::string("g") + mp7::ActiveRegion().id + "_overlays_index" + LibrarySuffix();
  for (const fs::path &folder : {user.empty() ? fs::path() : user / "StaticRecompModules", module.parent_path()})
    if (!folder.empty() && fs::is_regular_file(folder / name, ec))
      return folder / name;
  return {};
}

// config.ini's backend names (frontend_config) as this host's: the renderer has Vulkan,
// D3D12 and D3D (Windows) and Metal (macOS); the others fall back to Vulkan, as the runner
// does by platform. macOS always uses Metal: Vulkan there needs MoltenVK, which isn't shipped.
std::string HostBackend(const std::string &configured) {
#if defined(__APPLE__)
  if (configured != "Metal" && configured != "Vulkan")  // Vulkan is every platform's default
    std::fprintf(stderr, "[native] graphics backend %s isn't available here; using Metal\n", configured.c_str());
  return "Metal";
#else
#if defined(_WIN32)
  if (configured == "Vulkan" || configured == "D3D12" || configured == "D3D")
    return configured;
#else
  if (configured == "Vulkan")
    return configured;
#endif
  std::fprintf(stderr, "[native] graphics backend %s isn't available here; using Vulkan\n", configured.c_str());
  return "Vulkan";
#endif
}

int Run(int argc, char **argv);

#ifdef _WIN32
// A flag's value from the wide Windows command line (argv is in the ANSI code page), so
// folder names with characters outside that code page work.
std::filesystem::path WideOption(const wchar_t *flag) {
  std::filesystem::path value;
  int wargc = 0;
  if (LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &wargc)) {
    for (int i = 1; i + 1 < wargc; ++i) {
      if (std::wstring_view(wargv[i]) == flag)
        value = wargv[++i];
    }
    LocalFree(wargv);
  }
  return value;
}
#endif

} // namespace

int main(int argc, char **argv) {
  // The log needs the user folder, so look for it before the real parsing.
  std::string user_dir, command_line;
  bool is_precompile_shaders = false;
  for (int i = 1; i < argc; ++i) {
    command_line += std::string(" ") + argv[i];
    if (std::string_view(argv[i]) == "--user-dir" && i + 1 < argc)
      user_dir = argv[i + 1];
    else if (std::string_view(argv[i]) == "--precompile-shaders")
      is_precompile_shaders = true;
  }
#ifdef _WIN32
  const std::filesystem::path user_dir_path = WideOption(L"--user-dir").empty() ? std::filesystem::path(user_dir) : WideOption(L"--user-dir");
#else
  const std::filesystem::path user_dir_path = user_dir;
#endif
  if (!user_dir_path.empty()) {
    std::error_code ec;
    const std::filesystem::path user = std::filesystem::absolute(user_dir_path, ec);
    gp7::HostLog::Get().Start();
    gp7::HostLog::Get().Open(user / "Logs", command_line,
                             is_precompile_shaders ? "shaders.log" : "");
    gp7::crash::Context crash_ctx;
    crash_ctx.logs_dir = user / "Logs";
    crash_ctx.version = gp7::session::VersionString();
    crash_ctx.original_stderr_fd = gp7::HostLog::Get().OriginalStderrFd();
    gp7::crash::Install(crash_ctx);
    gp7::session::PrintHeader(crash_ctx.version, user);
    if (!is_precompile_shaders)
      gp7::HostLog::Get().PrintPreviousSessionReport();
  } else {
    gp7::crash::Context crash_ctx;
    crash_ctx.version = gp7::session::VersionString();
    crash_ctx.original_stderr_fd = gp7::HostLog::Get().OriginalStderrFd();
    gp7::crash::Install(crash_ctx);
  }
  int code;
  try {
    code = Run(argc, argv);
  } catch (const ExitRequest &request) {
    code = request.code;
  } catch (const std::exception &error) {
    std::fprintf(stderr, "error: %s\n", error.what());
    code = kCouldNotStart;
  }
  gp7::HostLog::Get().Finish(code);
  return code;
}

namespace {

int Run(int argc, char **argv) {
  Common::RegisterMsgAlertHandler(LogAlert);
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // logs read while it runs
  // Runs after main's objects are gone: a run that hangs after this line hangs in
  // library or driver unloading, not in this program's shutdown.
  std::atexit([] { std::fprintf(stderr, "[native] shutdown done\n"); });
  std::string aspect = "auto", automation, start_at, script, shots, user, save_dir, video_backend, audio = "none", parts = "all,audio";
  std::filesystem::path game, module, overlays;
  bool aspect_set = false, audio_set = false, mute = false, mute_set = false, volume_set = false, netplay_port_set = false;
  int volume = 100;  // --volume <0-100>
  bool fps_overlay = false;  // --fps-overlay: on-screen FPS and frame times (F10 toggles)
  bool precompile_shaders = false;  // --precompile-shaders: compile the shader caches and exit
  int frame_rate_cap_flag = 0;      // --frame-rate-cap: 0 = config.ini decides
  std::string gpu_flag;             // --gpu, else the MP7_GPU environment variable
  std::string shader_seed;          // --shader-seed <folder>, else <exe dir>/ShaderSeed
  int fullscreen_flag = -1, show_fps_flag = -1;  // -1: config.ini decides
  gp7::RunOptions run;
  int players = 1;
  bool windowed = false, unthrottled = false, gpu_thread = true;
  bool headless_set = false, seconds_set = false, deterministic_flag = false, netplay_check_set = false;
  bool force_settings = false, skip_settings = false;
  bool no_mic = false, no_mic_set = false;
  int party_mode_flag = -1;  // -1: config.ini decides, 0: --no-8p, 1: --8p / --8pm
  int randomizer_flag = -1;  // -1: config.ini decides, 0: --no-randomizer, 1: --randomizer
  bool randomizer_seed_set = false;
  std::uint32_t randomizer_seed_flag = 12345;
#ifdef GP7RUNTIME_WITH_GP7VIDEO
  gp7::party::Seats configured_party_seats;
  bool party_seats_configured = false;
#endif
  int pin_threads = -1;  // -1: on with --window (one game on the PC), off for batches
  std::uint64_t rtc = 0;
  bool rtc_set = false;
  bool netplay_on = false, netplay_menu = false, netplay_delay_set = false, netplay_address_set = false,
       netplay_nickname_set = false, netplay_lobby = false;
  int netplay_players = 0;  // --netplay-players; 0: 2 without a lobby, up to 4 with one
  std::string language_flag;  // --language, else config.ini's Game/language
  std::string lobby_script;
  std::string test_crash;
  bool test_freeze = false;
  std::filesystem::path load_state_path;
  struct ScheduledStateOp {
    std::uint64_t field = 0;
    bool save = false;
    std::filesystem::path path;
    bool fired = false;
  };
  std::vector<ScheduledStateOp> scheduled_state_ops;
  std::uint64_t stop_at_field = 0;
  bool print_ram_hash = false;
  gp7::Netplay::Options netplay_options;
  netplay_options.port = 2626;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    const auto value = [&]() -> std::string {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "%s needs a value\n", argv[i]);
        throw ExitRequest{Usage()};
      }
      return argv[++i];
    };
    if (arg == "--help" || arg == "-h") return Usage(stdout);
    else if (arg == "--game") game = value();
    else if (arg == "--module") module = value();
    else if (arg == "--native-overlays") overlays = value();
    else if (arg == "--native-io") parts = value();
    else if (arg == "--user-dir") user = value();
    else if (arg == "--save-dir") save_dir = value();
    else if (arg == "--seconds") { run.seconds = std::stod(value()); seconds_set = true; }
    else if (arg == "--deterministic") { run.deterministic = true; deterministic_flag = true; }
    else if (arg == "--rtc") { rtc = std::stoull(value()); rtc_set = true; }
    else if (arg == "--pace") run.pace = true;
    else if (arg == "--watchdog") run.watchdog_seconds = std::stod(value());
    else if (arg == "--no-poll-skip") run.poll_skip = false;
    else if (arg == "--video") video_backend = value();
    else if (arg == "--audio") { audio = value(); audio_set = true; }
    else if (arg == "--mute") { mute = true; mute_set = true; }
    else if (arg == "--volume") {
      volume = std::stoi(value());
      if (volume < 0 || volume > 100) {
        std::fprintf(stderr, "--volume: 0 to 100\n");
        return Usage();
      }
      volume_set = true;
    }
    else if (arg == "--language") {
      language_flag = value();
      if (gp7::ConsoleLanguage(language_flag) < 0) {
        std::fprintf(stderr, "--language: english, german, french, spanish or italian\n");
        return Usage();
      }
    }
    else if (arg == "--fullscreen") fullscreen_flag = 1;
    else if (arg == "--no-fullscreen") fullscreen_flag = 0;
    else if (arg == "--settings") force_settings = true;
    else if (arg == "--skip-settings") skip_settings = true;
    else if (arg == "--show-fps") show_fps_flag = 1;
    else if (arg == "--fps-overlay") fps_overlay = true;
    else if (arg == "--precompile-shaders") precompile_shaders = true;
    else if (arg == "--shader-seed") shader_seed = value();
    else if (arg == "--gpu") gpu_flag = value();
    else if (arg == "--frame-rate-cap") {
      const std::string text = value();
      if (text != "30" && text != "60") {
        std::fprintf(stderr, "--frame-rate-cap: 30 or 60\n");
        return Usage();
      }
      frame_rate_cap_flag = std::stoi(text);
    }
    else if (arg == "--allow-power-throttling") gp7::diag::SetAllowPowerThrottling(true);
    else if (arg == "--no-show-fps") show_fps_flag = 0;
    // The runner's flags the launcher still passes: nothing to do here.
    else if (arg == "--no-mic") { no_mic = true; no_mic_set = true; }
    else if (arg == "--8p" || arg == "--8pm") party_mode_flag = 1;
    else if (arg == "--no-8p") party_mode_flag = 0;
    else if (arg == "--randomizer") randomizer_flag = 1;
    else if (arg == "--no-randomizer") randomizer_flag = 0;
    else if (arg == "--randomizer-seed") {
      const std::string text = value();
      try {
        std::size_t used = 0;
        const unsigned long long parsed = std::stoull(text, &used);
        if (used == 0 || used != text.size() || parsed > 0xFFFFFFFFull) {
          std::fprintf(stderr, "--randomizer-seed: unsigned 32-bit integer, not \"%s\"\n", text.c_str());
          return Usage();
        }
        randomizer_seed_flag = parsed == 0 ? 1u : static_cast<std::uint32_t>(parsed);
        randomizer_seed_set = true;
      } catch (const std::exception &) {
        std::fprintf(stderr, "--randomizer-seed: unsigned 32-bit integer, not \"%s\"\n", text.c_str());
        return Usage();
      }
    }
    else if (arg == "--allow-interpreter" || arg == "--auto-controllers" ||
             arg == "--no-mods" || arg == "--no-fallback") {}
    else if (arg == "--replay") script = value();
    else if (arg == "--shots") shots = value();
    else if (arg == "--start-at") start_at = value();
    else if (arg == "--automation-dir") automation = value();
    else if (arg == "--start-players") players = std::stoi(value());
    else if (arg == "--headless") { windowed = false; headless_set = true; }
    else if (arg == "--window") windowed = true;
    else if (arg == "--unthrottled") unthrottled = true;
    else if (arg == "--gpu-thread") gpu_thread = true;
    else if (arg == "--no-gpu-thread") gpu_thread = false;
    else if (arg == "--pin-threads") pin_threads = 1;
    else if (arg == "--no-pin-threads") pin_threads = 0;
    else if (arg == "--aspect") { aspect = value(); aspect_set = true; }
    else if (arg == "--netplay-host") {
      netplay_on = true;
      netplay_options.host = true;
      // The port is optional (the launcher's quick host passes none): then config.ini's, else 2626.
      if (i + 1 < argc && argv[i + 1][0] != '-') {
        netplay_options.port = ParsePort(argv[++i], "--netplay-host");
        netplay_port_set = true;
      }
    } else if (arg == "--netplay-port") {
      netplay_options.port = ParsePort(value(), "--netplay-port");
      netplay_port_set = true;
    } else if (arg == "--netplay-join") {
      netplay_on = true;
      netplay_options.host = false;
      // The address is optional: then config.ini's Netplay/address.
      if (i + 1 < argc && argv[i + 1][0] != '-') {
        const std::string where = argv[++i];
        const auto colon = where.rfind(':');
        netplay_options.address = colon == std::string::npos ? where : where.substr(0, colon);
        netplay_address_set = true;
        if (colon != std::string::npos) {
          netplay_options.port = ParsePort(where.substr(colon + 1), "--netplay-join");
          netplay_port_set = true;
        }
      }
    }
    else if (arg == "--netplay-menu") netplay_menu = true;
    else if (arg == "--netplay-lobby") netplay_lobby = true;
    else if (arg == "--netplay-lobby-script") { lobby_script = value(); netplay_lobby = true; }
    else if (arg == "--netplay-players") netplay_players = ParseCount(value(), "--netplay-players", 2, 4);
    else if (arg == "--netplay-pads") netplay_options.pads = ParseCount(value(), "--netplay-pads", 1, 4);
    else if (arg == "--netplay-nickname") { netplay_options.nickname = value(); netplay_nickname_set = true; }
    else if (arg == "--netplay-delay") {
      const std::string text = value();
      netplay_options.delay = text == "auto" ? gp7::kNetplayDelayAuto : std::stoi(text);
      netplay_delay_set = true;
    }
    else if (arg == "--netplay-check") { netplay_options.hash_interval = std::stoi(value()); netplay_check_set = true; }
    else if (arg == "--load-state") { load_state_path = value(); }
    else if (arg == "--save-state-at" || arg == "--load-state-at") {
      const std::string spec = value();
      const auto colon = spec.find(':');
      if (colon == std::string::npos || colon == 0 || colon + 1 >= spec.size()) {
        std::fprintf(stderr, "%.*s: expected <field>:<path>\n", static_cast<int>(arg.size()), arg.data());
        return Usage();
      }
      scheduled_state_ops.push_back({std::stoull(spec.substr(0, colon)), arg == "--save-state-at",
                                     std::filesystem::path(spec.substr(colon + 1)), false});
    }
    else if (arg == "--stop-at-field") { stop_at_field = std::stoull(value()); }
    else if (arg == "--print-ram-hash") { print_ram_hash = true; }
    else if (arg == "--test-crash") { test_crash = value(); }
    else if (arg == "--test-freeze") { test_freeze = true; }
    else {
      std::fprintf(stderr, "unknown option %s\n", argv[i]);
      return Usage();
    }
  }
  if (!test_crash.empty()) {
    std::printf("[test] triggering crash: %s\n", test_crash.c_str());
    std::fflush(stdout);
    gp7::crash::TriggerTestCrash(test_crash);
    std::fprintf(stderr, "--test-crash: unknown kind %s (use segv, abort, terminate, thread or stack)\n",
                 test_crash.c_str());
    return Usage();
  }
  if (test_freeze)
    gp7::session::SetTestFreeze(true);
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path exe_dir = ExecutableDirectory(argv[0]);
  fs::path prepare_exe = gp7::ResolvePrepareExe(exe_dir);
  int max_pack_jobs = 0;
  if (const char *env_jobs = std::getenv("MP7_PACK_JOBS"); env_jobs && *env_jobs)
    max_pack_jobs = std::clamp(std::atoi(env_jobs), 1, 256);
#ifdef _WIN32
  fs::path user_path = user.empty() ? fs::path() : WideOption(L"--user-dir");
  if (user_path.empty())
    user_path = user;
#else
  const fs::path user_path = user;
#endif

  // The disc decides the region (addresses, libraries, saves, 50 or 60 Hz), and everything below
  // may ask for it. A missing or unsupported disc is reported by CheckDisc further down.
  if (game.empty() && !user_path.empty())
    game = DefaultGame(user_path, exe_dir);
  if (const mp7::Region *disc_region = game.empty() ? nullptr : DiscRegion(game))
    mp7::SetActiveRegion(*disc_region);
  const mp7::Region &region = mp7::ActiveRegion();
  // setup.py stages the finished libraries next to the program; only a player's data folder
  // gets missing ones built. MP7_PREPARE_EXE is for tests.
  if (!std::getenv("MP7_PREPARE_EXE") &&
      (user_path.empty() ||
       !fs::is_regular_file(user_path / "StaticRecompModules" /
                                (std::string("g") + region.id + "_overlays_index" + LibrarySuffix()),
                            ec)))
    prepare_exe.clear();

  // config.ini in the user folder (the launcher writes it), read by the runner's reader;
  // command-line flags win.
  moderngekko::frontend::ConfigResult config;
  gp7::SettingsValues ui_settings = gp7::DefaultSettingsValues();
  bool have_config = false;
  if (!user_path.empty() && !fs::exists(user_path / "config.ini", ec))
    WriteDefaultConfig(user_path);
  if (!user_path.empty() && fs::is_regular_file(user_path / "config.ini", ec)) {
    ui_settings = gp7::LoadSettingsFromUserDir(user_path);
    // Startup settings window: shown before the game and before shader-cache init so
    // backend/option changes need no restart. Skipped for launcher/netplay/automation/timed/headless runs.
#ifdef GP7RUNTIME_WITH_GP7VIDEO
    const bool auto_show_settings =
        windowed && !skip_settings && !netplay_on && !netplay_menu && automation.empty() &&
        !seconds_set && script.empty() && start_at.empty() && !deterministic_flag &&
        !headless_set && !precompile_shaders && load_state_path.empty() && ui_settings.settings_at_start;
    if (force_settings || auto_show_settings) {
      gp7::SettingsScreenOptions s_opts;
#ifdef MP7_RECOMP_VERSION
      s_opts.version = MP7_RECOMP_VERSION;
#endif
      s_opts.show_language = region.pal;
      s_opts.prepare_exe = prepare_exe;
      s_opts.data_dir = user_path;
      s_opts.max_pack_jobs = max_pack_jobs;
      if (party_mode_flag >= 0)
        s_opts.initial_eight_controller_mode = (party_mode_flag == 1);
      s_opts.out_party_seats = &configured_party_seats;
      const gp7::SettingsResult s_res = gp7::RunSettingsScreen(user_path, s_opts);
      if (s_res == gp7::SettingsResult::Quit) {
        std::printf("[native] settings: cancelled\n");
        gp7::HostLog::Get().SetExitReason("settings window closed");
        return gp7::kExitOk;
      }
      if (s_res == gp7::SettingsResult::Error)  // never block the game on the settings window
        std::fprintf(stderr, "settings: could not open the settings window; starting with config.ini\n");
      // Host / Join: the lobby, with the nickname, port, buffer (and address) the window
      // just saved to config.ini.
      if (s_res == gp7::SettingsResult::Host || s_res == gp7::SettingsResult::Join) {
        netplay_on = netplay_lobby = true;
        netplay_options.host = s_res == gp7::SettingsResult::Host;
        std::printf("[native] settings: %s a netplay party\n", netplay_options.host ? "hosting" : "joining");
      }
      // Re-read config.ini after Play so any changed options take effect immediately.
      ui_settings = gp7::LoadSettingsFromUserDir(user_path);
      if (s_res == gp7::SettingsResult::Play || s_res == gp7::SettingsResult::Host ||
          s_res == gp7::SettingsResult::Join) {
        party_seats_configured = party_mode_flag >= 0 ? (party_mode_flag == 1)
                                                      : ui_settings.eight_controller_mode;
      }
    }
#endif
    config = moderngekko::frontend::LoadConfig(user_path, false);
    if (!config) {
      std::fprintf(stderr, "invalid config.ini: %s\n", config.error.c_str());
      return kCouldNotStart;
    }
    have_config = true;
    std::printf("[native] config.ini: backend=%s fullscreen=%d aspect_ratio=%s show_fps_in_title=%d netplay_port=%d\n",
                config.graphics_backend.c_str(), config.fullscreen, config.aspect_ratio.c_str(),
                config.show_fps_in_title, static_cast<int>(config.netplay_port));
  }
  // [Audio] config.ini defaults; CLI flags (--volume, --mute, --no-mic, --audio) always win.
  if (have_config) {
    if (!volume_set)
      volume = ui_settings.audio_volume;
    if (!mute_set && !audio_set && ui_settings.audio_mute)
      mute = true;
    if (!no_mic_set && !ui_settings.audio_microphone)
      no_mic = true;
  }
  const bool party_mode = party_mode_flag >= 0 ? (party_mode_flag == 1)
                                               : (have_config && ui_settings.eight_controller_mode);
  if (party_mode) {
    // Back/Select is reserved for full-pad handoff in 8-controller split mode.
    no_mic = true;
    no_mic_set = true;
  }
  // Netplay settings: flags, else config.ini's Netplay/*, else the defaults. The form
  // of --netplay-menu starts from these and its answer replaces them.
  std::string netplay_buffer_text = "auto";
  if (have_config) {
    if (!netplay_address_set)
      netplay_options.address = config.netplay_address;
    if (!netplay_nickname_set)
      netplay_options.nickname = config.netplay_nickname;
    if (!netplay_port_set)
      netplay_options.port = config.netplay_port;
    netplay_buffer_text = config.netplay_buffer;
  } else if (!netplay_address_set) {
    netplay_options.address = "127.0.0.1";
  }
  if (netplay_delay_set)
    netplay_buffer_text = netplay_options.delay == gp7::kNetplayDelayAuto ? "auto" : std::to_string(netplay_options.delay);
  if (netplay_menu) {
#ifdef GP7RUNTIME_WITH_GP7VIDEO
    gp7::LobbyChoice choice;
    choice.host = netplay_on ? netplay_options.host : false;
    choice.address = netplay_options.address;
    choice.port = netplay_options.port;
    choice.nickname = netplay_options.nickname;
    choice.buffer = netplay_buffer_text;
    bool failed = false;
    if (!gp7::RunLobby(&choice, &failed)) {
      if (failed) {
        std::fprintf(stderr, "netplay: can't open the netplay window\n");
        return kCouldNotStart;
      }
      std::printf("[native] netplay lobby: cancelled\n");
      return 0;
    }
    netplay_on = netplay_lobby = true;
    netplay_options.host = choice.host;
    netplay_options.address = choice.address;
    netplay_options.port = choice.port;
    netplay_options.nickname = choice.nickname;
    netplay_port_set = netplay_nickname_set = netplay_address_set = true;
    netplay_buffer_text = choice.buffer;
    netplay_delay_set = false;  // the form's buffer replaces the flag's and config.ini's
    std::printf("[native] netplay lobby: %s %s:%d nickname=%s buffer=%s\n", choice.host ? "host" : "join",
                choice.address.c_str(), choice.port, choice.nickname.c_str(), choice.buffer.c_str());
    // Remember the choice for next time (config.ini's Netplay/* keys), as the runner's lobby did.
    if (have_config) {
      config.netplay_address = choice.address;
      config.netplay_port = static_cast<std::uint16_t>(choice.port);
      config.netplay_nickname = choice.nickname;
      config.netplay_buffer = choice.buffer;
      // Only the Netplay keys change; frontend::SaveConfig would rewrite the whole file and
      // drop the sections it doesn't know ([Controls], [Audio], [UI]).
      std::string save_error;
      const std::vector<gp7::IniUpdate> updates = {
          {"Netplay", "nickname", choice.nickname},
          {"Netplay", "address", choice.address},
          {"Netplay", "port", std::to_string(choice.port)},
          {"Netplay", "buffer", choice.buffer},
      };
      if (!gp7::UpdateIniFileAtomic(user_path / "config.ini", updates, gp7::kDefaultConfigIni,
                                    &save_error))
        std::fprintf(stderr, "netplay: could not save config.ini: %s\n", save_error.c_str());
    }
#else
    std::fprintf(stderr, "--netplay-menu needs the renderer build (GP7RUNTIME_WITH_GP7VIDEO); "
                         "use --netplay-host or --netplay-join\n");
    return kCouldNotStart;
#endif
  }
  if (netplay_lobby && !netplay_on) {
    std::fprintf(stderr, "--netplay-lobby needs --netplay-host or --netplay-join\n");
    return Usage();
  }
  netplay_options.nickname = gp7::CleanNickname(netplay_options.nickname);
  if (!netplay_delay_set) {
    int from_config = gp7::kNetplayDelayAuto;
    if (!gp7::BufferToDelay(netplay_buffer_text, &from_config)) {
      std::fprintf(stderr, "netplay: Netplay/buffer %s isn't auto or 1 to %d frames; using auto\n",
                   netplay_buffer_text.c_str(), gp7::kNetplayBufferMax);
    }
    netplay_options.delay = from_config;
  }
  // The other [Video] options (resolution, AA, ...); host-side only, so netplay keeps them.
  [[maybe_unused]] gp7::VideoOptions graphics = have_config ? gp7::VideoOptionsFromConfig(config, ui_settings.frame_rate_cap) : gp7::VideoOptions{};
  if (frame_rate_cap_flag != 0) {
    graphics.frame_rate_cap = frame_rate_cap_flag;
    std::printf("[native] video: --frame-rate-cap=%d -> present cap %d\n", frame_rate_cap_flag,
                graphics.frame_rate_cap);
  }
  if (!gpu_flag.empty()) {
    graphics.gpu = gpu_flag;
    graphics.gpu_source = "--gpu";
  } else if (const char *env = std::getenv("MP7_GPU"); env && *env) {
    graphics.gpu = env;
    graphics.gpu_source = "MP7_GPU";
  }

  // The picture shape: --aspect, else config.ini, else auto (4:3). In netplay config.ini
  // never counts (16:9 needs the same patched code on both sides), so every config value
  // is the same effective "auto" and the handshake can't differ because of it.
  std::string aspect_source = "default";
  if (aspect_set)
    aspect_source = "--aspect";
  else if (have_config) {
    if (netplay_on) {
      if (config.aspect_ratio != "auto" && config.aspect_ratio != "4:3")
        std::fprintf(stderr, "netplay: config.ini's aspect_ratio %s is ignored (4:3 unless --aspect is given on both sides)\n",
                     config.aspect_ratio.c_str());
      aspect = "auto";
    } else {
      aspect = config.aspect_ratio;
    }
    aspect_source = netplay_on ? "netplay default" : "config.ini";
  }
  if (aspect != "auto" && aspect != "4:3" && aspect != "16:9" && aspect != "stretch") {
    std::fprintf(stderr, "--aspect: auto, 4:3, 16:9 or stretch\n");
    return kCouldNotStart;
  }
  std::printf("[native] aspect: %s (%s)\n", aspect.c_str(), aspect_source.c_str());

  const bool fullscreen = fullscreen_flag >= 0 ? fullscreen_flag == 1 : have_config && config.fullscreen;
  const bool show_fps = show_fps_flag >= 0 ? show_fps_flag == 1 : have_config && config.show_fps_in_title;
  if ((windowed || precompile_shaders) && video_backend.empty())
    video_backend = HostBackend(have_config ? config.graphics_backend : "Vulkan");
  // Dolphin's backend names are case-sensitive and an unknown one quietly picks the default
  // (D3D11 on Windows), so `--video vulkan` used to run on D3D: match without case, else stop.
  if (!video_backend.empty() && video_backend != "none") {
    static const char *const kBackends[] = {"Vulkan", "D3D12", "D3D", "Metal", "Null"};
    std::string lower = video_backend;
    for (char &c : lower)
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower == "d3d11")
      lower = "d3d";
    std::string found;
    for (const char *name : kBackends) {
      std::string candidate = name;
      for (char &c : candidate)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      if (candidate == lower)
        found = name;
    }
    if (found.empty()) {
#if defined(__APPLE__)
      std::fprintf(stderr, "--video: Metal, Null or none, not %s\n", video_backend.c_str());
#else
      std::fprintf(stderr, "--video: Vulkan, D3D12, D3D (D3D11), Null or none, not %s\n", video_backend.c_str());
#endif
      return kCouldNotStart;
    }
    video_backend = found;
  }
  // Sound is on in a window, off when headless (a batch), unless --audio says; --mute wins.
  if (!audio_set && windowed)
    audio = "cubeb";
  if (mute)
    audio = "none";
  if (audio == "sdl")
    audio = "cubeb";  // the old name
  if (netplay_on)
    std::printf("[native] netplay: %s address=%s port=%d nickname=%s delay=%s\n", netplay_options.host ? "host" : "join",
                netplay_options.address.c_str(), netplay_options.port, netplay_options.nickname.c_str(),
                netplay_options.delay == gp7::kNetplayDelayAuto ? "auto" : std::to_string(netplay_options.delay).c_str());
  std::printf("[native] settings: video=%s audio=%s fullscreen=%d show_fps=%d netplay_port=%d\n",
              video_backend.empty() ? "none" : video_backend.c_str(), audio.c_str(), fullscreen, show_fps,
              netplay_options.port);

  gp7::diag::PrintStartupDiagnostics();
  gp7::diag::DisableProcessPowerThrottling();
#ifdef GP7RUNTIME_WITH_GP7VIDEO
  gp7::SetShaderSeed(gp7::FindShaderSeed(shader_seed, exe_dir));
  if (precompile_shaders)  // no game: only the renderer and the caches in {user}/Cache
    return gp7::PrecompileShaders(video_backend, user_path, aspect, graphics);
#endif
  if (game.empty()) {
    std::fprintf(stderr, "no game configured; use --game, or --user-dir with a Game folder or default-game.txt\n");
    return Usage();
  }
  if (const int bad = CheckDisc(game))
    return bad;
  std::printf("[native] game: Mario Party 7 (%s), %s Rev %d\n", region.name, region.id, region.revision);
  // Only --user-dir (no --module): the product's layout, where the module and the overlay
  // library must both exist. An explicit --module keeps the overlays optional, as before.
  const bool lookup = module.empty();
  if (lookup) {
    module = FindModule(user_path, exe_dir);
    if (module.empty()) {
      std::fprintf(stderr, "the game's native code (g%s_recomp%s) is missing; run setup again "
                           "(or use --module)\n", region.id, LibrarySuffix());
      return kNativeCodeMissing;
    }
    if (overlays.empty()) {
      overlays = FindOverlays(user_path, module);
      if (overlays.empty()) {
        std::fprintf(stderr, "the game's native overlay library (g%s_overlays_index%s) is missing; run setup again\n",
                     region.id, LibrarySuffix());
        return kNativeCodeMissing;
      }
    }
  }
  if (netplay_on) {
    if (!load_state_path.empty()) {
      std::fprintf(stderr, "--load-state is not available in netplay\n");
      return kCouldNotStart;
    }
    // Lockstep needs the same machine on all sides: one thread, frame-derived
    // time and a fixed clock chip.
    if (!run.deterministic)
      std::fprintf(stderr, "netplay: --deterministic is on (single-threaded GPU, fixed clock)\n");
    run.deterministic = true;
    if (netplay_options.delay < gp7::kNetplayDelayAuto || netplay_options.delay > gp7::kNetplayDelayMax ||
        netplay_options.hash_interval < 0) {
      std::fprintf(stderr, "--netplay-delay: auto or 0 to 30 fields; --netplay-check: 0 or more\n");
      return kCouldNotStart;
    }
  }
  if (!rtc_set)
    rtc = run.deterministic ? kDeterministicRtc : LocalRtc();

  mp7::hle::Options options;
  std::string error;
  if (!mp7::hle::ParseSubsystems(parts, &options, &error)) {
    std::fprintf(stderr, "--native-io: %s\n", error.c_str());
    return kCouldNotStart;
  }
  if (!options.disc)
    std::fprintf(stderr, "[native] without the disc part there is no drive; the game will wait\n");
  options.game_root = game;
  options.user_directory = user_path;

  gp7::Core core;
  if (!core.LoadModule(gp7::PathToUtf8(module), gp7::PathToUtf8(overlays),
                       aspect == "16:9" ? "16:9 Widescreen" : ""))
    return kNativeCodeMissing;  // the module or the overlay library doesn't load or doesn't fit
  gp7::crash::SetCpuState(&core.Cpu());
  if (std::string_view(core.Module()->game_id) != region.id) {
    std::fprintf(stderr, "the native code %s is for %s, but the disc is %s; run setup again\n",
                 gp7::PathToUtf8(module).c_str(), core.Module()->game_id, region.id);
    return kNativeCodeMissing;
  }
  std::unique_ptr<gp7::Window> window;  // declared before pack_manager and renderer
  std::unique_ptr<gp7::PackManager> pack_manager;
  gp7::PackStatus initial_pack_status;
  bool start_packs_in_background = false;
  std::atomic<bool> game_running{false};
  std::atomic<bool> packs_ready_notified{false};
  bool wait_overlay_shown = false;
  auto last_wait_draw = std::chrono::steady_clock::time_point{};

  const bool interactive_run =
      windowed && !seconds_set && script.empty() && automation.empty() &&
      start_at.empty() && !deterministic_flag && !headless_set &&
      !precompile_shaders && load_state_path.empty() && lobby_script.empty();

  if (!overlays.empty() && !user_path.empty() && !prepare_exe.empty() &&
      fs::is_regular_file(user_path / "Game" / "sys" / "main.dol", ec)) {
    if (netplay_on || interactive_run || (windowed && std::getenv("MP7_PREPARE_EXE")))
      initial_pack_status = gp7::QueryPackStatus(prepare_exe, user_path, max_pack_jobs);

    gp7::PackManager::Options pm_opts;
    pm_opts.prepare_exe = prepare_exe;
    pm_opts.data_dir = user_path;
    pm_opts.pack_dir = overlays.parent_path() / (std::string("g") + region.id + "_packs");
    pm_opts.lib_ext = LibrarySuffix();
    pm_opts.initial_mode = (netplay_on || ui_settings.compile_mode == "first")
                               ? gp7::PackManager::Mode::Full
                               : gp7::PackManager::Mode::Background;
    pm_opts.max_jobs = max_pack_jobs;
#ifdef GP7RUNTIME_WITH_GP7VIDEO
    pm_opts.on_progress = [&game_running, &packs_ready_notified, netplay_on](
                              const gp7::PackManager::Progress &p) {
      if (p.ready && p.failed_count == 0 && game_running.load(std::memory_order_acquire) &&
          !netplay_on && !packs_ready_notified.exchange(true, std::memory_order_acq_rel)) {
        gp7video::ShowOsdMessage("Everything is compiled", 4000);
      }
    };
    pm_opts.on_wait_tick = [&window, &pack_manager, &core, &initial_pack_status,
                            &wait_overlay_shown, &last_wait_draw](const char *rel_name,
                                                                  double elapsed_seconds) {
      if (!window)
        return;
      if (!window->Pump() || window->TakeEscapePressed()) {
        std::fprintf(stderr, "[packs] waiting for %s cancelled by user\n",
                     rel_name ? rel_name : "");
        pack_manager->CancelWait();
        core.RequestStop();
        return;
      }
      bool force_draw = false;
      if (window->TakeResized()) {
        gp7video::SurfaceResized();
        force_draw = true;
      }
      if (elapsed_seconds < 0.3)
        return;
      const auto now = std::chrono::steady_clock::now();
      if (!wait_overlay_shown || force_draw ||
          now - last_wait_draw >= std::chrono::milliseconds(50)) {
        last_wait_draw = now;
        wait_overlay_shown = true;
        const int secs = std::max(0, static_cast<int>(elapsed_seconds));
        std::string sub;
        if (secs < 60) {
          sub = std::to_string(secs) + (secs == 1 ? " second elapsed" : " seconds elapsed");
        } else {
          char tbuf[32];
          std::snprintf(tbuf, sizeof(tbuf), "%d:%02d elapsed", secs / 60, secs % 60);
          sub = tbuf;
        }
        if (initial_pack_status.eta_median_minigame > 0) {
          sub += "  -  " +
                 gp7::FormatApproxTime(initial_pack_status.eta_median_minigame) + " on this PC";
        }
        gp7video::PresentWaitingOverlay("Preparing the next part of the game...", sub,
                                        "Close the window or press Esc to quit");
      }
    };
    pm_opts.on_wait_end = [&window, &wait_overlay_shown, user_path](
                              const char *rel_name, bool ok, bool cancelled) {
      if (wait_overlay_shown) {
        gp7video::ClearWaitingOverlay();
        wait_overlay_shown = false;
      }
      if (!ok && !cancelled && window) {
        const fs::path log_file = user_path / "Logs" / "pack_build.log";
        const std::string msg =
            "Could not compile the next part of the game (" +
            std::string(rel_name ? rel_name : "unknown") + ").\n\n" +
            "Check that you have enough free disk space and run setup again.\n\n" +
            "Details are in:\n" + gp7::PathToUtf8(log_file);
        window->ShowErrorMessage("Mario Party 7 Recompiled", msg);
      }
    };
#endif
    pack_manager = std::make_unique<gp7::PackManager>(std::move(pm_opts));
    core.SetEnsurePackCallback([&pack_manager, &window](const char *rel_name) {
      if (window)
        window->TakeEscapePressed();  // clear any Esc pressed before this wait
      gp7::session::SetWaitingForPack(rel_name);
      const bool ok = pack_manager->EnsurePack(rel_name);
      gp7::session::ClearWaitingForPack();
      return ok;
    });
    mp7::hle::SetRelPrefetchCallback([&pack_manager](const char *rel_name) {
      gp7::session::OnRelActivity(rel_name);
      pack_manager->Prefetch(rel_name);
    });

    if (initial_pack_status.HasMissing()) {
      if (netplay_on) {
        if (!windowed || !interactive_run) {
          std::fprintf(stderr,
                       "netplay: %d of %d parts are still missing; online multiplayer requires "
                       "all boards and minigames to be compiled first. Start with a window or "
                       "run MP7RecompPrepare --build-packs.\n",
                       initial_pack_status.total - initial_pack_status.ready,
                       initial_pack_status.total);
          return kNativeCodeMissing;
        }
#ifdef GP7RUNTIME_WITH_GP7VIDEO
        gp7::CompileScreenOptions c_opts;
#ifdef MP7_RECOMP_VERSION
        c_opts.version = MP7_RECOMP_VERSION;
#endif
        c_opts.netplay = true;
        c_opts.initial_status = initial_pack_status;
        c_opts.log_path = user_path / "Logs" / "pack_build.log";
        const gp7::CompileResult c_res = gp7::RunCompileScreen(*pack_manager, c_opts);
        if (c_res == gp7::CompileResult::Quit) {
          pack_manager->Stop();
          return gp7::kExitOk;
        }
        if (c_res == gp7::CompileResult::Error) {
          pack_manager->Stop();
          return kCouldNotStart;
        }
#else
        std::fprintf(stderr,
                     "netplay: %d of %d parts are still missing; compile all parts first.\n",
                     initial_pack_status.total - initial_pack_status.ready,
                     initial_pack_status.total);
        return kNativeCodeMissing;
#endif
      } else if (interactive_run && ui_settings.compile_mode == "first") {
#ifdef GP7RUNTIME_WITH_GP7VIDEO
        gp7::CompileScreenOptions c_opts;
#ifdef MP7_RECOMP_VERSION
        c_opts.version = MP7_RECOMP_VERSION;
#endif
        c_opts.netplay = false;
        c_opts.initial_status = initial_pack_status;
        c_opts.log_path = user_path / "Logs" / "pack_build.log";
        const gp7::CompileResult c_res = gp7::RunCompileScreen(*pack_manager, c_opts);
        if (c_res == gp7::CompileResult::Quit) {
          pack_manager->Stop();
          return gp7::kExitOk;
        }
        if (c_res == gp7::CompileResult::StartNow) {
          pack_manager->SetMode(gp7::PackManager::Mode::Background);
          start_packs_in_background = true;
        }
#endif
      } else if (interactive_run && ui_settings.compile_mode == "play") {
        start_packs_in_background = true;
      }
    }
  }
  // Resolve save root (folder holding GC/) and migrate old saves (copy-only) before mounting.
  {
    const fs::path pack_dir = overlays.empty()
                                  ? fs::path()
                                  : overlays.parent_path() / (std::string("g") + region.id + "_packs");
    const int packs_ready = initial_pack_status.valid
                                ? initial_pack_status.ready
                                : gp7::session::CountCompiledPacks(pack_dir, LibrarySuffix());
    const int packs_total = initial_pack_status.valid ? initial_pack_status.total : 129;
    const std::string compile_mode = netplay_on ? "netplay (all required)" : ui_settings.compile_mode;
    const std::string module_stamp = OverlayStamp(module);
    const std::string overlays_stamp = OverlayStamp(overlays);
    gp7::session::PrintLoadSummary(region.name, region.id, region.revision, packs_ready, packs_total,
                                   compile_mode, module_stamp, overlays_stamp);
  }
  const bool interactive_saves =
      windowed && !seconds_set && script.empty() && automation.empty() &&
      !deterministic_flag && start_at.empty() && !precompile_shaders &&
      !headless_set && !netplay_check_set && !std::getenv("GP7_NETPLAY_TEST_POKE");
  fs::path save_dir_path = save_dir.empty() ? fs::path() : fs::path(save_dir);
#ifdef _WIN32
  if (!save_dir.empty())
    save_dir_path = WideOption(L"--save-dir");
#endif
  const gp7::SaveRootResult save_resolved = gp7::ResolveSaveRoot(
      {save_dir_path,
       user_path,
       interactive_saves});
  const fs::path save_root = save_resolved.root;
  std::printf("[native] saves: %s (%s)\n",
              save_root.empty() ? "none" : gp7::PathToUtf8(save_root / "GC").c_str(),
              save_resolved.reason.c_str());
  if (!save_root.empty() && (interactive_saves || !save_dir_path.empty()))
    gp7::MigrateSavesIfNeeded(save_root, user_path, exe_dir, {}, {region.save_folder, region.game_code});
  gp7::NativeHost host(core, save_root);
  if (region.pal) {
    const std::string &language = language_flag.empty() ? ui_settings.language : language_flag;
    host.SetLanguage(static_cast<gp7::u8>(gp7::ConsoleLanguage(language)));
    std::printf("[native] language: %s\n", language.c_str());
  } else if (!language_flag.empty()) {
    std::fprintf(stderr, "[native] --language is for the European game only; ignored\n");
  }
  gp7::cheats::Engine cheats;
  LoadCheats(cheats, core, user_path);
  if (cheats.Any())
    host.SetCheats(&cheats);

  gp7::RandomizerConfig randomizer_config;
  if (have_config) {
    randomizer_config.enabled = ui_settings.randomizer_enabled;
    randomizer_config.seed = ui_settings.randomizer_seed;
    randomizer_config.shuffle_minigames = ui_settings.randomizer_shuffle_minigames;
    randomizer_config.shuffle_board_spaces = ui_settings.randomizer_shuffle_board_spaces;
    randomizer_config.randomize_orb_prices = ui_settings.randomizer_randomize_orb_prices;
    randomizer_config.randomize_starting_coins = ui_settings.randomizer_randomize_starting_coins;
  }
  if (randomizer_flag >= 0)
    randomizer_config.enabled = (randomizer_flag == 1);
  if (randomizer_seed_set)
    randomizer_config.seed = randomizer_seed_flag;
  randomizer_config.allow_mic_spaces = !no_mic && !party_mode;

  gp7::Randomizer randomizer(randomizer_config, region.randomizer);
  if (randomizer_config.enabled) {
    host.SetRandomizer(&randomizer);
    std::printf("[native] randomizer: enabled seed=%u mg=%d sp=%d orb=%d coins=%d mic=%d\n",
                randomizer_config.EffectiveSeed(),
                randomizer_config.shuffle_minigames ? 1 : 0,
                randomizer_config.shuffle_board_spaces ? 1 : 0,
                randomizer_config.randomize_orb_prices ? 1 : 0,
                randomizer_config.randomize_starting_coins ? 1 : 0,
                randomizer_config.allow_mic_spaces ? 1 : 0);
  }

  std::unique_ptr<gp7::Netplay> netplay;
  std::string fingerprint;
  gp7::Netplay::CardExchange card_exchange;
  const StaticRecompModuleDesc *const desc = core.Module();
  if (netplay_on) {
    // What all sides must share. Built modules differ between PCs (-march=native),
    // so the module counts by its folder (a hash of its inputs) and the hashes of
    // the guest code it covers, not by its bytes.
    const std::uint64_t chunks = gp7::Netplay::HashRam(
        reinterpret_cast<const std::uint8_t *>(desc->chunk_hashes), desc->num_chunk_ranges * sizeof(std::uint64_t));
    // The nickname and the address are not in it: they can differ. Nor are the input delay
    // (the host settles it at the start) and the memory card (compared after its copy).
    const auto describe = [&] {
      std::string text;
      text += "protocol=gp7-netplay " + std::to_string(gp7::net::kProtocolVersion) + "\n";
      text += std::string("region=") + region.id + " rev " + std::to_string(region.revision) +
              (region.pal ? " tv=50" : " tv=60") + "\n";
      text += "game_id=" + std::string(desc->game_id) + "\n";
      text += "game_sys=" + Hex(HashFolder(game / "sys", true)) + "\n";
      text += "game_files=" + Hex(HashFolder(game / "files", false)) + "\n";
      text += "module=" + gp7::PathToUtf8(module.parent_path().filename()) +
              " chunks=" + std::to_string(desc->num_chunk_ranges) + " code=" + Hex(chunks) + "\n";
      text += "overlays=" + OverlayStamp(overlays) + "\n";
      // Running patched code in one go moves the points where interrupts arrive, so in 16:9
      // this can't play with 0.3.11 and older (or with a module from then).
      text += "patch_set=" + std::string(aspect == "16:9" ? "16:9 Widescreen" : "none") +
              (aspect == "16:9" && core.ChainsPatchedCode() ? " chained" : "") + "\n";
      text += "aspect=" + aspect + "\n";
      text += "native_io=" + parts + "\n";
      // Not the GPU backend: with a GPU renderer guest RAM doesn't depend on it (EFB and XFB
      // copies stay in VRAM, gp7video's video_core.cpp), so every player picks their own
      // (Vulkan, D3D12, D3D11, Metal). Dolphin's Null backend and no renderer write different RAM.
      const std::string video_class = video_backend == "Vulkan" || video_backend == "D3D12" || video_backend == "D3D" ||
                                                  video_backend == "Metal"
                                          ? std::string("gpu")
                                          : video_backend.empty() ? std::string("none") : video_backend;
      text += "video=" + video_class + "\n";
      text += "deterministic=1 rtc=" + std::to_string(rtc) + "\n";
      text += "ram_check=" + std::to_string(netplay_options.hash_interval) + "\n";
      text += "start_at=" + (start_at.empty() ? std::string("none") : start_at + " players=" + std::to_string(players)) + "\n";
      char seconds[32];
      std::snprintf(seconds, sizeof(seconds), "%.3f", run.seconds);
      text += "seconds=" + std::string(seconds) + "\n";
      // The cheat codes that run (cheats.hpp): one side with a code would change game memory.
      const std::string codes = cheats.Describe();
      text += "codes=" + (codes.empty() ? std::string("none")
                                        : Hex(gp7::Netplay::HashRam(
                                              reinterpret_cast<const std::uint8_t *>(codes.data()), codes.size()))) +
              "\n";
      // Append randomizer fingerprint only when enabled so non-randomizer netplay stays compatible.
      const std::string rand_fp = randomizer_config.Fingerprint();
      if (!rand_fp.empty())
        text += rand_fp + "\n";
      std::fprintf(stderr, "netplay: compatibility fingerprint %s\n",
                   Hex(gp7::Netplay::HashRam(reinterpret_cast<const std::uint8_t *>(text.data()), text.size())).c_str());
      return text;
    };
    if (windowed) {  // (the window opens after the lobby)
      netplay_options.wait = [&window] { return !window || window->Pump(); };
      netplay_options.controllers = [&window] {
        int count = 1;
        for (int pad = 1; window && pad < 4; ++pad)
          if (window->Pad(pad).isConnected)
            count = pad + 1;
        return count;
      };
    }
    if (netplay_lobby) {
      netplay_options.max_players = netplay_players ? netplay_players : 4;
      netplay_options.players = 0;
    } else {
      netplay_options.players = netplay_players ? netplay_players : 2;
    }
    netplay_options.field_seconds = region.pal ? gp7::kPalFieldSeconds : gp7::kFieldSeconds;
    netplay_options.on_waiting = [](bool waiting) { gp7::session::SetWaitingForNetplay(waiting); };
    netplay = std::make_unique<gp7::Netplay>(netplay_options);
    // Save sync (card_sync.hpp): the host sends its card and settings memory; a joiner
    // plays on a copy in {user}/GC/Netplay/Card A (emptied at every session), so its own
    // saves stay as they are and nothing written in netplay reaches them. The host plays
    // on its own card as always (saves made in netplay are kept on the host only).
    gp7::Netplay::CardExchange exchange;
    exchange.collect = [&](gp7::card_sync::Card *card, std::string *why) {
      card->present = host.SlotAIsGciFolder();
      card->sram = host.Sram();
      return !card->present || gp7::card_sync::Collect(host.GciFolderPath(), desc->game_id, &card->files, why);
    };
    exchange.apply = [&](const gp7::card_sync::Card &card, std::string *why) {
      host.SetSram(card.sram);
      if (!card.present || save_root.empty()) {
        if (card.present)
          std::fprintf(stderr, "netplay: the host has a memory card; this side needs a save folder (--save-dir or --user-dir)\n");
        return true;  // the card lines differ unless neither side has a card
      }
      const fs::path session = save_root / "GC" / "Netplay" / "Card A";
      if (!gp7::card_sync::WriteFolder(session, card.files, why))
        return false;
      host.UseCardFolder(session);
      std::fprintf(stderr, "netplay: playing on the host's memory card (copy in %s; your own saves are not used)\n",
                   gp7::PathToUtf8(session).c_str());
      return true;
    };
    exchange.describe = [&] {
      std::string text;
      // The card each side will play with: the host's own, the joiner's session copy of it
      // (read back from the disk, so this also proves the copy is byte-identical).
      std::string card_line = "none";
      if (host.SlotAIsGciFolder()) {
        gp7::card_sync::Card card;
        card.present = true;
        std::string card_error;
        card_line = gp7::card_sync::Collect(host.GciFolderPath(), desc->game_id, &card.files, &card_error)
                        ? Hex(gp7::card_sync::Hash(card)) + " files=" + std::to_string(card.files.size())
                        : "unreadable";
        if (!card_error.empty())
          std::fprintf(stderr, "netplay: memory card: %s\n", card_error.c_str());
      }
      text += "card=" + card_line + "\n";
      text += "sram=" + Hex(gp7::Netplay::HashRam(host.Sram().data(), host.Sram().size())) + "\n";
      return text;
    };
    fingerprint = describe();
    card_exchange = std::move(exchange);
  }
  if (netplay_lobby) {
    // Before the game's own window and renderer. The party's start comes from the lobby.
    gp7::LobbyScript script_file;
    if (!lobby_script.empty() && !script_file.Load(lobby_script, &error)) {
      std::fprintf(stderr, "--netplay-lobby-script: %s\n", error.c_str());
      return kCouldNotStart;
    }
    netplay->Open(fingerprint, card_exchange);  // (a failure shows in the lobby)
    gp7::LobbyResult lobby = gp7::LobbyResult::Error;
    if (!lobby_script.empty() && !windowed) {
      lobby = gp7::RunLobbyHeadless(*netplay, script_file);
    } else {
#ifdef GP7RUNTIME_WITH_GP7VIDEO
      gp7::LobbyWindowOptions lobby_options;
#ifdef MP7_RECOMP_VERSION
      lobby_options.version = MP7_RECOMP_VERSION;
#endif
      lobby_options.address = netplay_options.address;
      lobby_options.port = netplay_options.port;
      lobby_options.script = lobby_script.empty() ? nullptr : &script_file;
      lobby = gp7::RunLobbyWindow(*netplay, lobby_options);
#else
      std::fprintf(stderr, "--netplay-lobby needs the renderer build (GP7RUNTIME_WITH_GP7VIDEO)\n");
#endif
    }
    if (lobby == gp7::LobbyResult::Left) {
      gp7::HostLog::Get().SetExitReason("netplay lobby closed");
      return gp7::kExitOk;
    }
    if (lobby == gp7::LobbyResult::Error)
      return kCouldNotStart;
    if (lobby == gp7::LobbyResult::Failed) {
      std::fprintf(stderr, "netplay: no party; exit code %d\n", netplay->ExitCode());
      return netplay->ExitCode();
    }
  }
  std::unique_ptr<gp7::VideoPort> video;
  gp7::SetThreadPlacement(pin_threads < 0 ? windowed : pin_threads == 1);
  if (!video_backend.empty() && video_backend != "none") {
#ifdef GP7RUNTIME_WITH_GP7VIDEO
    if (windowed) {
      const bool wide = aspect == "16:9" || aspect == "stretch";
      // Key and gamepad layout: config.ini [Controls] (local only, never sent to a peer).
      window = gp7::Window::Open("Mario Party 7", wide ? 1280 : 960, 720, fullscreen,
                                 user_path.empty() ? gp7::DefaultControlBindings()
                                                   : gp7::LoadControlsFromUserDir(user_path),
                                 party_mode, /*party_lobby=*/true,
                                 party_seats_configured
                                     ? std::optional<gp7::party::Seats>(configured_party_seats)
                                     : std::nullopt);
      if (!window)
        return kCouldNotStart;
    }
    video = gp7::MakeGp7Video(core, video_backend, window.get(), gpu_thread && !run.deterministic, user_path, aspect,
                              fps_overlay, graphics);
    if (!video)
      return kCouldNotStart;
#else
    std::fprintf(stderr, "--video: built without the renderer (GP7RUNTIME_WITH_GP7VIDEO)\n");
    return kCouldNotStart;
#endif
  } else {
    video = gp7::MakeNullVideo(core);
  }
  core.SetVideo(video.get());
  const auto devices = gp7::InstallDevices(core, *video);
  host.SetFieldCycles([devices = devices.get()] { return gp7::ViFieldCycles(*devices); });
  if (audio != "none" && audio != "cubeb") {
    std::fprintf(stderr, "--audio: none, cubeb or sdl (= cubeb)\n");
    return kCouldNotStart;
  }
  gp7::SetAudioMachine(core, *devices, user_path, exe_dir,
                       audio == "cubeb", static_cast<float>(volume) / 100.0f);
  // The time base counts 40.5 MHz ticks; the library's clock adds the bias at 0x800030D8.
  if (!gp7::Boot(core, game, rtc * (gp7::Machine::kCyclesPerSecond / 12)))
    return kBadGame;  // no sys/fst.bin or main.dol, a section that doesn't fit
#ifdef GP7RUNTIME_WITH_GP7VIDEO
  // Shots of the script go next to it as <shot dir>/<name>.png (--shots <folder>).
  if (video_backend != "" && video_backend != "none")
    host.SetShot([](const std::string &path) { gp7video::SaveScreenshot(path); }, shots);
#endif
  if (!script.empty() && !host.LoadScript(script, &error)) {
    std::fprintf(stderr, "--replay: %s\n", error.c_str());
    return kCouldNotStart;
  }
  {
    const char *wav = std::getenv("MP7_MIC_TEST_WAV");
    host.SetMicrophone(no_mic ? gp7::NativeHost::Mic::Off
                       : wav && *wav ? gp7::NativeHost::Mic::TestWav
                       : window ? gp7::NativeHost::Mic::Device
                                : gp7::NativeHost::Mic::Off);
  }
  if (window) {
    host.SetWindow(window.get());
#ifdef GP7RUNTIME_WITH_GP7VIDEO
    host.SetWindowExtras(user_path.empty() ? fs::path() : user_path / "ScreenShots", show_fps,
                         [] { gp7video::SurfaceResized(); },
                         [] { gp7video::SetPerformanceOverlay(!gp7video::PerformanceOverlay()); });
#endif
    run.pace = !unthrottled;  // in a window: real time, unless asked otherwise
  }
  if (!automation.empty())
    host.SetAutomation(automation);
  if (!start_at.empty())
    host.StartAt(start_at, players);
  gp7::Install(host, std::move(options));
  ReportMods(user_path, exe_dir);

  if (netplay_on && !netplay_lobby) {
    if (window)
      window->SetTitle(netplay_options.host
                           ? "Mario Party 7 - waiting for " + std::string(netplay_options.players == 2 ? "the other player" : "the other players") +
                                 " on port " + std::to_string(netplay_options.port) + " (close to cancel)"
                           : "Mario Party 7 - connecting to " + netplay_options.address + " (close to cancel)");
    int code = 0;
    if (!netplay->Connect(fingerprint, card_exchange, &code)) {
      if (netplay->Cancelled())
        return gp7::kExitOk;
      std::fprintf(stderr, "netplay: no connection; exit code %d\n", code);
      return code;
    }
  }
  if (netplay) {
    host.SetNetplay(netplay.get());
    if (window)
      window->SetTitle("Mario Party 7 - playing with " + netplay->PeerNames());
  }

  // As in the runner, achievements stay off in netplay (and do nothing without RL_SESSION).
  // Their conditions are addresses in the USA game's memory; in another region they would read
  // something else and could unlock by accident.
  const bool usa = std::string_view(region.id) == "GP7E01";
  if (!usa && std::getenv("RL_SESSION"))
    std::fprintf(stderr, "[native] achievements are only available with the USA version\n");
  if (usa && !netplay_on)
    host.StartAchievements();

  // Save states (.gp7state in {data}/StateSaves; off in netplay).
  gp7::SaveStateManager::Config state_cfg;
  state_cfg.core = &core;
  state_cfg.devices = devices.get();
  state_cfg.video = video.get();
  state_cfg.host = &host;
  state_cfg.state_dir = !user_path.empty() ? user_path / "StateSaves"
                                           : (save_root.empty() ? fs::path() : save_root / "StateSaves");
  state_cfg.region_id = region.id;
  state_cfg.revision = static_cast<std::uint8_t>(region.revision);
  state_cfg.widescreen_16_9 = (aspect == "16:9");
  state_cfg.initial_aspect = aspect;
#ifdef MP7_RECOMP_VERSION
  state_cfg.app_version = MP7_RECOMP_VERSION;
#endif
  state_cfg.renderer = video_backend.empty() ? "none"
                       : (video_backend == "D3D" ? "D3D11" : video_backend);
  if (video && video->StateVideoKind() == 2) {
    state_cfg.internal_resolution =
        graphics.efb_scale == 0 ? "auto" : (std::to_string(graphics.efb_scale) + "x");
    state_cfg.antialiasing = graphics.msaa <= 1
                                 ? "none"
                                 : ((graphics.ssaa ? std::string("ssaa") : std::string("msaa")) +
                                    std::to_string(graphics.msaa));
  }
  state_cfg.overlay_stamp = OverlayStamp(overlays);
  state_cfg.netplay = netplay_on;
#ifdef GP7RUNTIME_WITH_GP7VIDEO
  if (!video_backend.empty() && video_backend != "none")
    state_cfg.show_osd = [](const std::string &msg, int duration_ms) {
      gp7video::ShowOsdMessage(msg, duration_ms);
    };
#endif
  gp7::SaveStateManager state_mgr(std::move(state_cfg));
  core.SetStateHook([](void *ctx) { static_cast<gp7::SaveStateManager *>(ctx)->RunPending(); },
                    &state_mgr);
  host.SetStateSlotCallback([&state_mgr](int slot, bool save) {
    if (save)
      state_mgr.QueueSaveSlot(slot);
    else
      state_mgr.QueueLoadSlot(slot);
  });
  if (!scheduled_state_ops.empty() || stop_at_field > 0) {
    host.SetFieldTrigger([&](gp7::u64 field) {
      for (auto &op : scheduled_state_ops) {
        if (!op.fired && field == op.field) {
          op.fired = true;
          if (op.save)
            state_mgr.QueueSaveFile(op.path);
          else
            state_mgr.QueueLoadFile(op.path, {}, true);
        }
      }
      if (stop_at_field > 0 && field >= stop_at_field)
        core.RequestStop();
    });
  }
  if (!load_state_path.empty()) {
#ifdef _WIN32
    if (const fs::path wide = WideOption(L"--load-state"); !wide.empty())
      load_state_path = wide;
#endif
    if (!fs::is_regular_file(load_state_path, ec)) {
      std::fprintf(stderr, "savestate not found: %s\n", gp7::PathToUtf8(load_state_path).c_str());
      return kCouldNotStart;
    }
    state_mgr.QueueLoadFile(load_state_path, gp7::PathToUtf8(load_state_path.filename()), true);
  }

  const auto started = std::chrono::steady_clock::now();
  if (pack_manager && start_packs_in_background) {
    pack_manager->SetMode(gp7::PackManager::Mode::Background);
    pack_manager->Start();
  }
  game_running.store(true, std::memory_order_release);
  gp7::session::MonitorConfig mon_cfg;
  mon_cfg.game_running = &game_running;
  mon_cfg.ram = core.Ram();
  mon_cfg.ram_size = core.RamSize();
  mon_cfg.pal = region.pal;
  mon_cfg.video_snapshot = [&video_backend]() -> gp7::session::VideoSnapshot {
    gp7::session::VideoSnapshot snap;
#ifdef GP7RUNTIME_WITH_GP7VIDEO
    if (!video_backend.empty() && video_backend != "none" && gp7video::IsInitialized()) {
      const gp7video::VideoCounts c = gp7video::GetVideoCounts();
      snap.swaps = c.swaps;
      snap.presented = c.presented;
      snap.shaders = static_cast<std::uint64_t>(c.shaders);
      snap.active = true;
    }
#else
    (void)video_backend;
#endif
    return snap;
  };
  mon_cfg.window_suppressed = [&window]() -> bool { return window && window->IsWatchdogSuppressed(); };
  gp7::session::StartMonitor(std::move(mon_cfg));
  gp7::PlaceThisThread(gp7::ThreadRole::Guest);
  gp7::crash::SetThreadRole("guest");
  int result = core.Run(run);
  game_running.store(false, std::memory_order_release);
  gp7::session::StopMonitor();
  gp7::crash::SetCpuState(nullptr);
  if (result == 0 && run.seconds > 0 &&
      static_cast<double>(core.Cycles()) / gp7::Machine::kCyclesPerSecond >= run.seconds)
    gp7::HostLog::Get().SetExitReason("time limit");
  mp7::hle::SetRelPrefetchCallback({});
  if (pack_manager)
    pack_manager->Stop();
  if (result == 0 && state_mgr.LastFailed() && (!load_state_path.empty() || !scheduled_state_ops.empty()))
    result = kCouldNotStart;
  if (print_ram_hash) {
    const std::uint64_t h = gp7::Netplay::HashRam(core.Ram(), core.RamSize());
    std::fprintf(stderr, "[savestate] ram_hash=%s field=%llu\n", Hex(h).c_str(),
                 static_cast<unsigned long long>(core.Fields()));
  }
  host.FlushSram();
  host.ShutdownAchievements();
  if (result == gp7::kExitNativeMiss) {
    const std::string file = gp7::HostLog::Get().WriteMissReport(
        core.MissLine(), "game: " + std::string(region.id) + " revision " + std::to_string(region.revision) + "\nmodule: " +
                             gp7::PathToUtf8(module) + "\noverlays: " +
                             (overlays.empty() ? std::string("none") : gp7::PathToUtf8(overlays)) + "\n");
    if (!file.empty())
      std::fprintf(stderr, "[native] wrote Logs/%s\n", file.c_str());
  }
  const double real =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
  core.PrintStats();
  if (std::getenv("GP7_THREADS")) {
    DumpThreads(core);
    for (std::uint32_t at : {0x00307FA0u, 0x003084A0u, 0x0039DFA0u})
      std::fprintf(stderr, "[ram] %08X: %08X %08X %08X %08X\n", at, Be32(core, at),
                   Be32(core, at + 4), Be32(core, at + 0x10000), Be32(core, at + 0x30000));
  }
  // GP7_RAM_PEEK=<address>[,<address>...]: the 32-bit words there at the end (tests).
  if (const char *peek = std::getenv("GP7_RAM_PEEK")) {
    for (const char *p = peek; *p;) {
      char *end = nullptr;
      const std::uint32_t at = static_cast<std::uint32_t>(std::strtoul(p, &end, 16));
      if (end == p)
        break;
      if ((at & 0x1FFFFFFFu) + 4 <= core.RamSize())
        std::fprintf(stderr, "[ram] %08X: %08X\n", at, Be32(core, at & 0x1FFFFFFFu));
      p = *end == ',' ? end + 1 : end;
    }
  }
  mp7::host::Registry::PrintStats();
  std::fprintf(stderr, "[native] %.2f s real time\n", real);
  if (netplay) {
    const int code = netplay->Finish(core.Fields(), core.Ram(), core.RamSize(), result);
    if (code != result) {
      std::fprintf(stderr, "netplay: exit code %d\n", code);
      return code;
    }
  }
  if (result == 0 && !host.StartAtReached()) {
    std::fprintf(stderr, "[native] --start-at: the target wasn't reached; exit code %d\n", gp7::kExitStartAtNotReached);
    gp7::HostLog::Get().SetExitReason("start-at target not reached");
    return gp7::kExitStartAtNotReached;
  }
  // A player's session (--window) that ended normally exits 0 even after an alert, so the
  // launcher shows no error; the [alert] lines stay in Logs/host.log. Headless runs (tests,
  // batches) still fail with 9.
  if (s_alerted && result == 0) {
    if (windowed) {
      std::fprintf(stderr, "[native] an alert was raised (see [alert] lines); exit code 0 in a window\n");
      return gp7::kExitOk;
    }
    std::fprintf(stderr, "[native] an alert was raised (see [alert] lines); exit code %d\n", gp7::kExitAlert);
    return gp7::kExitAlert;
  }
  return result;
}

} // namespace
