// Headless Mario Party 7 (GP7E01, GP7P01, GP7J01) disc extractor & setup helper for RecompLauncher.
// Writes strictly under --data (<recompdata>), emits `progress <0-1> <text>` lines,
// and prints `wrong-input game <reason>` on an invalid disc/folder.

#include "moderngekko/game.hpp"
#include "moderngekko/module_abi.h"  // STATICRECOMP_ABI_VERSION, for the stamps

#include "mp7_generator_hash.h"  // written by tools/generator_hash.cmake
#include "mp7_overlays.hpp"
#include "mp7_region.hpp"

#include "DiscIO/DiscExtractor.h"
#include "DiscIO/Filesystem.h"
#include "DiscIO/Volume.h"

#include <SDL3/SDL.h>

#include <mbedtls/md.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <unistd.h>
#endif
#if defined(__linux__)
#include <sys/prctl.h>
#endif

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <sys/sysctl.h>
#endif

namespace fs = std::filesystem;

namespace
{
// The game's region (USA, Europe or Japan) is mp7::ActiveRegion(): UseRegionOf sets it as soon
// as the disc or the extracted folder is known.
std::string RegionFile(std::string_view suffix)
{
  return std::string("g") + mp7::ActiveRegion().id + std::string(suffix);
}

// "USA (GP7E01) Rev 1, Europe (GP7P01) Rev 0, Japan (GP7J01) Rev 0"
std::string SupportedDiscs()
{
  std::string text;
  for (const mp7::Region* region : mp7::AllRegions())
  {
    text += std::string(text.empty() ? "" : ", ") + region->name + " (" + region->id + ") Rev " +
            std::to_string(region->revision);
  }
  return text;
}

// The part of the whole progress bar that the current stage fills, by how long the
// stages take. Only the main thread changes it.
double g_stage_start = 0.0;
double g_stage_end = 0.15;
double g_last_progress = 0.0;
std::mutex g_progress_mutex;

void SetProgressStage(double start, double end)
{
  g_stage_start = start;
  g_stage_end = end;
}

// fraction is within the stage. The bar never goes back.
void EmitProgress(double fraction, std::string_view message)
{
  const std::lock_guard lock(g_progress_mutex);
  const double total = g_stage_start + (g_stage_end - g_stage_start) * std::clamp(fraction, 0.0, 1.0);
  g_last_progress = std::max(g_last_progress, total);
  std::cout << "progress " << std::fixed << std::setprecision(3) << g_last_progress << ' ' << message
            << '\n'
            << std::flush;
}

// Strict setup, the default (the game's program, MP7NativeHost, has no JIT): setup either
// leaves a fully native game or fails. setup.ok and StaticRecompModules/module.ok are
// written only at the end, a failure has its own exit code, and Logs/setup.log says why.
// MP7_STRICT_SETUP=0 (development only, for the old runner): the old behaviour, where a
// failed compile leaves setup.ok and the game falls back to the JIT.
constexpr int kExitNoCompiler = 6;     // no usable compiler or recompiler next to setup
constexpr int kExitCompileFailed = 7;  // recompiling, compiling or linking failed
constexpr int kExitNoSpace = 8;        // the data folder is full or can't be written
constexpr int kExitAlreadyRunning = 9;

bool StrictSetup()
{
  static const bool strict = [] {
    const char* value = std::getenv("MP7_STRICT_SETUP");
    return !(value && std::string_view(value) == "0");
  }();
  return strict;
}

fs::path g_setup_log;  // set once the data folder is known, only in strict mode
// Why the last native build couldn't start: true if the tools were missing.
bool g_no_compiler = false;

void SetupLog(std::string_view line)
{
  if (g_setup_log.empty())
    return;
  std::ofstream out(g_setup_log, std::ios::app);
  const std::time_t now = std::time(nullptr);
  std::tm parts{};
#if defined(_WIN32)
  localtime_s(&parts, &now);
#else
  localtime_r(&now, &parts);
#endif
  char stamp[32] = {};
  std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &parts);
  out << stamp << ' ' << line << '\n';
}

void EmitWrongInput(std::string_view reason)
{
  std::cout << "wrong-input game " << reason << '\n' << std::flush;
  std::cerr << reason << '\n';
  SetupLog(std::string("wrong input: ") + std::string(reason));
}

std::uint32_t ReadBE32(const std::vector<std::uint8_t>& buf, std::size_t off)
{
  return (static_cast<std::uint32_t>(buf[off]) << 24) |
         (static_cast<std::uint32_t>(buf[off + 1]) << 16) |
         (static_cast<std::uint32_t>(buf[off + 2]) << 8) |
         static_cast<std::uint32_t>(buf[off + 3]);
}

bool IsBranchLink(std::uint32_t w)
{
  return (w >> 26) == 18u && (w & 3u) == 1u;
}

std::optional<std::uint32_t> BranchTarget(std::uint32_t w, std::uint32_t pc)
{
  const std::uint32_t op = w >> 26;
  if (op == 18u && (w & 2u) == 0u)
  {
    std::int32_t li = static_cast<std::int32_t>(w & 0x03FFFFFCu);
    if (li & 0x02000000)
      li -= 0x04000000;
    return static_cast<std::uint32_t>(static_cast<std::int64_t>(pc) + li);
  }
  if (op == 16u && (w & 2u) == 0u)
  {
    std::int32_t bd = static_cast<std::int32_t>(w & 0xFFFCu);
    if (bd & 0x8000)
      bd -= 0x10000;
    return static_cast<std::uint32_t>(static_cast<std::int64_t>(pc) + bd);
  }
  return std::nullopt;
}

std::optional<std::uint32_t> DetectSdkIdlePc(const fs::path& main_dol)
{
  std::ifstream in(main_dol, std::ios::binary);
  if (!in)
    return std::nullopt;
  std::vector<std::uint8_t> dol((std::istreambuf_iterator<char>(in)),
                                std::istreambuf_iterator<char>());
  if (dol.size() < 0x100)
    return std::nullopt;

  for (std::size_t sec = 0; sec < 7; ++sec)
  {
    const std::uint32_t off = ReadBE32(dol, sec * 4);
    const std::uint32_t addr = ReadBE32(dol, 0x48 + sec * 4);
    const std::uint32_t size = ReadBE32(dol, 0x90 + sec * 4);
    if (size < 12 || static_cast<std::size_t>(off) + size > dol.size())
      continue;
    const std::size_t count = size / 4;
    for (std::size_t i = 2; i + 1 < count; ++i)
    {
      const std::uint32_t w2 = ReadBE32(dol, off + i * 4);
      const std::uint32_t pc = addr + static_cast<std::uint32_t>(i * 4);
      if ((w2 >> 26) != 16u || (w2 & 1u) != 0u || ((w2 >> 21) & 31u) != 12u)
        continue;
      const auto target = BranchTarget(w2, pc);
      if (!target || *target != pc - 8u)
        continue;
      const std::uint32_t w0 = ReadBE32(dol, off + (i - 2) * 4);
      const std::uint32_t w1 = ReadBE32(dol, off + (i - 1) * 4);
      const std::uint32_t prev = i >= 3 ? ReadBE32(dol, off + (i - 3) * 4) : 0u;
      const std::uint32_t next = ReadBE32(dol, off + (i + 1) * 4);
      const bool lwz_r13 = (w0 >> 26) == 32u && ((w0 >> 16) & 31u) == 13u;
      const bool cmp_zero = ((w1 >> 26) == 10u || (w1 >> 26) == 11u) && (w1 & 0xFFFFu) == 0u &&
                            ((w1 >> 16) & 31u) == ((w0 >> 21) & 31u);
      if (lwz_r13 && cmp_zero && IsBranchLink(prev) && IsBranchLink(next))
        return *target;
    }
  }
  return std::nullopt;
}

void EnsureDataDirectories(const fs::path& data_dir)
{
  std::error_code ec;
  fs::create_directories(data_dir / "Cache" / "Shaders", ec);
  fs::create_directories(data_dir / "Logs", ec);
  fs::create_directories(data_dir / "GameSettings", ec);
}

void EnsureFourGameCubePorts(const fs::path& data_dir)
{
  const fs::path dolphin_ini = data_dir / "Config" / "Dolphin.ini";
  std::error_code ec;
  fs::create_directories(dolphin_ini.parent_path(), ec);
  if (fs::is_regular_file(dolphin_ini, ec))
    return;
  std::ofstream out(dolphin_ini, std::ios::trunc);
  if (!out)
    return;
  out << "[Core]\n"
         "SIDevice0 = 6\n"
         "SIDevice1 = 6\n"
         "SIDevice2 = 6\n"
         "SIDevice3 = 6\n"
         "SlotA = 8\n"
         "SlotB = 4\n";
}

void EnsureDefaultControllerConfig(const fs::path& data_dir)
{
  const fs::path pad_ini = data_dir / "Config" / "GCPadNew.ini";
  std::error_code ec;
  if (fs::is_regular_file(pad_ini, ec))
    return;
  fs::create_directories(pad_ini.parent_path(), ec);

  SDL_SetHint(SDL_HINT_JOYSTICK_WGI, "0");
  SDL_SetHint(SDL_HINT_JOYSTICK_ENHANCED_REPORTS, "1");
  SDL_SetHint(SDL_HINT_JOYSTICK_DIRECTINPUT, "1");
  SDL_SetHint("SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD", "1");

  std::vector<std::string> gamepads;
  if (SDL_Init(SDL_INIT_GAMEPAD | SDL_INIT_JOYSTICK))
  {
    SDL_UpdateJoysticks();
    std::unordered_map<std::string, int> counts;
    int count = 0;
    if (SDL_JoystickID* ids = SDL_GetJoysticks(&count))
    {
      for (int i = 0; i < count && gamepads.size() < 4; ++i)
      {
        const bool is_pad = SDL_IsGamepad(ids[i]);
        const char* raw = is_pad ? SDL_GetGamepadNameForID(ids[i]) : SDL_GetJoystickNameForID(ids[i]);
        const std::string name = (raw && *raw) ? raw : "Unknown Controller";
        const int dev_id = counts[name]++;
        if (is_pad)
          gamepads.push_back("SDL/" + std::to_string(dev_id) + "/" + name);
      }
      SDL_free(ids);
    }
    SDL_Quit();
  }

  std::ofstream out(pad_ini, std::ios::trunc);
  if (!out)
    return;

  if (!gamepads.empty())
  {
    for (std::size_t i = 0; i < 4; ++i)
    {
      out << "[GCPad" << (i + 1) << "]\n";
      if (i >= gamepads.size())
      {
        if (i == 1 && gamepads.size() == 1)
        {
          out << "Device = " << gamepads[0] << '\n'
              << "Microphone/Button = Back | `Shoulder L`\n";
        }
        continue;
      }
      out << "Device = " << gamepads[i] << '\n'
          << "Buttons/A = `Button A`\n"
             "Buttons/B = `Button B`\n"
             "Buttons/X = `Button X`\n"
             "Buttons/Y = `Button Y`\n"
             "Buttons/Z = `Shoulder R`\n"
             "Buttons/Start = Start\n"
             "Main Stick/Up = `Left Y+`\n"
             "Main Stick/Down = `Left Y-`\n"
             "Main Stick/Left = `Left X-`\n"
             "Main Stick/Right = `Left X+`\n"
             "Main Stick/Calibration = 100.00\n"
             "C-Stick/Up = `Right Y+`\n"
             "C-Stick/Down = `Right Y-`\n"
             "C-Stick/Left = `Right X-`\n"
             "C-Stick/Right = `Right X+`\n"
             "C-Stick/Calibration = 100.00\n"
             "Triggers/L = `Trigger L`\n"
             "Triggers/R = `Trigger R`\n"
             "Triggers/L-Analog = `Trigger L`\n"
             "Triggers/R-Analog = `Trigger R`\n"
             "D-Pad/Up = `Pad N`\n"
             "D-Pad/Down = `Pad S`\n"
             "D-Pad/Left = `Pad W`\n"
             "D-Pad/Right = `Pad E`\n"
             "Rumble/Motor = `Motor L` | `Motor R`\n"
             "Microphone/Button = Back | `Shoulder L`\n";
    }
    return;
  }

  // Fallback keyboard profile so Port 1 works immediately without a controller.
#if defined(_WIN32)
  const char* kbd_device = "DInput/0/Keyboard Mouse";
  out << "[GCPad1]\n"
      << "Device = " << kbd_device << '\n'
      << "Buttons/A = Z\n"
         "Buttons/B = X\n"
         "Buttons/X = C\n"
         "Buttons/Y = V\n"
         "Buttons/Z = LSHIFT\n"
         "Buttons/Start = RETURN\n"
         "Main Stick/Up = W | UP\n"
         "Main Stick/Down = S | DOWN\n"
         "Main Stick/Left = A | LEFT\n"
         "Main Stick/Right = D | RIGHT\n"
         "Main Stick/Calibration = 100.00\n"
         "C-Stick/Up = I\n"
         "C-Stick/Down = K\n"
         "C-Stick/Left = J\n"
         "C-Stick/Right = L\n"
         "C-Stick/Calibration = 100.00\n"
         "Triggers/L = Q\n"
         "Triggers/R = E\n"
         "Triggers/L-Analog = Q\n"
         "Triggers/R-Analog = E\n"
         "D-Pad/Up = T\n"
         "D-Pad/Down = G\n"
         "D-Pad/Left = F\n"
         "D-Pad/Right = H\n"
         "Microphone/Button = M\n"
      << "[GCPad2]\n"
      << "Device = " << kbd_device << '\n'
      << "Microphone/Button = M\n"
      << "[GCPad3]\n[GCPad4]\n";
#else
  out << "[GCPad1]\n[GCPad2]\n[GCPad3]\n[GCPad4]\n";
#endif
}

// {data}/GameSettings/GP7E01.ini (or the other region's ID) holds the per-disc StaticRecompIdlePC and the player's
// own cheat codes ([Gecko], [ActionReplay] and their _Enabled lists, read by
// MP7NativeHost). Only the StaticRecompIdlePC line is written; everything else in the
// file is kept, so running setup again never loses a player's codes.
void WriteGameSettings(const fs::path& data_dir, const fs::path& main_dol)
{
  const std::uint32_t idle_pc = DetectSdkIdlePc(main_dol).value_or(mp7::ActiveRegion().core.idle_pc);
  const fs::path ini_path = data_dir / "GameSettings" / (std::string(mp7::ActiveRegion().id) + ".ini");
  std::ostringstream idle_line;
  idle_line << "StaticRecompIdlePC = 0x" << std::uppercase << std::hex << std::setw(8)
            << std::setfill('0') << idle_pc;

  std::vector<std::string> lines;
  {
    std::ifstream in(ini_path);
    for (std::string line; std::getline(in, line);)
    {
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      lines.push_back(line);
    }
  }
  const auto trimmed = [](const std::string& line) {
    const size_t first = line.find_first_not_of(" \t");
    const size_t last = line.find_last_not_of(" \t");
    return first == std::string::npos ? std::string() : line.substr(first, last - first + 1);
  };
  const auto is_idle_key = [&](const std::string& line) {
    const std::string t = trimmed(line);
    const size_t eq = t.find('=');
    return eq != std::string::npos && trimmed(t.substr(0, eq)) == "StaticRecompIdlePC";
  };
  // Drop old StaticRecompIdlePC lines anywhere; put the new one first in [Core].
  std::vector<std::string> out_lines;
  bool placed = false;
  for (const std::string& line : lines)
  {
    if (is_idle_key(line))
      continue;
    out_lines.push_back(line);
    if (!placed && trimmed(line) == "[Core]")
    {
      out_lines.push_back(idle_line.str());
      placed = true;
    }
  }
  if (!placed)
  {
    std::vector<std::string> head;
    if (out_lines.empty())
      head.push_back(std::string("# ") + mp7::ActiveRegion().id + " - Mario Party 7 (" +
                     mp7::ActiveRegion().name + ")");
    head.push_back("[Core]");
    head.push_back(idle_line.str());
    out_lines.insert(out_lines.begin(), head.begin(), head.end());
  }

  std::error_code ec;
  fs::create_directories(ini_path.parent_path(), ec);
  const fs::path part = fs::path(ini_path).concat(".building");
  {
    std::ofstream out(part, std::ios::binary | std::ios::trunc);
    if (!out)
      return;
    for (const std::string& line : out_lines)
      out << line << "\n";
    out.close();
    if (!out)
      return;
  }
  fs::rename(part, ini_path, ec);
}

bool IsValidExtractedMp7(const fs::path& game_dir)
{
  if (!fs::is_regular_file(game_dir / "sys" / "main.dol") ||
      !fs::is_regular_file(game_dir / "sys" / "boot.bin"))
    return false;
  const auto inspected = moderngekko::InspectGame(game_dir);
  return inspected && mp7::FindRegionById(inspected.metadata->disc_id);
}

std::string GameDiscId(const fs::path& game_dir)
{
  std::ifstream in(game_dir / "sys" / "boot.bin", std::ios::binary);
  char id[6] = {};
  return in.read(id, sizeof(id)) ? std::string(id, sizeof(id)) : std::string();
}

// One revision per region is supported (mp7_region.hpp): the addresses, hooks and patches are
// that revision's. It is byte 7 of boot.bin.

std::optional<int> GameRevision(const fs::path& game_dir)
{
  std::ifstream in(game_dir / "sys" / "boot.bin", std::ios::binary);
  char header[8] = {};
  if (!in.read(header, sizeof(header)))
    return std::nullopt;
  return static_cast<unsigned char>(header[7]);
}

// Makes the disc's region the active one. Prints the wrong-input line and returns false for any
// other game or revision.
bool UseRegionOf(const std::string& disc_id, std::optional<int> revision)
{
  const mp7::Region* const region = mp7::FindRegionById(disc_id);
  if (!region)
  {
    EmitWrongInput("Expected Mario Party 7, " + SupportedDiscs() +
                   (disc_id.empty() ? std::string(", but the game ID (sys/boot.bin) can't be read.") :
                                      ", but this disc is " + disc_id + "."));
    return false;
  }
  if (revision == region->revision)
  {
    mp7::SetActiveRegion(*region);
    return true;
  }
  EmitWrongInput(std::string("Expected ") + region->name + " Mario Party 7 (" + region->id + ") Rev " +
                 std::to_string(region->revision) +
                 ", found " + (revision ? "Rev " + std::to_string(*revision) : std::string("an unknown revision")) +
                 ". Supported discs: " + SupportedDiscs() +
                 ". Your saves and settings are kept.");
  return false;
}

bool UseRegionOf(const fs::path& game_dir)
{
  return UseRegionOf(GameDiscId(game_dir), GameRevision(game_dir));
}

// The region of a disc image or an extracted folder; empty if it can't be read or isn't
// Mario Party 7.
std::string SourceRegionId(const fs::path& source)
{
  std::error_code ec;
  std::string id;
  if (fs::is_directory(source, ec))
    id = GameDiscId(source);
  else if (const std::unique_ptr<DiscIO::Volume> volume = DiscIO::CreateVolume(source.string()))
    id = volume->GetGameID(volume->GetGamePartition());
  return mp7::FindRegionById(id) ? id : std::string();
}

bool CopyExtractedFolder(const fs::path& src, const fs::path& staging, std::string* error)
{
  std::error_code ec;
  std::vector<fs::path> files;
  for (const auto& entry : fs::recursive_directory_iterator(src, ec))
  {
    if (ec)
    {
      *error = "failed to scan source folder: " + ec.message();
      return false;
    }
    if (entry.is_regular_file(ec))
      files.push_back(entry.path());
  }
  const std::size_t total = std::max<std::size_t>(1, files.size());
  for (std::size_t i = 0; i < files.size(); ++i)
  {
    const fs::path rel = fs::relative(files[i], src, ec);
    const fs::path dst = staging / rel;
    fs::create_directories(dst.parent_path(), ec);
    fs::copy_file(files[i], dst, fs::copy_options::overwrite_existing, ec);
    if (ec)
    {
      *error = "failed to copy " + rel.string() + ": " + ec.message();
      return false;
    }
    if ((i + 1) % 20 == 0 || i + 1 == files.size())
    {
      const double frac = 0.05 + 0.63 * (static_cast<double>(i + 1) / static_cast<double>(total));
      EmitProgress(frac, "Copying " + rel.filename().string());
    }
  }
  return true;
}

fs::path ExecutableDirectory(const char* argv0)
{
  std::error_code ec;
#if defined(_WIN32)
  wchar_t buf[MAX_PATH * 4]{};
  const DWORD len = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
  if (len > 0 && len < std::size(buf))
    return fs::path(buf).parent_path();
#elif defined(__linux__)
  const fs::path proc_exe = fs::read_symlink("/proc/self/exe", ec);
  if (!ec)
    return proc_exe.parent_path();
  ec.clear();
#elif defined(__APPLE__)
  std::uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::string raw(size, '\0');
  if (size > 0 && _NSGetExecutablePath(raw.data(), &size) == 0)
  {
    const fs::path self = fs::weakly_canonical(raw.c_str(), ec);
    if (!ec)
      return self.parent_path();
    ec.clear();
  }
#endif
  const fs::path exe = fs::weakly_canonical(argv0, ec);
  return ec ? fs::current_path() : exe.parent_path();
}

std::string ModuleLibraryName()
{
#if defined(_WIN32)
  return RegionFile("_recomp.dll");
#elif defined(__APPLE__)
  return RegionFile("_recomp.dylib");
#else
  return RegionFile("_recomp.so");
#endif
}

std::optional<fs::path> FindToolExecutable(const char* base_name)
{
  std::error_code ec;
#if defined(_WIN32)
  const std::string exe_name = std::string(base_name) + ".exe";
  const char sep = ';';
#else
  const std::string exe_name = base_name;
  const char sep = ':';
#endif
  if (const char* path_env = std::getenv("PATH"))
  {
    std::string_view remaining(path_env);
    while (!remaining.empty())
    {
      const std::size_t pos = remaining.find(sep);
      const std::string_view part =
          (pos == std::string_view::npos) ? remaining : remaining.substr(0, pos);
      if (!part.empty())
      {
        const fs::path candidate = fs::path(part) / exe_name;
        if (fs::is_regular_file(candidate, ec))
          return candidate;
      }
      if (pos == std::string_view::npos)
        break;
      remaining.remove_prefix(pos + 1);
    }
  }
#if defined(_WIN32)
  std::vector<fs::path> fallback_dirs = {
      fs::path("C:/Program Files/LLVM/bin"),
      fs::path("C:/Program Files/CMake/bin"),
  };
  if (const char* user_profile = std::getenv("USERPROFILE"); user_profile && *user_profile)
  {
    fallback_dirs.push_back(fs::path(user_profile) / "scoop" / "apps" / "llvm" / "current" / "bin");
    fallback_dirs.push_back(fs::path(user_profile) / "scoop" / "shims");
  }
  for (const fs::path& dir : fallback_dirs)
  {
    if (fs::is_regular_file(dir / exe_name, ec))
      return dir / exe_name;
  }
#else
  for (const char* dir : {"/usr/bin", "/usr/local/bin", "/opt/homebrew/bin", "/opt/homebrew/opt/llvm/bin"})
  {
    if (fs::is_regular_file(fs::path(dir) / exe_name, ec))
      return fs::path(dir) / exe_name;
  }
#endif
  return std::nullopt;
}

void SetEnvVar(const char* name, const std::string& value)
{
#if defined(_WIN32)
  _putenv_s(name, value.c_str());
#else
  setenv(name, value.c_str(), 1);
#endif
}

void AppendLogLine(const fs::path& log_file, std::string_view message)
{
  std::ofstream out(log_file, std::ios::app);
  if (out)
    out << message << '\n';
}

bool ParseHexU32(std::string_view text, std::size_t& pos, std::uint32_t& out)
{
  if (pos + 2 <= text.size() && text[pos] == '0' &&
      (text[pos + 1] == 'x' || text[pos + 1] == 'X'))
    pos += 2;
  std::uint32_t val = 0;
  std::size_t digits = 0;
  while (pos < text.size())
  {
    const char c = text[pos];
    std::uint32_t d = 0;
    if (c >= '0' && c <= '9')
      d = static_cast<std::uint32_t>(c - '0');
    else if (c >= 'a' && c <= 'f')
      d = static_cast<std::uint32_t>(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F')
      d = static_cast<std::uint32_t>(c - 'A' + 10);
    else
      break;
    val = (val << 4) | d;
    ++pos;
    ++digits;
  }
  if (digits == 0)
    return false;
  if (pos < text.size() && (text[pos] == 'u' || text[pos] == 'U'))
    ++pos;
  out = val;
  return true;
}

void SkipWhitespace(std::string_view text, std::size_t& pos)
{
  while (pos < text.size() &&
         (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\r' || text[pos] == '\n'))
  {
    ++pos;
  }
}

std::uint64_t Fnv1a64(const std::uint8_t* data, std::size_t size)
{
  std::uint64_t h = 0xCBF29CE484222325ULL;
  constexpr std::uint64_t prime = 0x100000001B3ULL;
  for (std::size_t i = 0; i < size; ++i)
  {
    h ^= static_cast<std::uint64_t>(data[i]);
    h *= prime;
  }
  return h;
}

bool GenerateModuleTables(const fs::path& generated_h, const fs::path& smc_txt,
                          const fs::path& dol_path, const fs::path& out_path,
                          std::string* error)
{
  std::string header;
  {
    std::ifstream in(generated_h, std::ios::binary);
    if (!in)
    {
      if (error)
        *error = "cannot read " + generated_h.string();
      return false;
    }
    header.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  }

  std::set<std::pair<std::uint32_t, std::uint32_t>> code_range_set;
  {
    constexpr std::string_view kPat = "address >= 0x";
    std::size_t pos = 0;
    while ((pos = header.find(kPat, pos)) != std::string::npos)
    {
      std::size_t p = pos + kPat.size();
      std::uint32_t start = 0;
      if (ParseHexU32(header, p, start))
      {
        constexpr std::string_view kMid = " && address < 0x";
        if (std::string_view(header).substr(p, kMid.size()) == kMid)
        {
          p += kMid.size();
          std::uint32_t end = 0;
          if (ParseHexU32(header, p, end) && start < end)
            code_range_set.emplace(start, end);
        }
      }
      pos += kPat.size();
    }
  }
  {
    constexpr std::string_view kPat = "address - 0x";
    std::size_t pos = 0;
    while ((pos = header.find(kPat, pos)) != std::string::npos)
    {
      std::size_t p = pos + kPat.size();
      std::uint32_t base = 0;
      if (ParseHexU32(header, p, base))
      {
        SkipWhitespace(header, p);
        if (p < header.size() && header[p] == ';')
        {
          ++p;
          SkipWhitespace(header, p);
          if (std::string_view(header).substr(p, 2) == "if")
          {
            p += 2;
            SkipWhitespace(header, p);
            if (p < header.size() && header[p] == '(')
            {
              ++p;
              SkipWhitespace(header, p);
              if (std::string_view(header).substr(p, 6) == "offset")
              {
                p += 6;
                SkipWhitespace(header, p);
                if (p < header.size() && header[p] == '<')
                {
                  ++p;
                  SkipWhitespace(header, p);
                  std::uint32_t span = 0;
                  if (ParseHexU32(header, p, span) && span > 0)
                    code_range_set.emplace(base, base + span);
                }
              }
            }
          }
        }
      }
      pos += kPat.size();
    }
  }
  if (code_range_set.empty())
  {
    if (error)
      *error = "no coverage ranges found in " + generated_h.string();
    return false;
  }
  std::vector<std::pair<std::uint32_t, std::uint32_t>> code_ranges(
      code_range_set.begin(), code_range_set.end());

  std::set<std::uint32_t> func_addr_set;
  {
    constexpr std::string_view kPat = "void func_";
    std::size_t pos = 0;
    while ((pos = header.find(kPat, pos)) != std::string::npos)
    {
      std::size_t p = pos + kPat.size();
      std::uint32_t addr = 0;
      if (p + 8 <= header.size() && ParseHexU32(header, p, addr))
      {
        if (p == pos + kPat.size() + 8 &&
            (std::string_view(header).substr(p, 15) == "(CPUState* ctx)" ||
             std::string_view(header).substr(p, 15) == "(CPUState *ctx)"))
        {
          func_addr_set.insert(addr);
        }
      }
      pos += kPat.size();
    }
  }
  if (func_addr_set.empty())
  {
    if (error)
      *error = "no func_ declarations found in " + generated_h.string();
    return false;
  }
  std::vector<std::uint32_t> func_addrs(func_addr_set.begin(), func_addr_set.end());

  std::vector<std::pair<std::uint32_t, std::uint32_t>> chunk_ranges;
  chunk_ranges.reserve(func_addrs.size());
  for (std::size_t i = 0; i < func_addrs.size(); ++i)
  {
    const std::uint32_t addr = func_addrs[i];
    const auto it = std::find_if(code_ranges.begin(), code_ranges.end(),
                                 [addr](const auto& r) { return r.first <= addr && addr < r.second; });
    if (it == code_ranges.end())
    {
      if (error)
        *error = "func outside all code ranges";
      return false;
    }
    std::uint32_t end = it->second;
    if (i + 1 < func_addrs.size() && it->first <= func_addrs[i + 1] &&
        func_addrs[i + 1] < it->second)
    {
      end = func_addrs[i + 1];
    }
    chunk_ranges.emplace_back(addr, end);
  }

  std::vector<std::pair<std::uint32_t, std::uint32_t>> smc_ranges;
  if (std::ifstream smc_in(smc_txt); smc_in)
  {
    std::string line;
    while (std::getline(smc_in, line))
    {
      std::size_t p = 0;
      SkipWhitespace(line, p);
      std::uint32_t start = 0;
      if (!ParseHexU32(line, p, start))
        continue;
      if (p < line.size() && line[p] == '-')
      {
        ++p;
        std::uint32_t end_incl = 0;
        if (ParseHexU32(line, p, end_incl))
          smc_ranges.emplace_back(start, end_incl + 4u);
      }
    }
    std::sort(smc_ranges.begin(), smc_ranges.end());
  }

  std::vector<std::uint8_t> dol;
  {
    std::ifstream in(dol_path, std::ios::binary);
    if (!in)
    {
      if (error)
        *error = "cannot read " + dol_path.string();
      return false;
    }
    dol.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  }
  if (dol.size() < 0x100)
  {
    if (error)
      *error = "invalid main.dol";
    return false;
  }

  struct DolSection
  {
    std::uint32_t addr;
    std::uint32_t size;
    std::uint32_t file_off;
  };
  std::vector<DolSection> sections;
  for (std::size_t i = 0; i < 18; ++i)
  {
    const std::uint32_t file_off = ReadBE32(dol, i * 4);
    const std::uint32_t addr = ReadBE32(dol, 0x48 + i * 4);
    const std::uint32_t size = ReadBE32(dol, 0x90 + i * 4);
    if (file_off && addr && size)
      sections.push_back({addr, size, file_off});
  }

  std::ofstream out(out_path, std::ios::trunc);
  if (!out)
  {
    if (error)
      *error = "cannot write " + out_path.string();
    return false;
  }

  const auto hex32 = [](std::uint32_t v) {
    std::ostringstream os;
    os << "0x" << std::uppercase << std::hex << std::setw(8) << std::setfill('0') << v << "u";
    return os.str();
  };
  const auto hex64 = [](std::uint64_t v) {
    std::ostringstream os;
    os << "0x" << std::uppercase << std::hex << std::setw(16) << std::setfill('0') << v << "u";
    return os.str();
  };

  out << "// Generated by MP7RecompPrepare — do not edit.\n";
  out << "static const StaticRecompRange s_code_ranges[] = {\n";
  for (const auto& [a, b] : code_ranges)
    out << "    {" << hex32(a) << ", " << hex32(b) << "},\n";
  out << "};\n";
  out << "#define MODULE_CODE_RANGE_COUNT " << code_ranges.size() << "u\n";

  out << "static const StaticRecompRange s_smc_ranges[] = {\n";
  if (!smc_ranges.empty())
  {
    for (const auto& [a, b] : smc_ranges)
      out << "    {" << hex32(a) << ", " << hex32(b) << "},\n";
  }
  else
  {
    out << "    {0u, 0u}, /* C and MSVC do not support zero-sized arrays. */\n";
  }
  out << "};\n";
  out << "#define MODULE_SMC_RANGE_COUNT " << smc_ranges.size() << "u\n";

  out << "static const StaticRecompRange s_chunk_ranges[] = {\n";
  for (const auto& [a, b] : chunk_ranges)
    out << "    {" << hex32(a) << ", " << hex32(b) << "},\n";
  out << "};\n";
  out << "#define MODULE_CHUNK_RANGE_COUNT " << chunk_ranges.size() << "u\n";

  out << "static const u64 s_chunk_hashes[] = {\n";
  for (const auto& [a, b] : chunk_ranges)
  {
    bool hashed = false;
    for (const DolSection& sec : sections)
    {
      const std::uint64_t sec_end = static_cast<std::uint64_t>(sec.addr) + sec.size;
      if (sec.addr <= a && b <= sec_end)
      {
        const std::size_t lo = static_cast<std::size_t>(sec.file_off) + (a - sec.addr);
        const std::size_t len = static_cast<std::size_t>(b - a);
        if (lo + len <= dol.size())
        {
          out << "    " << hex64(Fnv1a64(dol.data() + lo, len)) << ",\n";
          hashed = true;
          break;
        }
      }
    }
    if (!hashed)
    {
      if (error)
        *error = "chunk range not inside one DOL section";
      return false;
    }
  }
  out << "};\n";
  return true;
}

// Linux and macOS: a program can lower its priority but not raise it again, so only the
// compilers of a background build get the lowest one.
std::atomic<bool> g_background_compile{false};

bool RunLoggedCommand(const std::string& cmd_line, const fs::path& work_dir,
                      const fs::path& log_file, bool append_log)
{
#if defined(_WIN32)
  std::wstring wcmd = fs::path(cmd_line).wstring();  // paths can hold any letter
  std::wstring wlog = log_file.wstring();
  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;
  HANDLE hlog = CreateFileW(wlog.c_str(), append_log ? FILE_APPEND_DATA : GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                            append_log ? OPEN_ALWAYS : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                            nullptr);
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  if (hlog != INVALID_HANDLE_VALUE)
  {
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = hlog;
    si.hStdError = hlog;
  }
  PROCESS_INFORMATION pi{};
  DWORD exit_code = 1;
  if (CreateProcessW(nullptr, wcmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                     work_dir.wstring().c_str(), &si, &pi))
  {
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
  }
  if (hlog != INVALID_HANDLE_VALUE)
    CloseHandle(hlog);
  return exit_code == 0;
#else
  const std::string redir = append_log ? " >> " : " > ";
  const std::string full = "cd \"" + work_dir.string() + "\" && " + (g_background_compile ? "nice -n 14 " : "") +
                           cmd_line + redir + "\"" +
                           log_file.string() + "\" 2>&1";
  return std::system(full.c_str()) == 0;
#endif
}

std::string Sha256OfFile(const fs::path& path)
{
  std::ifstream in(path, std::ios::binary);
  mbedtls_md_context_t context;
  mbedtls_md_init(&context);
  std::string text;
  if (in && mbedtls_md_setup(&context, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 0) == 0 &&
      mbedtls_md_starts(&context) == 0)
  {
    std::vector<char> buffer(1 << 20);
    while (in.read(buffer.data(), static_cast<std::streamsize>(buffer.size())), in.gcount() > 0)
    {
      mbedtls_md_update(&context, reinterpret_cast<const unsigned char*>(buffer.data()),
                        static_cast<std::size_t>(in.gcount()));
    }
    unsigned char digest[32];
    if (in.eof() && mbedtls_md_finish(&context, digest) == 0)
    {
      std::ostringstream out;
      out << std::hex << std::setfill('0');
      for (const unsigned char byte : digest)
        out << std::setw(2) << static_cast<unsigned>(byte);
      text = out.str();
    }
  }
  mbedtls_md_free(&context);
  return text;
}

// The C compiler for setup is Zig 0.14.0 (zig cc). Release archives bring it along
// in zig/. Without it, setup uses an earlier download, one on PATH, or downloads it.
// Setup never fails for lack of a compiler: the game then runs on the JIT.
std::optional<fs::path> EnsurePortableZig(const fs::path& exe_dir, const fs::path& data_dir,
                                          const fs::path& log_file)
{
  // The hashes are from https://ziglang.org/download/index.json.
  constexpr const char* kZigVersion = "0.14.0";
#if defined(_WIN32)
#if defined(_M_ARM64) || defined(__aarch64__)
  const std::string archive_name = std::string("zig-windows-aarch64-") + kZigVersion;
  const std::string sha256 = "03e984383ebb8f85293557cfa9f48ee8698e7c400239570c9ff1aef3bffaf046";
#else
  const std::string archive_name = std::string("zig-windows-x86_64-") + kZigVersion;
  const std::string sha256 = "f53e5f9011ba20bbc3e0e6d0a9441b31eb227a97bac0e7d24172f1b8b27b4371";
#endif
  const std::string ext = ".zip";
  const std::string zig_bin = "zig.exe";
#elif defined(__APPLE__)
#if defined(__aarch64__) || defined(__arm64__)
  const std::string archive_name = std::string("zig-macos-aarch64-") + kZigVersion;
  const std::string sha256 = "b71e4b7c4b4be9953657877f7f9e6f7ee89114c716da7c070f4a238220e95d7e";
#else
  const std::string archive_name = std::string("zig-macos-x86_64-") + kZigVersion;
  const std::string sha256 = "685816166f21f0b8d6fc7aa6a36e91396dcd82ca6556dfbe3e329deffc01fec3";
#endif
  const std::string ext = ".tar.xz";
  const std::string zig_bin = "zig";
#else
#if defined(__aarch64__) || defined(_M_ARM64)
  const std::string archive_name = std::string("zig-linux-aarch64-") + kZigVersion;
  const std::string sha256 = "ab64e3ea277f6fc5f3d723dcd95d9ce1ab282c8ed0f431b4de880d30df891e4f";
#else
  const std::string archive_name = std::string("zig-linux-x86_64-") + kZigVersion;
  const std::string sha256 = "473ec26806133cf4d1918caf1a410f8403a13d979726a9045b421b685031a982";
#endif
  const std::string ext = ".tar.xz";
  const std::string zig_bin = "zig";
#endif

  std::error_code ec;
  const fs::path bundled_zig = exe_dir / "zig" / zig_bin;
  if (fs::is_regular_file(bundled_zig, ec))
    return bundled_zig;

  const fs::path zig_cache_dir = data_dir / "Cache" / "zig";
  const fs::path cached_zig = zig_cache_dir / archive_name / zig_bin;
  if (fs::is_regular_file(cached_zig, ec))
    return cached_zig;

  if (const auto system_zig = FindToolExecutable("zig"))
    return system_zig;

  auto curl_exe = FindToolExecutable("curl");
  auto tar_exe = FindToolExecutable("tar");
#if defined(_WIN32)
  // Windows' own tar: one from Git can't unpack a .zip.
  if (fs::is_regular_file("C:/Windows/System32/tar.exe", ec))
    tar_exe = fs::path("C:/Windows/System32/tar.exe");
  if (!curl_exe && fs::is_regular_file("C:/Windows/System32/curl.exe", ec))
    curl_exe = fs::path("C:/Windows/System32/curl.exe");
#endif
  if (!curl_exe || !tar_exe)
  {
    AppendLogLine(log_file, "portable-zig: curl or tar not found; skipping Zig download.");
    return std::nullopt;
  }

  fs::create_directories(zig_cache_dir, ec);
  const fs::path part_file = zig_cache_dir / (archive_name + ext + ".part");
  const fs::path archive_file = zig_cache_dir / (archive_name + ext);
  fs::remove(part_file, ec);
  fs::remove(archive_file, ec);

  const std::string url =
      std::string("https://ziglang.org/download/") + kZigVersion + "/" + archive_name + ext;

  EmitProgress(0.0, "Downloading portable C compiler (Zig 0.14.0)...");
  const std::string dl_cmd = "\"" + curl_exe->string() +
                             "\" -fsSL --retry 2 --connect-timeout 15 -o \"" +
                             part_file.string() + "\" \"" + url + "\"";
  if (!RunLoggedCommand(dl_cmd, zig_cache_dir, log_file, true) ||
      !fs::is_regular_file(part_file, ec))
  {
    AppendLogLine(log_file, "portable-zig: failed to download " + url);
    fs::remove(part_file, ec);
    return std::nullopt;
  }

  if (const std::string actual = Sha256OfFile(part_file); actual != sha256)
  {
    AppendLogLine(log_file, "portable-zig: the download is damaged or not the official file: its "
                            "SHA-256 is " + actual + ", expected " + sha256);
    fs::remove(part_file, ec);
    return std::nullopt;
  }

  fs::rename(part_file, archive_file, ec);
  if (ec)
  {
    AppendLogLine(log_file, "portable-zig: failed to rename archive: " + ec.message());
    fs::remove(part_file, ec);
    return std::nullopt;
  }

  EmitProgress(0.0, "Extracting portable C compiler...");
  const std::string extract_cmd = "\"" + tar_exe->string() + "\" -xf \"" +
                                  archive_file.string() + "\" -C \"" +
                                  zig_cache_dir.string() + "\"";
  const bool extracted = RunLoggedCommand(extract_cmd, zig_cache_dir, log_file, true);
  fs::remove(archive_file, ec);
  if (!extracted || !fs::is_regular_file(cached_zig, ec))
  {
    AppendLogLine(log_file, "portable-zig: extraction failed.");
    fs::remove_all(zig_cache_dir / archive_name, ec);
    return std::nullopt;
  }

  return cached_zig;
}

// Below-normal priority for this program and everything it starts (the compilers inherit it):
// other programs go first. The game isn't started from here.
void LowerPriority()
{
#if defined(_WIN32)
  SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
#else
  setpriority(PRIO_PROCESS, 0, 5);
#endif
}

void SetBackgroundPriority(bool background)
{
#if defined(_WIN32)
  SetPriorityClass(GetCurrentProcess(),
                   background ? IDLE_PRIORITY_CLASS : BELOW_NORMAL_PRIORITY_CLASS);
#else
  g_background_compile = background;
#endif
}

std::size_t BackgroundWorkerCount(std::size_t max_jobs)
{
  const unsigned int hw = std::thread::hardware_concurrency();
  std::size_t workers = std::max<std::size_t>(1, hw / 4);
  if (max_jobs > 0)
    workers = std::min(workers, max_jobs);
  return workers;
}

std::size_t ComputeSafeWorkerCount()
{
  const unsigned int hw = std::thread::hardware_concurrency();
  // A quarter of the threads stay free, so the PC remains usable during the long compile.
  std::size_t workers = std::clamp<std::size_t>(hw ? hw - hw / 4 : 3, 1, 16);
  std::uint64_t total_mb = 0;
  std::uint64_t avail_mb = 0;

#if defined(_WIN32)
  MEMORYSTATUSEX ms{};
  ms.dwLength = sizeof(ms);
  if (GlobalMemoryStatusEx(&ms))
  {
    total_mb = ms.ullTotalPhys / (1024ULL * 1024ULL);
    avail_mb = ms.ullAvailPhys / (1024ULL * 1024ULL);
  }
#elif defined(__linux__)
  if (std::ifstream meminfo("/proc/meminfo"); meminfo)
  {
    std::string key;
    std::uint64_t kb = 0;
    std::string unit;
    while (meminfo >> key >> kb >> unit)
    {
      if (key == "MemTotal:")
        total_mb = kb / 1024ULL;
      else if (key == "MemAvailable:")
        avail_mb = kb / 1024ULL;
    }
  }
#elif defined(__APPLE__)
  std::uint64_t mem_bytes = 0;
  std::size_t sz = sizeof(mem_bytes);
  if (sysctlbyname("hw.memsize", &mem_bytes, &sz, nullptr, 0) == 0)
    total_mb = mem_bytes / (1024ULL * 1024ULL);
#endif

  if (avail_mb > 0)
    workers = std::min<std::size_t>(workers, std::max<std::size_t>(2, static_cast<std::size_t>(avail_mb / 450)));
  if (total_mb > 0 && total_mb <= 14336)
    workers = std::min<std::size_t>(workers, 8);
  return workers;
}

// Files next to this program that the build needs.
struct Toolkit
{
  explicit Toolkit(const fs::path& exe_dir)
  {
#if defined(_WIN32)
    dolrecomp = exe_dir / "dolrecomp.exe";
#else
    dolrecomp = exe_dir / "dolrecomp";
#endif
    const fs::path sdk_dir = exe_dir / "recomp-sdk";
    template_dir = sdk_dir / "module-template";
    gx_dir = sdk_dir / "GXRuntime";
    abi_dir = sdk_dir / "StaticRecomp";
    // The USA files keep their old place; the other regions' are in regions/.
    const mp7::Region& region = mp7::ActiveRegion();
    const bool usa = std::string_view(region.id) == "GP7E01";
    const std::string prefix = usa ? std::string() : std::string("regions/") + region.id + "_";
    patch_table = sdk_dir / (prefix + "overlay_patches.txt");
    hook_list = sdk_dir / (prefix + "hle_functions.txt");
  }

  bool Complete() const
  {
    std::error_code ec;
    return fs::is_regular_file(dolrecomp, ec) && fs::is_directory(template_dir, ec) &&
           fs::is_directory(gx_dir, ec) && fs::is_directory(abi_dir, ec);
  }

  // DolRecomp's argument for the functions that the runner can replace.
  std::string HookArgument() const
  {
    std::error_code ec;
    return fs::is_regular_file(hook_list, ec) ? " --hook-list \"" + hook_list.string() + "\"" : "";
  }

  fs::path dolrecomp, template_dir, gx_dir, abi_dir, patch_table, hook_list;
};

struct BuildOptions
{
  bool skip_recomp;
  bool skip_overlays;
  std::size_t jobs;  // 0: choose by the number of cores and the free memory
};

constexpr unsigned kChunkInstructions = 1024;

fs::path BuildingDir(const fs::path& data_dir)
{
  return data_dir / "Cache" / "recomp.building";
}

// Written when the game can be played. The launcher runs setup again without it.
fs::path SetupStamp(const fs::path& data_dir)
{
  return data_dir / "setup.ok";
}

bool RemoveFolder(const fs::path& folder)
{
  std::error_code ec;
  for (int attempt = 0; attempt < 10; ++attempt)
  {
    // Programs of a cancelled run can hold files open for a moment.
    if (attempt > 0)
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
    fs::remove_all(folder, ec);
    if (!fs::exists(folder, ec))
      return true;
  }
  return false;
}

// Ends the compilers too when a cancelled setup only ends this program, and
// ends this process when its parent dies on Linux.
void KillChildrenWithThisProcess()
{
#if defined(_WIN32)
  // Never closed: Windows closes it together with this process.
  const HANDLE job = CreateJobObjectW(nullptr, nullptr);
  if (!job)
    return;
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
    AssignProcessToJobObject(job, GetCurrentProcess());
#elif defined(__linux__)
  prctl(PR_SET_PDEATHSIG, SIGTERM);
#endif
}

// Exclusive per-data-folder lock so only one pack builder runs at a time.
class DataFolderLock
{
public:
  ~DataFolderLock() { Release(); }

  bool Acquire(const fs::path& data_dir)
  {
    std::error_code ec;
    const fs::path lock_path = data_dir / "Cache" / "build-packs.lock";
    fs::create_directories(lock_path.parent_path(), ec);
#if defined(_WIN32)
    m_handle = CreateFileW(lock_path.wstring().c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    return m_handle != INVALID_HANDLE_VALUE;
#else
    m_fd = open(lock_path.c_str(), O_CREAT | O_RDWR, 0644);
    if (m_fd < 0)
      return false;
    if (flock(m_fd, LOCK_EX | LOCK_NB) != 0)
    {
      close(m_fd);
      m_fd = -1;
      return false;
    }
    return true;
#endif
  }

  void Release()
  {
#if defined(_WIN32)
    if (m_handle != INVALID_HANDLE_VALUE)
    {
      CloseHandle(m_handle);
      m_handle = INVALID_HANDLE_VALUE;
    }
#else
    if (m_fd >= 0)
    {
      flock(m_fd, LOCK_UN);
      close(m_fd);
      m_fd = -1;
    }
#endif
  }

private:
#if defined(_WIN32)
  HANDLE m_handle = INVALID_HANDLE_VALUE;
#else
  int m_fd = -1;
#endif
};

// Measured compile throughput saved under {data}/Cache/compile_rate.txt.
struct CompileRate
{
  std::uint64_t main_bytes = 0;       // C source bytes compiled for main.dol
  std::uint64_t main_code_bytes = 0;  // PPC .text bytes of main.dol
  double main_seconds = 0.0;
  std::uint64_t main_workers = 0;

  std::uint64_t pack_bytes = 0;       // C source bytes compiled across finished packs
  std::uint64_t pack_code_bytes = 0;  // PPC .text bytes across finished packs
  double pack_worker_seconds = 0.0;   // sum(elapsed * effective_workers)
  double pack_seconds = 0.0;          // sum(elapsed)
  std::uint64_t pack_count = 0;

  // Estimated PPC .text bytes compiled per worker-second.
  double CodeBytesPerWorkerSecond() const
  {
    // Prefer measured pack throughput once packs have been compiled, blended with main.dol.
    if (pack_code_bytes > 0 && pack_worker_seconds > 0.0)
    {
      const double pack_rate = static_cast<double>(pack_code_bytes) / pack_worker_seconds;
      if (pack_count >= 4 || main_code_bytes == 0 || main_seconds <= 0.0 || main_workers == 0)
        return pack_rate;
      const double main_rate =
          static_cast<double>(main_code_bytes) / (main_seconds * static_cast<double>(main_workers));
      const double w = static_cast<double>(pack_count) / 4.0;
      return pack_rate * w + main_rate * (1.0 - w);
    }
    if (main_code_bytes > 0 && main_seconds > 0.0 && main_workers > 0)
      return static_cast<double>(main_code_bytes) /
             (main_seconds * static_cast<double>(main_workers));
    // Conservative fallback before any compile has been measured (~2500 PPC bytes / worker-s).
    return 2500.0;
  }

  double EstimatePackSeconds(const mp7::RelInfo& rel, std::size_t workers) const
  {
    const std::uint64_t code_bytes = rel.text_size + rel.patched_text_size;
    const std::size_t jobs =
        static_cast<std::size_t>(rel.num_chunks) * (rel.has_patched ? 2u : 1u) + 7u;
    const std::size_t eff_workers = std::max<std::size_t>(1, std::min(workers, jobs));
    const double rate = std::max(1.0, CodeBytesPerWorkerSecond());
    // Add ~0.35 s per pack for DolRecomp + linking overhead.
    return static_cast<double>(code_bytes) / (rate * static_cast<double>(eff_workers)) + 0.35;
  }
};

fs::path CompileRateFile(const fs::path& data_dir)
{
  return data_dir / "Cache" / "compile_rate.txt";
}

CompileRate ReadCompileRate(const fs::path& data_dir)
{
  CompileRate rate;
  std::ifstream in(CompileRateFile(data_dir));
  std::string line;
  while (std::getline(in, line))
  {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    const std::size_t eq = line.find('=');
    if (eq == std::string::npos)
      continue;
    const std::string key = line.substr(0, eq);
    const std::string val = line.substr(eq + 1);
    try
    {
      if (key == "main_bytes")
        rate.main_bytes = std::stoull(val);
      else if (key == "main_code_bytes")
        rate.main_code_bytes = std::stoull(val);
      else if (key == "main_seconds")
        rate.main_seconds = std::stod(val);
      else if (key == "main_workers")
        rate.main_workers = std::stoull(val);
      else if (key == "pack_bytes")
        rate.pack_bytes = std::stoull(val);
      else if (key == "pack_code_bytes")
        rate.pack_code_bytes = std::stoull(val);
      else if (key == "pack_worker_seconds")
        rate.pack_worker_seconds = std::stod(val);
      else if (key == "pack_seconds")
        rate.pack_seconds = std::stod(val);
      else if (key == "pack_count")
        rate.pack_count = std::stoull(val);
    }
    catch (...)
    {
    }
  }
  return rate;
}

void WriteCompileRate(const fs::path& data_dir, const CompileRate& rate)
{
  std::error_code ec;
  const fs::path file = CompileRateFile(data_dir);
  fs::create_directories(file.parent_path(), ec);
  const fs::path tmp = fs::path(file).concat(".building");
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out)
      return;
    out << "format=1\n"
        << "main_bytes=" << rate.main_bytes << "\n"
        << "main_code_bytes=" << rate.main_code_bytes << "\n"
        << "main_seconds=" << std::fixed << std::setprecision(3) << rate.main_seconds << "\n"
        << "main_workers=" << rate.main_workers << "\n"
        << "pack_bytes=" << rate.pack_bytes << "\n"
        << "pack_code_bytes=" << rate.pack_code_bytes << "\n"
        << "pack_worker_seconds=" << std::fixed << std::setprecision(3) << rate.pack_worker_seconds
        << "\n"
        << "pack_seconds=" << std::fixed << std::setprecision(3) << rate.pack_seconds << "\n"
        << "pack_count=" << rate.pack_count << "\n";
    out.close();
    if (!out)
      return;
  }
  fs::rename(tmp, file, ec);
}

std::string ReadStamp(const fs::path& file)
{
  std::ifstream in(file);
  std::string stamp;
  std::getline(in, stamp);
  if (!stamp.empty() && stamp.back() == '\r')
    stamp.pop_back();
  return stamp;
}

// Puts a finished library in place in one step, so that a half-written one can never
// be loaded. The stamp is written last and renamed into place.
bool InstallLibrary(const fs::path& built, const fs::path& dest, const fs::path& stamp_file,
                    const std::string& stamp, const fs::path& log_file)
{
  std::error_code ec;
  fs::create_directories(dest.parent_path(), ec);
  fs::remove(stamp_file, ec);
  fs::rename(built, dest, ec);
  if (ec)
  {
    AppendLogLine(log_file, "can't replace " + dest.string() + ": " + ec.message());
    return false;
  }
  const fs::path stamp_tmp = fs::path(stamp_file).concat(".building");
  {
    std::ofstream out(stamp_tmp, std::ios::binary | std::ios::trunc);
    out << stamp << '\n';
    out.close();
    if (!out)
      return false;
  }
  fs::rename(stamp_tmp, stamp_file, ec);
  return !ec;
}

// For developers who try other compiler options: added to the flags and to the stamps,
// so that another value rebuilds both libraries.
std::string ExtraCompilerFlags()
{
  const char* extra = std::getenv("MP7_EXTRA_CFLAGS");
  return extra ? extra : "";
}

std::string CompilerFlags(const std::vector<fs::path>& include_dirs)
{
  // -g0: zig cc emits debug info by default, which quadrupled object size and
  // added ~15% to compile time without changing the generated game code.
  // GVN's memory-dependence search took about two thirds of the compile time on the
  // huge switch functions DolRecomp emits. Without it the compile needs 44% less CPU;
  // both overlay tests pass and the game runs as fast (measured 2026-12-15).
  std::string flags = "-std=c11 -O2 -g0 -ffp-contract=off -fno-fast-math -fvisibility=hidden"
                      " -mllvm -enable-gvn-memdep=false";
#if defined(__x86_64__) || defined(_M_X64)
  flags += " -march=native";
#elif defined(__aarch64__) || defined(_M_ARM64)
  flags += " -mcpu=native";
#endif
#if !defined(_WIN32)
  flags += " -fPIC";
#endif
#if defined(_WIN32)
  flags += std::string(" -DMODULE_GAME_ID=\\\"") + mp7::ActiveRegion().id + "\\\" -DDOLRECOMP_CPU_HEADER=\\\"core/cpu.h\\\"";
#else
  flags += std::string(" '-DMODULE_GAME_ID=\"") + mp7::ActiveRegion().id + "\"' '-DDOLRECOMP_CPU_HEADER=\"core/cpu.h\"'";
#endif
  for (const fs::path& dir : include_dirs)
    flags += " -I\"" + dir.generic_string() + "\"";
  if (const std::string extra = ExtraCompilerFlags(); !extra.empty())
    flags += " " + extra;
  return flags;
}

// The part of GXRuntime that every library of recompiled code contains.
std::vector<fs::path> RuntimeSources(const fs::path& gx_dir)
{
  std::vector<fs::path> sources;
  for (const char* gx_src : {
           "cpu.c",
           "cpu_exception.c",
           "cpu_interpreter.c",
           "cpu_interpreter_table.c",
           "cpu_interpreter_float.c",
           "cpu_interpreter_integer.c",
       })
  {
    sources.push_back(gx_dir / "src" / "core" / gx_src);
  }
  return sources;
}

struct LibraryBuild
{
  fs::path zig;
  std::string flags;
  std::vector<fs::path> sources;
  std::vector<fs::path> extra_objects;  // pre-compiled .o files linked directly
  std::string link_options;
  std::string label;  // "Compiling Mario Party 7 natively"
  fs::path build_dir;
  fs::path output;
  fs::path log_file;
  std::size_t workers;
  bool emit_progress = true;
  std::atomic<bool>* cancel = nullptr;
  std::uint64_t* out_source_bytes = nullptr;
};

// Compiles all sources in parallel and links them. Fills the progress stage from
// compile_start to 0.97 when emit_progress is true.
bool BuildLibrary(LibraryBuild build, double compile_start)
{
  std::error_code ec;
  const fs::path obj_dir = build.build_dir / "obj";
  fs::create_directories(obj_dir, ec);

  // The biggest files first, so that no worker is left alone with one at the end.
  std::vector<std::pair<std::uintmax_t, fs::path>> jobs;
  std::uintmax_t total_size = 0;
  for (const fs::path& source : build.sources)
  {
    const std::uintmax_t size = fs::file_size(source, ec);
    jobs.emplace_back(ec ? 0 : size, source);
    total_size += jobs.back().first;
  }
  if (build.out_source_bytes)
    *build.out_source_bytes = static_cast<std::uint64_t>(total_size);
  std::sort(jobs.begin(), jobs.end(), [](const auto& a, const auto& b) {
    return a.first != b.first ? a.first > b.first : a.second < b.second;
  });

  // Relative names keep the player's folder out of the response file, whose encoding
  // the linker doesn't know.
  const auto object = [](std::size_t index) {
    std::ostringstream name;
    name << "obj/obj_" << std::setw(4) << std::setfill('0') << index << ".o";
    return name.str();
  };

  const std::size_t total = jobs.size();
  const std::string zig = "\"" + build.zig.string() + "\"";
  if (build.emit_progress)
    EmitProgress(compile_start, build.label + " (0/" + std::to_string(total) + ")...");

  std::mutex retry_mutex;
  std::mutex done_mutex;
  std::size_t done = 0;
  std::uintmax_t done_size = 0;
  const bool compiled = mp7::ParallelFor(total, build.workers, [&](std::size_t index) {
    if (build.cancel && build.cancel->load(std::memory_order_relaxed))
      return false;
    const fs::path& source = jobs[index].second;
    const fs::path job_log = obj_dir / ("job_" + std::to_string(index) + ".log");
    const std::string cmd = zig + " cc " + build.flags + " -c \"" + source.generic_string() +
                            "\" -o \"" + object(index) + "\"";
    if (!RunLoggedCommand(cmd, build.build_dir, job_log, false))
    {
      if (build.cancel && build.cancel->load(std::memory_order_relaxed))
        return false;
      // Retry once, one at a time, so transient memory spikes on 12 GB APUs recover.
      const std::lock_guard lock(retry_mutex);
      if (build.cancel && build.cancel->load(std::memory_order_relaxed))
        return false;
      if (!RunLoggedCommand(cmd, build.build_dir, job_log, false))
      {
        AppendLogLine(build.log_file, "compile failed: " + source.string());
        if (std::ifstream jin(job_log); jin)
        {
          std::string line;
          while (std::getline(jin, line))
            AppendLogLine(build.log_file, "  " + line);
        }
        return false;
      }
    }
    std::error_code job_ec;
    fs::remove(job_log, job_ec);

    const std::lock_guard lock(done_mutex);
    done_size += jobs[index].first;
    if (build.emit_progress && (++done % 20 == 0 || done == total))
    {
      const double part = static_cast<double>(done_size) /
                          static_cast<double>(std::max<std::uintmax_t>(1, total_size));
      EmitProgress(compile_start + (0.94 - compile_start) * part,
                   build.label + " (" + std::to_string(done) + "/" + std::to_string(total) + ")...");
    }
    return true;
  });
  if (!compiled || (build.cancel && build.cancel->load(std::memory_order_relaxed)))
    return false;

  {
    std::ofstream rsp(build.build_dir / "objects.rsp", std::ios::trunc);
    for (std::size_t i = 0; i < total; ++i)
      rsp << '"' << object(i) << "\"\n";
    for (const fs::path& obj : build.extra_objects)
      rsp << '"' << obj.generic_string() << "\"\n";
    rsp.close();
    if (!rsp)
    {
      AppendLogLine(build.log_file, "cannot write objects.rsp");
      return false;
    }
  }

  if (build.emit_progress)
    EmitProgress(0.95, "Linking " + build.output.filename().string() + "...");
  const std::string link_cmd = zig + " cc -shared -O2 @objects.rsp -o \"" +
                               build.output.filename().string() + "\"" + build.link_options;
  if (!RunLoggedCommand(link_cmd, build.build_dir, build.log_file, true) ||
      !fs::is_regular_file(build.build_dir / build.output.filename(), ec))
  {
    AppendLogLine(build.log_file, "linking failed");
    return false;
  }
  if (build.emit_progress)
    EmitProgress(0.97, "Linked " + build.output.filename().string());
  return true;
}

// Compiler caches: one for Zig's own runtime, which stays, and one for this build.
void SetZigCaches(const fs::path& data_dir)
{
  std::error_code ec;
  const fs::path runtime_cache = data_dir / "Cache" / "zig-cache";
  const fs::path build_cache = BuildingDir(data_dir) / "zig-cache";
  fs::create_directories(runtime_cache, ec);
  fs::create_directories(build_cache, ec);
  SetEnvVar("ZIG_GLOBAL_CACHE_DIR", runtime_cache.string());
  SetEnvVar("ZIG_LOCAL_CACHE_DIR", build_cache.string());
}

// What both libraries depend on, apart from the game.
std::string ToolStamp(const Toolkit& kit)
{
  std::error_code ec;
  std::string stamp =
      "runtime-abi=" + std::to_string(STATICRECOMP_ABI_VERSION) + " " + mp7::OverlayAbiTag() +
      " generator=" MP7_GENERATOR_HASH " hooks=" +
      (fs::is_regular_file(kit.hook_list, ec) ? mp7::Sha1OfTextFile(kit.hook_list) : "none");
  if (const std::string extra = ExtraCompilerFlags(); !extra.empty())
    stamp += " extra-cflags=[" + extra + "]";
  return stamp;
}

// Recompiles main.dol into the main module. Returns whether an up-to-date module is
// in place. Without one the runner uses the JIT, so this is never an error.
bool BuildMainModule(const fs::path& exe_dir, const fs::path& data_dir, const fs::path& game_dir,
                     const std::string& stamp, std::size_t num_workers)
{
  std::error_code ec;
  const std::string mod_name = ModuleLibraryName();
  const fs::path dest_dir = data_dir / "StaticRecompModules";
  const fs::path dest_mod = dest_dir / mod_name;
  const fs::path stamp_file = dest_dir / RegionFile("_recomp.version");
  if (fs::is_regular_file(dest_mod, ec) && ReadStamp(stamp_file) == stamp)
    return true;

  const fs::path log_file = data_dir / "Logs" / "static_recomp_build.log";
  std::ofstream(log_file, std::ios::trunc);
  const Toolkit kit(exe_dir);
  if (!kit.Complete())
  {
    AppendLogLine(log_file, "dolrecomp or recomp-sdk is missing next to this program");
    g_no_compiler = true;
    return false;
  }

  const fs::path recomp_tmp = BuildingDir(data_dir);
  const fs::path gen_root = recomp_tmp / "gen";
  const fs::path gen_dir = gen_root / "generated";
  const fs::path build_dir = recomp_tmp / "build";
  if (!RemoveFolder(recomp_tmp))
  {
    AppendLogLine(log_file, "can't empty " + recomp_tmp.string());
    return false;
  }
  fs::create_directories(gen_root, ec);
  fs::create_directories(build_dir, ec);

  // DolRecomp's C backend emits each chunk as one function whose switch can enter
  // at every instruction. LLVM's -O2 time grows much faster than linearly with
  // function size, so the default 4096-instruction chunks dominate setup time.
  // 1024-instruction chunks give identical game logic and cut the compile from
  // ~411 s to ~150 s on a 16-thread Ryzen (with -g0 below). An explicit
  // DOLRECOMP_C_CHUNK_INSTRUCTIONS in the environment still wins.
  if (const char* chunk_env = std::getenv("DOLRECOMP_C_CHUNK_INSTRUCTIONS");
      !chunk_env || !*chunk_env)
  {
    SetEnvVar("DOLRECOMP_C_CHUNK_INSTRUCTIONS", std::to_string(kChunkInstructions));
  }

  EmitProgress(0.0, "Lifting Mario Party 7 DOL to C (DolRecomp)...");
  const std::string lift_cmd = "\"" + kit.dolrecomp.string() +
                               "\" --backend=c --cpu gekko --gamecube -j" +
                               std::to_string(num_workers) + kit.HookArgument() + " \"" +
                               (game_dir / "sys" / "main.dol").string() + "\" \"" +
                               gen_root.string() + "\"";
  if (!RunLoggedCommand(lift_cmd, exe_dir, log_file, true))
  {
    AppendLogLine(log_file, "DolRecomp failed on main.dol");
    return false;
  }

  const fs::path gen_dol = gen_dir / "main.dol";
  fs::copy_file(game_dir / "sys" / "main.dol", gen_dol, fs::copy_options::overwrite_existing, ec);
  if (ec)
  {
    AppendLogLine(log_file, "failed to copy main.dol: " + ec.message());
    return false;
  }

  std::string table_err;
  if (!GenerateModuleTables(gen_dir / "generated.h", gen_dir / "generated_smc.txt", gen_dol,
                            build_dir / "module_tables.inc", &table_err))
  {
    AppendLogLine(log_file, "GenerateModuleTables failed: " + table_err);
    return false;
  }

  const auto zig_exe = EnsurePortableZig(exe_dir, data_dir, log_file);
  if (!zig_exe)
  {
    AppendLogLine(log_file, "no C compiler; the game will run on the JIT");
    g_no_compiler = true;
    return false;
  }
  SetZigCaches(data_dir);

  bool have_v3 = false;
  if (std::ifstream hdr_in(gen_dir / "generated.h"); hdr_in)
  {
    const std::string hdr((std::istreambuf_iterator<char>(hdr_in)),
                          std::istreambuf_iterator<char>());
    have_v3 = hdr.find("dolrecomp_call__x86_64_v3") != std::string::npos;
  }

  std::vector<fs::path> sources = RuntimeSources(kit.gx_dir);
  sources.push_back(kit.template_dir / "module_export.c");
  bool found_chunks = false;
  for (const auto& entry : fs::directory_iterator(gen_dir / "chunks", ec))
  {
    if (!ec && entry.is_regular_file(ec) && entry.path().extension() == ".c")
    {
      sources.push_back(entry.path());
      found_chunks = true;
    }
  }
  if (!found_chunks)
  {
    AppendLogLine(log_file, "no generated chunk C files found");
    return false;
  }

  std::string flags = CompilerFlags({gen_dir, kit.gx_dir / "include", kit.abi_dir, build_dir});
  if (have_v3)
    flags += " -DDOLRECOMP_MODULE_HAVE_X86_64_V3=1";
  std::string link_options;
#if defined(__linux__)
  link_options = " -Wl,--version-script=\"" + (kit.template_dir / "module.exports").generic_string() +
                 "\" -lm";
#elif defined(__APPLE__)
  link_options = " -lm";
#endif
  const auto compile_t0 = std::chrono::steady_clock::now();
  std::uint64_t compiled_bytes = 0;
  LibraryBuild lib_build{*zig_exe, flags, sources, {}, link_options, "Compiling Mario Party 7 natively",
                         build_dir, mod_name, log_file, num_workers};
  lib_build.out_source_bytes = &compiled_bytes;
  if (!BuildLibrary(std::move(lib_build), 0.05))
    return false;
  const double compile_seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - compile_t0).count();
  if (!InstallLibrary(build_dir / mod_name, dest_mod, stamp_file, stamp, log_file))
    return false;
  {
    CompileRate rate = ReadCompileRate(data_dir);
    rate.main_bytes = compiled_bytes;
    rate.main_code_bytes = mp7::DolCodeBytes(game_dir / "sys" / "main.dol");
    rate.main_seconds = std::max(0.01, compile_seconds);
    rate.main_workers = num_workers;
    WriteCompileRate(data_dir, rate);
  }
  EmitProgress(1.0, "Native static-recomp module ready");
  return true;
}

std::string LibraryExtension()
{
  return fs::path(ModuleLibraryName()).extension().string();
}

std::string OverlayIndexLibraryName()
{
  return RegionFile("_overlays_index") + LibraryExtension();
}

std::string OverlayIndexStampName()
{
  return RegionFile("_overlays_index.version");
}

fs::path PacksDir(const fs::path& data_dir)
{
  return data_dir / "StaticRecompModules" / RegionFile("_packs");
}

std::string PackStamp(const std::string& tool_stamp, const std::string& patches_hash,
                      const fs::path& rel_path)
{
  return "mp7-pack-v1 zig-0.14.0-O2-native-nomemdep " + tool_stamp + " patches=" + patches_hash +
         " rel=" + mp7::Sha1OfFile(rel_path);
}

bool IsPackReady(const fs::path& packs_dir, const mp7::RelInfo& rel, const std::string& stamp)
{
  std::error_code ec;
  const fs::path lib = packs_dir / (rel.stem_lower + LibraryExtension());
  const fs::path stamp_file = packs_dir / (rel.stem_lower + ".version");
  return fs::is_regular_file(lib, ec) && ReadStamp(stamp_file) == stamp;
}

mp7::RecompileFn OverlayRecompiler(const Toolkit& kit, const fs::path& log_dir,
                                   const fs::path& log_file)
{
  SetEnvVar("DOLRECOMP_C_CHUNK_INSTRUCTIONS", std::to_string(kChunkInstructions));
  return [=](const fs::path& rel, const fs::path& output, std::uint32_t base) {
    std::ostringstream cmd;
    cmd << '"' << kit.dolrecomp.string() << "\" \"" << rel.string() << "\" \"" << output.string()
        << "\" --gamecube --rel-relocatable --rel-base=0x" << std::uppercase << std::hex
        << std::setw(8) << std::setfill('0') << base << kit.HookArgument();
    const fs::path rel_log = log_dir / (output.filename().string() + ".log");
    if (RunLoggedCommand(cmd.str(), log_dir, rel_log, false))
      return true;
    std::ifstream in(rel_log);
    AppendLogLine(log_file, std::string(std::istreambuf_iterator<char>(in), {}));
    return false;
  };
}

// Compiles the 6 GXRuntime C files once per data folder (stamped by tool_stamp + flags)
// so every REL pack links them directly without recompiling them 129 times.
std::vector<fs::path> EnsureRuntimeObjects(const Toolkit& kit, const fs::path& zig_exe,
                                           const fs::path& data_dir, const std::string& tool_stamp,
                                           std::size_t workers, const fs::path& log_file)
{
  std::error_code ec;
  const fs::path obj_dir = data_dir / "Cache" / "runtime_obj";
  const fs::path stamp_file = obj_dir / "runtime.version";
  const std::string flags = CompilerFlags({kit.gx_dir / "include", kit.abi_dir});
  const std::string expected_stamp = "rt-v1 " + std::string(mp7::ActiveRegion().id) + " " +
                                     tool_stamp + " extra=[" + ExtraCompilerFlags() + "]";
  const std::vector<fs::path> sources = RuntimeSources(kit.gx_dir);
  std::vector<fs::path> objects;
  objects.reserve(sources.size());
  bool all_exist = ReadStamp(stamp_file) == expected_stamp;
  for (std::size_t i = 0; i < sources.size(); ++i)
  {
    const fs::path obj = obj_dir / ("rt_" + std::to_string(i) + ".o");
    objects.push_back(obj);
    if (all_exist && !fs::is_regular_file(obj, ec))
      all_exist = false;
  }
  if (all_exist)
    return objects;

  RemoveFolder(obj_dir);
  fs::create_directories(obj_dir, ec);
  const std::string zig = "\"" + zig_exe.string() + "\"";
  const bool ok = mp7::ParallelFor(sources.size(), workers, [&](std::size_t i) {
    const fs::path job_log = obj_dir / ("rt_" + std::to_string(i) + ".log");
    const std::string cmd = zig + " cc " + flags + " -c \"" + sources[i].generic_string() +
                            "\" -o \"" + objects[i].generic_string() + "\"";
    if (!RunLoggedCommand(cmd, obj_dir, job_log, false))
    {
      AppendLogLine(log_file, "runtime compile failed: " + sources[i].string());
      return false;
    }
    std::error_code jec;
    fs::remove(job_log, jec);
    return true;
  });
  if (!ok)
    return {};
  const fs::path stamp_tmp = fs::path(stamp_file).concat(".building");
  {
    std::ofstream out(stamp_tmp, std::ios::binary | std::ios::trunc);
    out << expected_stamp << '\n';
  }
  fs::rename(stamp_tmp, stamp_file, ec);
  return objects;
}

// Builds one REL's pack in an isolated temp folder, verifies it, installs it atomically,
// deletes all temporary C and object files, and refines compile_rate.txt.
// Returns 0 on success, 1 on failure, 2 if cancelled/preempted.
int BuildSinglePack(const Toolkit& kit, const fs::path& zig_exe, const fs::path& data_dir,
                    const fs::path& game_dir, const mp7::RelInfo& rel, const std::string& stamp,
                    const std::vector<fs::path>& runtime_objs, std::size_t workers,
                    const fs::path& log_file, std::atomic<bool>* cancel, CompileRate* rate,
                    std::string* reason_out)
{
  std::error_code ec;
  const fs::path packs_dir = PacksDir(data_dir);
  const fs::path pack_tmp = BuildingDir(data_dir) / ("pack_" + rel.stem_lower);
  const auto cleanup = [&] { RemoveFolder(pack_tmp); };

  try
  {
    if (cancel && cancel->load(std::memory_order_relaxed))
      return 2;
    RemoveFolder(pack_tmp);
    const fs::path log_dir = pack_tmp / "log";
    const fs::path build_dir = pack_tmp / "build";
    fs::create_directories(log_dir);
    fs::create_directories(build_dir);

    const auto t0 = std::chrono::steady_clock::now();
    std::vector<fs::path> sources = mp7::GenerateOverlayPackCode(
        game_dir, kit.patch_table, rel.name, pack_tmp, OverlayRecompiler(kit, log_dir, log_file),
        kChunkInstructions);
    if (cancel && cancel->load(std::memory_order_relaxed))
    {
      cleanup();
      return 2;
    }
    if (runtime_objs.empty())
    {
      for (const fs::path& source : RuntimeSources(kit.gx_dir))
        sources.push_back(source);
    }

    const std::string lib_name = rel.stem_lower + LibraryExtension();
    std::string link_options;
#if !defined(_WIN32)
    link_options = " -lm";
#endif
    std::uint64_t source_bytes = 0;
    LibraryBuild lib_build{zig_exe,
                           CompilerFlags({kit.gx_dir / "include", kit.abi_dir}),
                           std::move(sources),
                           runtime_objs,
                           link_options,
                           "Compiling " + rel.name,
                           build_dir,
                           lib_name,
                           log_file,
                           workers};
    lib_build.emit_progress = false;
    lib_build.cancel = cancel;
    lib_build.out_source_bytes = &source_bytes;

    if (!BuildLibrary(std::move(lib_build), 0.0))
    {
      const bool cancelled = cancel && cancel->load(std::memory_order_relaxed);
      cleanup();
      if (cancelled)
        return 2;
      if (reason_out)
        *reason_out = "compile or link failed";
      return 1;
    }

    if (const std::string problem =
            mp7::CheckOverlayPack(build_dir / lib_name, game_dir, rel.name, rel.has_patched);
        !problem.empty())
    {
      cleanup();
      if (reason_out)
        *reason_out = "built pack is unusable: " + problem;
      return 1;
    }

    const fs::path dest = packs_dir / lib_name;
    const fs::path stamp_file = packs_dir / (rel.stem_lower + ".version");
    if (!InstallLibrary(build_dir / lib_name, dest, stamp_file, stamp, log_file))
    {
      cleanup();
      if (reason_out)
        *reason_out = "can't install pack";
      return 1;
    }

    const double elapsed =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    cleanup();

    if (rate)
    {
      const std::size_t jobs =
          static_cast<std::size_t>(rel.num_chunks) * (rel.has_patched ? 2u : 1u) + 7u;
      const std::size_t eff_workers = std::max<std::size_t>(1, std::min(workers, jobs));
      // Older packs count less and less, so that a time when the PC was busy is soon forgotten.
      constexpr double kKeep = 0.85;
      rate->pack_code_bytes = static_cast<std::uint64_t>(rate->pack_code_bytes * kKeep);
      rate->pack_worker_seconds *= kKeep;
      rate->pack_bytes += source_bytes;
      rate->pack_code_bytes += static_cast<std::uint64_t>(rel.text_size + rel.patched_text_size);
      rate->pack_seconds += elapsed;
      rate->pack_worker_seconds += elapsed * static_cast<double>(eff_workers);
      rate->pack_count += 1;
      WriteCompileRate(data_dir, *rate);
    }
    return 0;
  }
  catch (const std::exception& error)
  {
    cleanup();
    if (reason_out)
      *reason_out = error.what();
    AppendLogLine(log_file, rel.name + ": " + error.what());
    return 1;
  }
}

// Removes any pack in g<ID>_packs/ whose .version stamp doesn't match the current build.
void PruneStalePacks(const fs::path& packs_dir, const std::vector<mp7::RelInfo>& rels,
                     const std::string& tool_stamp, const std::string& patches_hash)
{
  std::error_code ec;
  if (!fs::is_directory(packs_dir, ec))
    return;
  std::unordered_map<std::string, std::string> expected;
  for (const mp7::RelInfo& rel : rels)
    expected.emplace(rel.stem_lower, PackStamp(tool_stamp, patches_hash, rel.path));

  const std::string ext = LibraryExtension();
  for (const auto& entry : fs::directory_iterator(packs_dir, ec))
  {
    if (!entry.is_regular_file(ec))
      continue;
    const fs::path p = entry.path();
    if (p.extension() == ".building")
    {
      fs::remove(p, ec);
      continue;
    }
    if (p.extension() != ext)
      continue;
    const std::string stem = p.stem().string();
    const auto it = expected.find(stem);
    const fs::path stamp_file = packs_dir / (stem + ".version");
    if (it == expected.end() || ReadStamp(stamp_file) != it->second)
    {
      fs::remove(stamp_file, ec);
      fs::remove(p, ec);
    }
  }
}

// Recompiles the overlay index and menu packs for short setup. Boards and minigames
// are built by --build-packs (either in the background while playing or before start).
bool BuildOverlays(const fs::path& exe_dir, const fs::path& data_dir, const fs::path& game_dir,
                   const std::string& tool_stamp, std::string why_not, std::size_t num_workers)
{
  std::error_code ec;
  const fs::path dest_dir = data_dir / "StaticRecompModules";
  const std::string index_name = OverlayIndexLibraryName();
  const fs::path index_dest = dest_dir / index_name;
  const fs::path index_stamp_file = dest_dir / OverlayIndexStampName();
  const fs::path packs_dir = PacksDir(data_dir);
  const fs::path log_file = data_dir / "Logs" / "overlay_build.log";
  const Toolkit kit(exe_dir);

  try
  {
    std::string patches_hash;
    std::string index_stamp;
    if (fs::is_regular_file(kit.patch_table, ec))
    {
      patches_hash = mp7::Sha1OfTextFile(kit.patch_table);
      index_stamp = std::string("mp7-overlays-v3 zig-0.14.0-O2-native-nomemdep ") + tool_stamp +
                    " patches=" + patches_hash + " game=" + mp7::Sha1OfGameCode(game_dir);
    }
    else if (why_not.empty())
    {
      why_not = "recomp-sdk/" +
                fs::relative(kit.patch_table, exe_dir / "recomp-sdk", ec).generic_string() +
                " is missing";
      g_no_compiler = true;
    }

    const std::vector<mp7::RelInfo> all_rels =
        mp7::InspectOverlays(game_dir, kit.patch_table, kChunkInstructions);
    std::vector<mp7::RelInfo> menu_rels;
    for (const mp7::RelInfo& rel : all_rels)
    {
      if (rel.kind == mp7::RelKind::Menu)
        menu_rels.push_back(rel);
    }

    const bool index_current = !index_stamp.empty() && fs::is_regular_file(index_dest, ec) &&
                               ReadStamp(index_stamp_file) == index_stamp;
    bool menus_current = index_current;
    if (menus_current)
    {
      for (const mp7::RelInfo& rel : menu_rels)
      {
        if (!IsPackReady(packs_dir, rel, PackStamp(tool_stamp, patches_hash, rel.path)))
        {
          menus_current = false;
          break;
        }
      }
    }
    if (index_current && menus_current)
    {
      // Clean up any leftover old monolithic overlay library from an earlier version.
      fs::remove(dest_dir / (RegionFile("_overlays") + LibraryExtension()), ec);
      fs::remove(dest_dir / RegionFile("_overlays.version"), ec);
      return true;
    }

    std::ofstream(log_file, std::ios::trunc);
    if (!why_not.empty())
      throw std::runtime_error(why_not);

    const auto zig_exe = EnsurePortableZig(exe_dir, data_dir, log_file);
    if (!zig_exe)
    {
      g_no_compiler = true;
      throw std::runtime_error("no C compiler");
    }
    SetZigCaches(data_dir);

    const std::vector<fs::path> runtime_objs =
        EnsureRuntimeObjects(kit, *zig_exe, data_dir, tool_stamp, num_workers, log_file);
    std::string link_options;
#if !defined(_WIN32)
    link_options = " -lm";
#endif

    // 1. Build the small index library if needed.
    if (!index_current)
    {
      fs::remove(index_stamp_file, ec);
      fs::remove(index_dest, ec);
      const fs::path index_tmp = BuildingDir(data_dir) / "index";
      RemoveFolder(index_tmp);
      const fs::path log_dir = index_tmp / "log";
      const fs::path build_dir = index_tmp / "build";
      fs::create_directories(log_dir);
      fs::create_directories(build_dir);

      EmitProgress(0.0, "Building overlay index...");
      std::vector<fs::path> sources = mp7::GenerateOverlayIndexCode(
          game_dir, kit.patch_table, index_tmp, num_workers,
          OverlayRecompiler(kit, log_dir, log_file), {}, kChunkInstructions);
      if (runtime_objs.empty())
      {
        for (const fs::path& source : RuntimeSources(kit.gx_dir))
          sources.push_back(source);
      }

      LibraryBuild lib_build{*zig_exe,
                             CompilerFlags({kit.gx_dir / "include", kit.abi_dir}),
                             std::move(sources),
                             runtime_objs,
                             link_options,
                             "Compiling overlay index",
                             build_dir,
                             index_name,
                             log_file,
                             num_workers};
      lib_build.emit_progress = false;
      if (!BuildLibrary(std::move(lib_build), 0.0))
      {
        RemoveFolder(index_tmp);
        throw std::runtime_error("compiling the overlay index failed");
      }
      if (const std::string problem = mp7::CheckOverlayLibrary(build_dir / index_name, game_dir);
          !problem.empty())
      {
        RemoveFolder(index_tmp);
        throw std::runtime_error("the new index library is unusable: " + problem);
      }
      if (!InstallLibrary(build_dir / index_name, index_dest, index_stamp_file, index_stamp,
                          log_file))
      {
        RemoveFolder(index_tmp);
        throw std::runtime_error("can't install the new index library");
      }
      RemoveFolder(index_tmp);
    }

    // Delete the old single g<ID>_overlays library and its stamp once the new index is in place.
    fs::remove(dest_dir / (RegionFile("_overlays") + LibraryExtension()), ec);
    fs::remove(dest_dir / RegionFile("_overlays.version"), ec);

    // Prune any packs whose stamp no longer matches (keeps valid packs for resume).
    PruneStalePacks(packs_dir, all_rels, tool_stamp, patches_hash);

    // 2. Build menu & core packs (resuming where a cancelled setup stopped).
    CompileRate rate = ReadCompileRate(data_dir);
    const std::size_t total_menus = menu_rels.size();
    std::size_t done_menus = 0;
    EmitProgress(0.05, "Compiling menus (0/" + std::to_string(total_menus) + ")...");
    for (const mp7::RelInfo& rel : menu_rels)
    {
      const std::string pstamp = PackStamp(tool_stamp, patches_hash, rel.path);
      if (!IsPackReady(packs_dir, rel, pstamp))
      {
        std::string reason;
        if (BuildSinglePack(kit, *zig_exe, data_dir, game_dir, rel, pstamp, runtime_objs,
                            num_workers, log_file, nullptr, &rate, &reason) != 0)
          throw std::runtime_error(rel.name + ": " + reason);
      }
      ++done_menus;
      const double frac =
          0.05 + 0.95 * (static_cast<double>(done_menus) / static_cast<double>(total_menus));
      EmitProgress(frac, "Compiling menus (" + std::to_string(done_menus) + "/" +
                             std::to_string(total_menus) + ")...");
    }

    EmitProgress(1.0, "Menus ready");
    return true;
  }
  catch (const std::exception& error)
  {
    const std::string text =
        std::string(StrictSetup() ? "Couldn't recompile the overlays: "
                                  : "The overlays will run on the JIT: ") +
        error.what();
    AppendLogLine(log_file, text);
    std::cerr << text << '\n';
    return false;
  }
}

bool WriteSetupStamp(const fs::path& file, bool native_main, bool native_overlays)
{
  std::ofstream out(file, std::ios::trunc);
  out << "main=" << (native_main ? "native" : "jit")
      << " overlays=" << (native_overlays ? "native" : "jit") << '\n';
  out.close();
  return static_cast<bool>(out);
}

// StaticRecompModules/module.ok: written last, only when both libraries are in place and
// current; prepare.done lists it, so a failed or cancelled compile makes the launcher run
// setup again instead of starting a game that can't run. It holds what decides the
// native code: the runtime ABI, the generator version, the patch set and both libraries'
// own stamps (which add the hook list, the compiler options and the game's code).
fs::path ModuleStamp(const fs::path& data_dir)
{
  return data_dir / "StaticRecompModules" / "module.ok";
}

// The last step: MP7NativeHost --precompile-shaders compiles the renderer's shaders for
// config.ini's backend and options (with the shader seed next to it) into {data}/Cache, so the
// first visit of each scene doesn't stall. Its progress lines are passed on. Not a setup failure:
// without it the game compiles them before its first start (Dolphin's progress screen).
// MP7_SETUP_SHADERS=0 skips it.
void PrecompileShaders(const fs::path& exe_dir, const fs::path& data_dir)
{
  if (const char* value = std::getenv("MP7_SETUP_SHADERS"); value && std::string_view(value) == "0")
    return;
#if defined(_WIN32)
  const fs::path host = exe_dir / "MP7NativeHost.exe";
#else
  const fs::path host = exe_dir / "MP7NativeHost";
#endif
  std::error_code ec;
  if (!fs::is_regular_file(host, ec))
  {
    SetupLog("shaders: MP7NativeHost not found next to setup; compiled at the first launch");
    return;
  }
  const fs::path log_file = data_dir / "Logs" / "shader_precompile.log";
  fs::create_directories(log_file.parent_path(), ec);
  const std::string cmd = "\"" + host.string() + "\" --precompile-shaders --user-dir \"" +
                          fs::absolute(data_dir, ec).string() + "\"";
  EmitProgress(0.0, "Preparing shaders");
  const auto t0 = std::chrono::steady_clock::now();
  bool ok = false;
#if defined(_WIN32)
  std::wstring wcmd = fs::path(cmd).wstring();
  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;
  HANDLE hlog = CreateFileW(log_file.wstring().c_str(), GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  if (hlog != INVALID_HANDLE_VALUE)
  {
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = hlog;
    si.hStdError = hlog;
  }
  PROCESS_INFORMATION pi{};
  DWORD exit_code = 1;
  if (CreateProcessW(nullptr, wcmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                     exe_dir.wstring().c_str(), &si, &pi))
  {
    // Pass on the host's "progress <0-1> <text>" lines while it runs.
    std::ifstream log(log_file, std::ios::binary);
    std::string pending;
    bool running = true;
    while (running)
    {
      running = WaitForSingleObject(pi.hProcess, 200) == WAIT_TIMEOUT;
      log.clear();
      char buffer[4096];
      while (log.read(buffer, sizeof(buffer)), log.gcount() > 0)
        pending.append(buffer, static_cast<std::size_t>(log.gcount()));
      std::size_t end;
      while ((end = pending.find('\n')) != std::string::npos)
      {
        std::string line = pending.substr(0, end);
        pending.erase(0, end + 1);
        if (!line.empty() && line.back() == '\r')
          line.pop_back();
        if (line.rfind("progress ", 0) == 0)
        {
          const std::size_t space = line.find(' ', 9);
          if (space != std::string::npos)
            EmitProgress(std::strtod(line.c_str() + 9, nullptr), line.substr(space + 1));
        }
      }
    }
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
  }
  if (hlog != INVALID_HANDLE_VALUE)
    CloseHandle(hlog);
  ok = exit_code == 0;
#else
  {
    std::ofstream log(log_file, std::ios::binary | std::ios::trunc);
    if (FILE* pipe = popen((cmd + " 2>&1").c_str(), "r"))
    {
      std::string line;
      for (int c = std::fgetc(pipe); c != EOF; c = std::fgetc(pipe))
      {
        if (c != '\n')
        {
          line += static_cast<char>(c);
          continue;
        }
        log << line << '\n' << std::flush;
        if (line.rfind("progress ", 0) == 0)
        {
          const std::size_t space = line.find(' ', 9);
          if (space != std::string::npos)
            EmitProgress(std::strtod(line.c_str() + 9, nullptr), line.substr(space + 1));
        }
        line.clear();
      }
      log << line;
      ok = pclose(pipe) == 0;
    }
  }
#endif
  const double seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  SetupLog(ok ? "shaders: precompiled in " + std::to_string(static_cast<int>(seconds)) + " s" :
                "shaders: precompile failed (see Logs/shader_precompile.log); compiled at the "
                "first launch");
}

std::string ReadWholeFile(const fs::path& file)
{
  std::ifstream in(file, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

std::string ModuleStampText(const fs::path& exe_dir, const fs::path& data_dir)
{
  std::error_code ec;
  const Toolkit kit(exe_dir);
  const fs::path modules = data_dir / "StaticRecompModules";
  return std::string("mp7-native-setup 1 runtime-abi=") + std::to_string(STATICRECOMP_ABI_VERSION) +
         " generator=" MP7_GENERATOR_HASH " patches=" +
         (fs::is_regular_file(kit.patch_table, ec) ? mp7::Sha1OfTextFile(kit.patch_table) : "none") +
         "\nmodule: " + ReadStamp(modules / RegionFile("_recomp.version")) +
         "\noverlays: " + ReadStamp(modules / OverlayIndexStampName()) + "\n";
}

// Written next to the libraries and renamed into place, so it is never half-written.
bool WriteModuleStamp(const fs::path& file, const std::string& text)
{
  std::error_code ec;
  const fs::path part = fs::path(file).concat(".building");
  {
    std::ofstream out(part, std::ios::binary | std::ios::trunc);
    out << text;
    out.close();
    if (!out)
      return false;
  }
  fs::rename(part, file, ec);
  return !ec;
}

// The last part of every successful setup: settings, both libraries and the stamps.
int FinishSetup(const fs::path& exe_dir, const fs::path& data_dir, const fs::path& game_dir,
                const BuildOptions& options, std::string_view message)
{
  std::error_code ec;
  const fs::path setup_stamp = SetupStamp(data_dir);
  fs::remove(setup_stamp, ec);
  // What the last setup left, to tell an update that rebuilt something from one that
  // found everything current ("Already set up").
  const fs::path module_stamp = ModuleStamp(data_dir);
  const std::string old_module_stamp = ReadWholeFile(module_stamp);
  fs::remove(module_stamp, ec);

  WriteGameSettings(data_dir, game_dir / "sys" / "main.dol");
  EnsureFourGameCubePorts(data_dir);
  EnsureDefaultControllerConfig(data_dir);

  bool native_main = false, native_overlays = false;
  try
  {
    const std::size_t workers = options.jobs ? options.jobs : ComputeSafeWorkerCount();
    const std::string tool_stamp = ToolStamp(Toolkit(exe_dir));
    SetProgressStage(0.10, options.skip_overlays ? 0.99 : 0.25);
    if (!options.skip_recomp)
    {
      native_main = BuildMainModule(exe_dir, data_dir, game_dir,
                                    "mp7-zig-0.14.0-O2-native-v3-nomemdep " + tool_stamp + " dol=" +
                                        mp7::Sha1OfFile(game_dir / "sys" / "main.dol"),
                                    workers);
    }
    std::string why_not;
    if (options.skip_overlays || options.skip_recomp)
      why_not = "skipped with an option";
    else if (!native_main)
      why_not = "the main module wasn't built, see static_recomp_build.log";
    // From here on the game can be played, also when the long part that follows is
    // cancelled: the overlays then run on the JIT until setup runs again. Strict
    // setup writes the stamp only once everything is native.
    if (!StrictSetup())
      WriteSetupStamp(setup_stamp, native_main, false);
    SetProgressStage(0.25, 0.99);
    native_overlays = BuildOverlays(exe_dir, data_dir, game_dir, tool_stamp, why_not, workers);
  }
  catch (const std::exception& error)
  {
    std::cerr << (StrictSetup() ? "Setup failed: " : "The game will run on the JIT: ")
              << error.what() << '\n';
    SetupLog(std::string("setup failed: ") + error.what());
  }
  RemoveFolder(BuildingDir(data_dir));

  if (StrictSetup() && !(native_main && native_overlays))
  {
    // A full drive also makes the compiler fail, so check the space first.
    const fs::space_info space = fs::space(data_dir, ec);
    const bool full = !ec && space.available < (std::uintmax_t{1} << 30);
    const int code = g_no_compiler ? kExitNoCompiler : full ? kExitNoSpace : kExitCompileFailed;
    const std::string part = native_main ? "boards, minigames and menus" : "main program";
    const std::string log = native_main ? "overlay_build.log" : "static_recomp_build.log";
    std::string text;
    if (code == kExitNoCompiler)
      text = "The compiler or recompiler that comes with the game is missing or can't be "
             "used, so the " + part + " couldn't be recompiled. Details: Logs/" + log;
    else if (code == kExitNoSpace)
      text = "There isn't enough free space in the game's data folder (1 GB or more is "
             "needed). Details: Logs/" + log;
    else
      text = "Recompiling the " + part + " failed. Details: Logs/" + log;
    std::cerr << text << '\n';
    SetupLog(text);
    return code;
  }

  // Both libraries are current: module.ok first, then setup.ok.
  std::string module_text;
  if (native_main && native_overlays)
  {
    module_text = ModuleStampText(exe_dir, data_dir);
    if (!WriteModuleStamp(module_stamp, module_text))
    {
      std::cerr << "Can't write to the game's data folder. Check that the drive isn't full.\n";
      SetupLog("can't write StaticRecompModules/module.ok");
      return StrictSetup() ? kExitNoSpace : 1;
    }
  }
  if (!WriteSetupStamp(setup_stamp, native_main, native_overlays))
  {
    std::cerr << "Can't write to the game's data folder. Check that the drive isn't full.\n";
    SetupLog("can't write setup.ok");
    return StrictSetup() ? kExitNoSpace : 1;
  }
  SetupLog(std::string("setup finished: main=") + (native_main ? "native" : "jit") +
           " overlays=" + (native_overlays ? "native" : "jit"));
  // "Already set up" only when the native code was current; an update that rebuilt it
  // says so.
  if (message == "Already set up" && (module_text.empty() || module_text != old_module_stamp))
    message = "Setup complete (native code updated)";
  if (native_main && native_overlays)
  {
    SetProgressStage(0.99, 1.0);
    PrecompileShaders(exe_dir, data_dir);
  }
  SetProgressStage(0.0, 1.0);
  EmitProgress(1.0, message);
  return 0;
}

int WriteOverlayCode(const fs::path& exe_dir, const fs::path& game_dir, const fs::path& code_dir,
                     std::size_t workers)
{
  std::error_code ec;
  const fs::path output = fs::absolute(code_dir, ec);
  if (!UseRegionOf(game_dir))
    return 1;
  try
  {
    if (fs::exists(output) && !fs::is_empty(output))
      throw std::runtime_error("the folder isn't empty: " + output.string());
    const fs::path log_dir = output / "log";
    fs::create_directories(log_dir);
    const Toolkit kit(exe_dir);
    const auto sources =
        mp7::GenerateOverlayCode(fs::absolute(game_dir), kit.patch_table, output, workers,
                                 OverlayRecompiler(kit, log_dir, log_dir / "errors.log"), {});
    std::cout << "wrote " << sources.size() << " C files\n";
    return 0;
  }
  catch (const std::exception& error)
  {
    std::cerr << "error: " << error.what() << '\n';
    return 1;
  }
}

std::string HashPatchTable(const fs::path& patch_table)
{
  std::error_code ec;
  return fs::is_regular_file(patch_table, ec) ? mp7::Sha1OfTextFile(patch_table) : "none";
}

// Fast (<1s), no-compile status and time estimates for Part B's settings window.
int RunPackStatus(const fs::path& exe_dir, const fs::path& data_dir, std::size_t max_jobs)
{
  std::error_code ec;
  const fs::path game_dir = data_dir / "Game";
  if (!fs::is_regular_file(game_dir / "sys" / "main.dol", ec) ||
      !fs::is_regular_file(game_dir / "sys" / "boot.bin", ec) || !UseRegionOf(game_dir))
  {
    std::cerr << "no valid extracted game in " << game_dir.string() << '\n';
    return 1;
  }
  try
  {
    const Toolkit kit(exe_dir);
    const std::string tool_stamp = ToolStamp(kit);
    const std::string patches_hash = HashPatchTable(kit.patch_table);
    const fs::path packs_dir = PacksDir(data_dir);
    const std::string ext = LibraryExtension();
    const std::vector<mp7::RelInfo> rels =
        mp7::InspectOverlays(game_dir, kit.patch_table, kChunkInstructions);
    const CompileRate rate = ReadCompileRate(data_dir);

    std::size_t full_workers = ComputeSafeWorkerCount();
    if (max_jobs > 0)
      full_workers = std::min(full_workers, max_jobs);
    const std::size_t bg_workers = BackgroundWorkerCount(max_jobs);

    std::size_t ready = 0;
    std::size_t missing_boards = 0;
    std::size_t missing_minigames = 0;
    double eta_full = 0.0;
    double eta_bg = 0.0;
    std::vector<double> minigame_times;

    for (const mp7::RelInfo& rel : rels)
    {
      if (rel.kind == mp7::RelKind::Minigame)
        minigame_times.push_back(rate.EstimatePackSeconds(rel, full_workers));
      const fs::path lib = packs_dir / (rel.stem_lower + ext);
      const fs::path stamp_file = packs_dir / (rel.stem_lower + ".version");
      const bool pack_ready =
          fs::is_regular_file(lib, ec) && fs::is_regular_file(stamp_file, ec) &&
          ReadStamp(stamp_file) == PackStamp(tool_stamp, patches_hash, rel.path);
      if (pack_ready)
      {
        ++ready;
      }
      else
      {
        if (rel.kind == mp7::RelKind::Board)
          ++missing_boards;
        else if (rel.kind == mp7::RelKind::Minigame)
          ++missing_minigames;
        eta_full += rate.EstimatePackSeconds(rel, full_workers);
        eta_bg += rate.EstimatePackSeconds(rel, bg_workers);
      }
    }

    double median_mg = 0.0;
    double largest_mg = 0.0;
    if (!minigame_times.empty())
    {
      std::sort(minigame_times.begin(), minigame_times.end());
      median_mg = minigame_times[minigame_times.size() / 2];
      largest_mg = minigame_times.back();
    }

    std::cout << "ready " << ready << '\n'
              << "total " << rels.size() << '\n'
              << "missing_boards " << missing_boards << '\n'
              << "missing_minigames " << missing_minigames << '\n'
              << "eta_full " << static_cast<std::uint64_t>(std::ceil(eta_full)) << '\n'
              << "eta_background " << static_cast<std::uint64_t>(std::ceil(eta_bg)) << '\n'
              << "eta_median_minigame " << static_cast<std::uint64_t>(std::ceil(median_mg)) << '\n'
              << "eta_largest_minigame " << static_cast<std::uint64_t>(std::ceil(largest_mg))
              << '\n'
              << std::flush;
    return 0;
  }
  catch (const std::exception& error)
  {
    std::cerr << "error: " << error.what() << '\n';
    return 1;
  }
}

// Builds missing packs (boards first, then minigames), accepting stdin commands
// (need <rel>, background, full, quit) and emitting flushed stdout lines.
int RunBuildPacks(const fs::path& exe_dir, const fs::path& data_dir, bool start_background,
                  std::size_t max_jobs, const std::string& first_need)
{
  EnsureDataDirectories(data_dir);
  KillChildrenWithThisProcess();

  DataFolderLock folder_lock;
  if (!folder_lock.Acquire(data_dir))
  {
    std::cerr << "another MP7RecompPrepare --build-packs is already running for "
              << data_dir.string() << '\n';
    return kExitAlreadyRunning;
  }

  const fs::path game_dir = data_dir / "Game";
  if (!IsValidExtractedMp7(game_dir) || !UseRegionOf(game_dir))
  {
    std::cerr << "no valid extracted game in " << game_dir.string() << '\n';
    return 1;
  }

  const fs::path log_file = data_dir / "Logs" / "pack_build.log";
  const Toolkit kit(exe_dir);
  if (!kit.Complete())
  {
    std::cerr << "dolrecomp or recomp-sdk is missing next to this program\n";
    return kExitNoCompiler;
  }
  const auto zig_exe = EnsurePortableZig(exe_dir, data_dir, log_file);
  if (!zig_exe)
  {
    std::cerr << "no C compiler found\n";
    return kExitNoCompiler;
  }
  SetZigCaches(data_dir);

  const std::string tool_stamp = ToolStamp(kit);
  const std::string patches_hash = HashPatchTable(kit.patch_table);
  const fs::path packs_dir = PacksDir(data_dir);

  std::vector<mp7::RelInfo> all_rels;
  try
  {
    all_rels = mp7::InspectOverlays(game_dir, kit.patch_table, kChunkInstructions);
  }
  catch (const std::exception& error)
  {
    std::cerr << "error: " << error.what() << '\n';
    return 1;
  }

  // Index by lowercase stem and compute each pack's expected stamp once.
  std::unordered_map<std::string, std::size_t> by_stem;
  std::vector<std::string> stamps(all_rels.size());
  std::vector<bool> done_flags(all_rels.size(), false);
  std::size_t done_count = 0;
  for (std::size_t i = 0; i < all_rels.size(); ++i)
  {
    by_stem.emplace(all_rels[i].stem_lower, i);
    stamps[i] = PackStamp(tool_stamp, patches_hash, all_rels[i].path);
    if (IsPackReady(packs_dir, all_rels[i], stamps[i]))
    {
      done_flags[i] = true;
      ++done_count;
    }
  }

  // Default queue order: any missing menus, then boards, then minigames.
  std::deque<std::size_t> normal_queue;
  for (mp7::RelKind kind : {mp7::RelKind::Menu, mp7::RelKind::Board, mp7::RelKind::Minigame})
  {
    for (std::size_t i = 0; i < all_rels.size(); ++i)
    {
      if (!done_flags[i] && all_rels[i].kind == kind)
        normal_queue.push_back(i);
    }
  }

  std::size_t full_workers = ComputeSafeWorkerCount();
  if (max_jobs > 0)
    full_workers = std::min(full_workers, max_jobs);
  const std::size_t bg_workers = BackgroundWorkerCount(max_jobs);
  const std::vector<fs::path> runtime_objs =
      EnsureRuntimeObjects(kit, *zig_exe, data_dir, tool_stamp,
                           start_background ? bg_workers : full_workers, log_file);

  std::mutex out_mutex;
  const auto emit = [&](const std::string& line) {
    const std::lock_guard lock(out_mutex);
    std::cout << line << '\n' << std::flush;
  };

  std::mutex state_mutex;
  std::deque<std::size_t> need_queue;
  // Known before the first build, unlike a "need" line, which can arrive after packs-ready.
  if (const auto it = by_stem.find(mp7::LowerStem(first_need)); it != by_stem.end())
  {
    const std::size_t idx = it->second;
    const fs::path lib = packs_dir / (all_rels[idx].stem_lower + LibraryExtension());
    if (done_flags[idx] &&
        !mp7::CheckOverlayPack(lib, game_dir, all_rels[idx].name, all_rels[idx].has_patched).empty())
    {
      done_flags[idx] = false;
      --done_count;
    }
    if (done_flags[idx])
      emit("pack " + std::to_string(done_count) + " " + std::to_string(all_rels.size()) + " " +
           all_rels[idx].name);
    else
      need_queue.push_back(idx);
  }
  std::unordered_set<std::size_t> failed_set;
  std::atomic<bool> quit_requested{false};
  std::atomic<bool> preempt_current{false};
  std::atomic<bool> building_urgent{false};
  bool background_mode = start_background;
  SetBackgroundPriority(background_mode);

  CompileRate rate = ReadCompileRate(data_dir);
  const auto compute_eta = [&](bool bg) -> std::uint64_t {
    const std::size_t w = bg ? bg_workers : full_workers;
    double total_sec = 0.0;
    for (std::size_t i = 0; i < all_rels.size(); ++i)
    {
      if (!done_flags[i] && !failed_set.contains(i))
        total_sec += rate.EstimatePackSeconds(all_rels[i], w);
    }
    return static_cast<std::uint64_t>(std::ceil(total_sec));
  };

  // Stdin reader thread: handles need <rel>, background, full, quit, and EOF.
  std::thread stdin_thread([&] {
    std::string line;
    while (std::getline(std::cin, line))
    {
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      std::istringstream in(line);
      std::string cmd;
      if (!(in >> cmd))
        continue;
      if (cmd == "quit")
      {
        quit_requested.store(true);
        preempt_current.store(true);
        break;
      }
      else if (cmd == "background")
      {
        std::uint64_t eta = 0;
        {
          const std::lock_guard lock(state_mutex);
          background_mode = true;
          if (!building_urgent.load())
            SetBackgroundPriority(true);
          eta = compute_eta(true);
        }
        emit("eta " + std::to_string(eta));
      }
      else if (cmd == "full")
      {
        std::uint64_t eta = 0;
        {
          const std::lock_guard lock(state_mutex);
          background_mode = false;
          SetBackgroundPriority(false);
          eta = compute_eta(false);
        }
        emit("eta " + std::to_string(eta));
      }
      else if (cmd == "need")
      {
        std::string rel_arg;
        in >> rel_arg;
        const std::string key = mp7::LowerStem(rel_arg);
        const auto it = by_stem.find(key);
        if (it == by_stem.end())
        {
          emit("pack-failed " + rel_arg + " unknown overlay");
          continue;
        }
        const std::size_t idx = it->second;
        bool already_valid = false;
        std::size_t cur_done = 0;
        {
          const std::lock_guard lock(state_mutex);
          if (done_flags[idx])
          {
            // Verify on-disk pack is not damaged when explicitly requested.
            const fs::path lib = packs_dir / (all_rels[idx].stem_lower + LibraryExtension());
            if (mp7::CheckOverlayPack(lib, game_dir, all_rels[idx].name, all_rels[idx].has_patched)
                    .empty())
            {
              already_valid = true;
              cur_done = done_count;
            }
            else
            {
              done_flags[idx] = false;
              if (done_count > 0)
                --done_count;
              failed_set.erase(idx);
              need_queue.push_front(idx);
              if (!building_urgent.load())
                preempt_current.store(true);
            }
          }
          else
          {
            failed_set.erase(idx);
            if (std::find(need_queue.begin(), need_queue.end(), idx) == need_queue.end())
              need_queue.push_front(idx);
            if (!building_urgent.load())
              preempt_current.store(true);
          }
        }
        if (already_valid)
          emit("pack " + std::to_string(cur_done) + " " + std::to_string(all_rels.size()) + " " +
               all_rels[idx].name);
      }
    }
    // EOF on stdin means quit (also handles parent process death).
    quit_requested.store(true);
    preempt_current.store(true);
  });

#if defined(__APPLE__)
  // On macOS, also watch for parent exit in case stdin was not a pipe.
  const pid_t parent_pid = getppid();
  std::atomic<bool> watch_stop{false};
  std::thread parent_watch([&] {
    while (!watch_stop.load() && !quit_requested.load())
    {
      if (getppid() != parent_pid)
      {
        quit_requested.store(true);
        preempt_current.store(true);
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
  });
#endif

  emit("eta " + std::to_string(compute_eta(background_mode)));

  while (!quit_requested.load())
  {
    std::size_t idx = all_rels.size();
    bool is_urgent = false;
    bool bg = false;
    {
      const std::lock_guard lock(state_mutex);
      while (!need_queue.empty())
      {
        const std::size_t cand = need_queue.front();
        need_queue.pop_front();
        if (!done_flags[cand])
        {
          idx = cand;
          is_urgent = true;
          break;
        }
      }
      if (!is_urgent)
      {
        while (!normal_queue.empty())
        {
          const std::size_t cand = normal_queue.front();
          normal_queue.pop_front();
          if (!done_flags[cand] && !failed_set.contains(cand))
          {
            idx = cand;
            break;
          }
        }
      }
      bg = background_mode;
      building_urgent.store(is_urgent);
      preempt_current.store(false);
    }

    if (idx >= all_rels.size())
    {
      emit("packs-ready");
      RemoveFolder(BuildingDir(data_dir));  // the compiler's cache, hundreds of MB
      break;
    }

    const std::size_t workers = is_urgent ? full_workers : (bg ? bg_workers : full_workers);
    SetBackgroundPriority(!is_urgent && bg);

    std::atomic<bool> pack_cancel{false};
    // Monitor quit/preemption while BuildSinglePack runs.
    std::atomic<bool> monitor_stop{false};
    std::thread monitor([&] {
      while (!monitor_stop.load())
      {
        if (quit_requested.load() || (!is_urgent && preempt_current.load()))
        {
          pack_cancel.store(true);
          break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
      }
    });

    std::string reason;
    const int rc = BuildSinglePack(kit, *zig_exe, data_dir, game_dir, all_rels[idx], stamps[idx],
                                   runtime_objs, workers, log_file, &pack_cancel, &rate, &reason);
    monitor_stop.store(true);
    monitor.join();

    if (rc == 2)
    {
      if (quit_requested.load())
        break;
      // Preempted by a `need <rel>`: put this pack back in the normal queue.
      const std::lock_guard lock(state_mutex);
      normal_queue.push_front(idx);
      continue;
    }
    if (rc == 0)
    {
      std::size_t cur_done = 0;
      std::uint64_t eta = 0;
      {
        const std::lock_guard lock(state_mutex);
        if (!done_flags[idx])
        {
          done_flags[idx] = true;
          ++done_count;
        }
        cur_done = done_count;
        eta = compute_eta(background_mode);
      }
      emit("pack " + std::to_string(cur_done) + " " + std::to_string(all_rels.size()) + " " +
           all_rels[idx].name);
      emit("eta " + std::to_string(eta));
    }
    else
    {
      for (char& c : reason)
      {
        if (c == '\n' || c == '\r')
          c = ' ';
      }
      {
        const std::lock_guard lock(state_mutex);
        failed_set.insert(idx);
      }
      emit("pack-failed " + all_rels[idx].name + " " + (reason.empty() ? "build failed" : reason));
    }
  }

#if defined(__APPLE__)
  watch_stop.store(true);
  parent_watch.join();
#endif
  if (quit_requested.load())
  {
    stdin_thread.join();
    return 0;
  }
  // All packs are ready and stdin may still be open: the reader can't be woken, and it uses
  // this function's variables. Every file is closed by now; the system frees the lock.
  std::fflush(nullptr);
  std::_Exit(0);
}

void PrintUsage()
{
  std::cerr << "usage: MP7RecompPrepare --data <recompdata-dir> [--game=<disc-or-folder>] [--force] [--skip-recomp]\n"
               "       [--skip-overlays]  don't recompile the overlays (only with MP7_STRICT_SETUP=0)\n"
               "       [--jobs <n>]       compile this many files at once\n"
               "       MP7RecompPrepare --data <recompdata-dir> --build-packs [--background] [--need <rel>] [--jobs <n>]\n"
               "                          build missing board and minigame packs (stdin: need/background/full/quit)\n"
               "       MP7RecompPrepare --data <recompdata-dir> --pack-status [--jobs <n>]\n"
               "                          print ready/total pack counts and time estimates without compiling\n"
               "       MP7RecompPrepare --game=<extracted folder> --write-overlay-code <empty folder>\n"
               "                          only write the overlays' C code, for tests\n"
               "       Strict by default (no JIT fallback): setup.ok and StaticRecompModules/module.ok\n"
               "       only when everything is native; exit 6 = no compiler, 7 = compile failed,\n"
               "       8 = no space, 9 = pack builder already running; Logs/setup.log.\n"
               "       MP7_STRICT_SETUP=0: the old JIT fallback (development)\n";
}
}  // namespace

int RunSetup(int argc, char** argv)
{
  LowerPriority();
  const fs::path exe_dir = ExecutableDirectory(argv[0]);
  fs::path data_dir;
  fs::path source_path;
  bool force = false;
  bool skip_recomp = false;
  bool skip_overlays = false;
  bool build_packs = false;
  bool pack_status = false;
  bool background = false;
  std::string first_need;
  std::size_t jobs = 0;
  fs::path code_dir;

  if (const char* env_data = std::getenv("RECOMPLAUNCHER_DATA"); env_data && *env_data)
    data_dir = env_data;

  for (int i = 1; i < argc; ++i)
  {
    const std::string_view arg(argv[i]);
    if (arg == "--data" && i + 1 < argc)
      data_dir = argv[++i];
    else if (arg.starts_with("--data="))
      data_dir = std::string(arg.substr(7));
    else if (arg == "--game" && i + 1 < argc)
      source_path = argv[++i];
    else if (arg.starts_with("--game="))
      source_path = std::string(arg.substr(7));
    else if (arg == "--force")
      force = true;
    else if (arg == "--skip-recomp")
      skip_recomp = true;
    else if (arg == "--skip-overlays")
      skip_overlays = true;
    else if (arg == "--build-packs")
      build_packs = true;
    else if (arg == "--pack-status")
      pack_status = true;
    else if (arg == "--background")
      background = true;
    else if (arg == "--need" && i + 1 < argc)
      first_need = argv[++i];
    else if (arg == "--jobs" && i + 1 < argc)
      jobs = static_cast<std::size_t>(std::clamp(std::atoi(argv[++i]), 1, 256));
    else if (arg == "--write-overlay-code" && i + 1 < argc)
      code_dir = argv[++i];
    else if (arg == "--help" || arg == "-h")
    {
      PrintUsage();
      return 0;
    }
    else
    {
      std::cerr << "unknown option: " << arg << '\n';
      PrintUsage();
      return 2;
    }
  }

  if (!code_dir.empty())
    return WriteOverlayCode(exe_dir, source_path, code_dir, jobs ? jobs : ComputeSafeWorkerCount());

  if (data_dir.empty())
  {
    std::cerr << "--data <dir> (or RECOMPLAUNCHER_DATA) is required\n";
    return 2;
  }

  std::error_code ec;
  if (const fs::path abs_data = fs::absolute(data_dir, ec); !ec)
    data_dir = abs_data;
  ec.clear();
  if (pack_status)
    return RunPackStatus(exe_dir, data_dir, jobs);
  if (build_packs)
    return RunBuildPacks(exe_dir, data_dir, background, jobs, first_need);
  if (!source_path.empty())
  {
    if (const fs::path abs_src = fs::absolute(source_path, ec); !ec)
      source_path = abs_src;
    ec.clear();
  }
  EnsureDataDirectories(data_dir);
  if (StrictSetup())
  {
    g_setup_log = data_dir / "Logs" / "setup.log";
    if (!std::ofstream(g_setup_log, std::ios::trunc))
    {
      g_setup_log.clear();
      std::cerr << "Can't write to the game's data folder " << data_dir.string()
                << ". Check that the drive isn't full and that the folder can be written.\n";
      return kExitNoSpace;
    }
    SetupLog("setup started (strict), data folder " + data_dir.string());
    if (skip_recomp || skip_overlays)
    {
      std::cerr << "--skip-recomp and --skip-overlays need MP7_STRICT_SETUP=0 (development only): the game has no JIT\n";
      SetupLog("refused: --skip-recomp or --skip-overlays");
      return 2;
    }
  }

  // The game's pack builder uses the same folders.
  DataFolderLock folder_lock;
  if (!folder_lock.Acquire(data_dir))
  {
    std::cerr << "Mario Party 7 is still compiling or running with this data folder. Close it and try again.\n";
    SetupLog("refused: another build uses the data folder");
    return kExitAlreadyRunning;
  }

  // Clean up any partial extraction left behind by a previously cancelled run.
  const fs::path game_dir = data_dir / "Game";
  const fs::path staging_dir = data_dir / "Game.extracting";
  fs::remove_all(staging_dir, ec);
  ec.clear();
  // The same for a build. Older versions used Cache/recomp.
  RemoveFolder(data_dir / "Cache" / "recomp");
  RemoveFolder(BuildingDir(data_dir));
  // Before 0.3.7 setup downloaded its compiler (330 MB) to Cache/zig; now it is in the release.
#if defined(_WIN32)
  const fs::path bundled_zig = exe_dir / "zig" / "zig.exe";
#else
  const fs::path bundled_zig = exe_dir / "zig" / "zig";
#endif
  if (fs::is_regular_file(bundled_zig, ec))
    RemoveFolder(data_dir / "Cache" / "zig");
  ec.clear();
  KillChildrenWithThisProcess();

  const auto finish = [&](std::string_view message) {
    return FinishSetup(exe_dir, data_dir, game_dir, {skip_recomp, skip_overlays, jobs}, message);
  };

  // Re-runs after an update (keeps_copy=true) may omit --game. If the extracted
  // tree is already valid, refresh settings and finish immediately.
  if (!force && IsValidExtractedMp7(game_dir) && source_path.empty())
  {
    if (!UseRegionOf(game_dir))
      return 1;
    return finish("Already set up");
  }

  if (source_path.empty())
  {
    EmitWrongInput("No Mario Party 7 disc image or extracted folder was provided.");
    return 1;
  }

  if (!fs::exists(source_path, ec))
  {
    EmitWrongInput("Selected game file or folder does not exist.");
    return 1;
  }

  // If the player re-ran setup with the same copy and Game/ is already valid. A disc from
  // another region replaces it.
  const std::string source_region = SourceRegionId(source_path);
  const mp7::Region* const present = mp7::FindRegionById(GameDiscId(game_dir));
  if (!force && IsValidExtractedMp7(game_dir) && present &&
      GameRevision(game_dir) == present->revision &&
      (source_region.empty() || source_region == present->id) && UseRegionOf(game_dir))
    return finish("Already set up");

  EmitProgress(0.01, "Opening " + source_path.filename().string());

  if (fs::is_directory(source_path, ec))
  {
    if (!IsValidExtractedMp7(source_path))
    {
      EmitWrongInput("Selected folder is not an extracted Mario Party 7 copy.");
      return 1;
    }
    if (!UseRegionOf(source_path))
      return 1;
    fs::create_directories(staging_dir, ec);
    std::string copy_err;
    if (!CopyExtractedFolder(source_path, staging_dir, &copy_err))
    {
      fs::remove_all(staging_dir, ec);
      std::cerr << copy_err << '\n';
      return 1;
    }
  }
  else
  {
    std::unique_ptr<DiscIO::Volume> volume = DiscIO::CreateVolume(source_path.string());
    if (!volume)
    {
      EmitWrongInput("Could not read disc image. Provide a valid GameCube .iso or .rvz.");
      return 1;
    }
    const DiscIO::Partition partition = volume->GetGamePartition();
    const std::string disc_id = volume->GetGameID(partition);
    const std::optional<std::uint16_t> disc_revision = volume->GetRevision(partition);
    if (!UseRegionOf(disc_id, disc_revision ? std::optional<int>(*disc_revision) : std::nullopt))
      return 1;
    const DiscIO::FileSystem* filesystem = volume->GetFileSystem(partition);
    if (!filesystem || !filesystem->IsValid())
    {
      EmitWrongInput("Disc image has an invalid or corrupted GameCube filesystem.");
      return 1;
    }

    fs::create_directories(staging_dir / "files", ec);
    if (ec)
    {
      std::cerr << "Could not create extraction directory: " << ec.message() << '\n';
      return 1;
    }

    EmitProgress(0.04, "Extracting system files");
    if (!DiscIO::ExportSystemData(*volume, partition, staging_dir.string()))
    {
      fs::remove_all(staging_dir, ec);
      std::cerr << "Failed while extracting GameCube system files (sys/).\n";
      return 1;
    }

    const std::uint32_t total = std::max<std::uint32_t>(1, filesystem->GetRoot().GetTotalChildren());
    std::uint32_t completed = 0;
    EmitProgress(0.06, "Extracting game files");
    DiscIO::ExportDirectory(
        *volume, partition, filesystem->GetRoot(), true, "", (staging_dir / "files").string(),
        [&](const std::string& rel_path)
        {
          ++completed;
          if (completed % 20 == 0 || completed >= total)
          {
            const double frac =
                0.06 + 0.61 * (static_cast<double>(completed) / static_cast<double>(total));
            EmitProgress(frac, "Extracting " + rel_path);
          }
          return false;
        });
  }

  EmitProgress(0.68, "Verifying extracted files");
  if (!IsValidExtractedMp7(staging_dir))
  {
    fs::remove_all(staging_dir, ec);
    EmitWrongInput("Extracted files failed Mario Party 7 validation.");
    return 1;
  }
  if (!UseRegionOf(staging_dir))
  {
    fs::remove_all(staging_dir, ec);
    return 1;
  }

  fs::remove(SetupStamp(data_dir), ec);
  fs::remove_all(game_dir, ec);
  ec.clear();
  fs::rename(staging_dir, game_dir, ec);
  if (ec)
  {
    fs::remove_all(staging_dir, ec);
    std::cerr << "Could not finalize extracted game folder: " << ec.message() << '\n';
    return 1;
  }

  return finish("Setup complete");
}

// Linking the overlay library opens all of its 3266 object files at once, but a normal
// account may have 1024 files open on Linux and 256 on macOS. The compiler inherits this.
static void RaiseOpenFileLimit()
{
#if !defined(_WIN32)
  constexpr rlim_t kWanted = 10240;  // macOS accepts no more (OPEN_MAX)
  rlimit limit{};
  if (getrlimit(RLIMIT_NOFILE, &limit) != 0 || limit.rlim_cur >= kWanted)
    return;
  limit.rlim_cur = limit.rlim_max == RLIM_INFINITY ? kWanted : std::min(kWanted, limit.rlim_max);
  if (setrlimit(RLIMIT_NOFILE, &limit) != 0 || limit.rlim_cur < 4096)
    std::cerr << "warning: only " << limit.rlim_cur
              << " files may be open at once; if linking fails, raise it with ulimit -n\n";
#endif
}

int main(int argc, char** argv)
{
  RaiseOpenFileLimit();
  const int code = RunSetup(argc, argv);
  if (code != 0)
    SetupLog("setup ended with exit code " + std::to_string(code));
  return code;
}
