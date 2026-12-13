// Headless Mario Party 7 (GP7E01) disc extractor & setup helper for RecompLauncher.
// Writes strictly under --data (<recompdata>), emits `progress <0-1> <text>` lines,
// and prints `wrong-input game <reason>` on an invalid disc/folder.

#include "moderngekko/game.hpp"

#include "DiscIO/DiscExtractor.h"
#include "DiscIO/Filesystem.h"
#include "DiscIO/Volume.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace
{
constexpr std::string_view kRequiredDiscId = "GP7E01";
constexpr std::uint32_t kDefaultIdlePc = 0x800A5248u;

void EmitProgress(double fraction, std::string_view message)
{
  const double clamped = std::clamp(fraction, 0.0, 1.0);
  std::cout << "progress " << std::fixed << std::setprecision(3) << clamped << ' ' << message
            << '\n'
            << std::flush;
}

void EmitWrongInput(std::string_view reason)
{
  std::cout << "wrong-input game " << reason << '\n' << std::flush;
  std::cerr << reason << '\n';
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
  fs::create_directories(data_dir / "Mods", ec);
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
         "Microphone/Button = M | SPACE\n"
      << "[GCPad2]\n"
      << "Device = " << kbd_device << '\n'
      << "Microphone/Button = M | SPACE\n"
      << "[GCPad3]\n[GCPad4]\n";
#else
  out << "[GCPad1]\n[GCPad2]\n[GCPad3]\n[GCPad4]\n";
#endif
}

void WriteGameSettings(const fs::path& data_dir, const fs::path& main_dol)
{
  const std::uint32_t idle_pc = DetectSdkIdlePc(main_dol).value_or(kDefaultIdlePc);
  const fs::path ini_path = data_dir / "GameSettings" / "GP7E01.ini";
  std::ofstream out(ini_path, std::ios::trunc);
  if (!out)
    return;
  out << "# GP7E01 - Mario Party 7 (USA)\n"
      << "[Core]\n"
      << "StaticRecompIdlePC = 0x" << std::uppercase << std::hex << std::setw(8)
      << std::setfill('0') << idle_pc << "\n"
      << "FastDiscSpeed = False\n"
      << "EmulationSpeed = 1.0\n"
      << "SyncOnSkipIdle = True\n"
      << "PrecisionFrameTiming = True\n"
      << "AudioFillGaps = True\n"
      << "AudioPreservePitch = True\n\n"
      << "[Video_Hacks]\n"
      << "EFBAccessEnable = True\n"
      << "EFBEmulateFormatChanges = True\n"
      << "ImmediateXFBEnable = False\n\n"
      << "[Video_Settings]\n"
      << "SafeTextureCacheColorSamples = 512\n";
}

bool IsValidExtractedMp7(const fs::path& game_dir)
{
  if (!fs::is_regular_file(game_dir / "sys" / "main.dol") ||
      !fs::is_regular_file(game_dir / "sys" / "boot.bin"))
    return false;
  const auto inspected = moderngekko::InspectGame(game_dir);
  return inspected && inspected.metadata->disc_id == kRequiredDiscId;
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
      const double frac = 0.05 + 0.90 * (static_cast<double>(i + 1) / static_cast<double>(total));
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
#endif
  const fs::path exe = fs::weakly_canonical(argv0, ec);
  return ec ? fs::current_path() : exe.parent_path();
}

std::string ModuleLibraryName()
{
#if defined(_WIN32)
  return "gGP7E01_recomp.dll";
#elif defined(__APPLE__)
  return "gGP7E01_recomp.dylib";
#else
  return "gGP7E01_recomp.so";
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

bool RunLoggedCommand(const std::string& cmd_line, const fs::path& work_dir,
                      const fs::path& log_file, bool append_log)
{
#if defined(_WIN32)
  std::wstring wcmd(cmd_line.begin(), cmd_line.end());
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
  const std::string full = "cd \"" + work_dir.string() + "\" && " + cmd_line + redir + "\"" +
                           log_file.string() + "\" 2>&1";
  return std::system(full.c_str()) == 0;
#endif
}

// Optional portable native static-recompilation during setup when Clang, CMake,
// Ninja, and the bundled recomp-sdk/ + dolrecomp are present. Never fails setup
// if dev tools are absent; the runner falls back seamlessly to JIT64.
void TryBuildStaticModule(const fs::path& exe_dir, const fs::path& data_dir,
                          const fs::path& game_dir, bool skip_recomp)
{
  if (skip_recomp)
    return;

  std::error_code ec;
  const std::string mod_name = ModuleLibraryName();
  const fs::path dest_dir = data_dir / "StaticRecompModules";
  const fs::path dest_mod = dest_dir / mod_name;
  if (fs::is_regular_file(dest_mod, ec))
    return;

#if defined(_WIN32)
  const fs::path dolrecomp_exe = exe_dir / "dolrecomp.exe";
#else
  const fs::path dolrecomp_exe = exe_dir / "dolrecomp";
#endif
  const fs::path sdk_dir = exe_dir / "recomp-sdk";
  const fs::path tpl_dir = sdk_dir / "module-template";
  const fs::path gx_dir = sdk_dir / "GXRuntime";
  const fs::path abi_dir = sdk_dir / "StaticRecomp";
  if (!fs::is_regular_file(dolrecomp_exe, ec) || !fs::is_directory(tpl_dir, ec) ||
      !fs::is_directory(gx_dir, ec) || !fs::is_directory(abi_dir, ec))
    return;

  const auto clang_exe = FindToolExecutable("clang");
  const auto cmake_exe = FindToolExecutable("cmake");
  const auto ninja_exe = FindToolExecutable("ninja");
  if (!clang_exe || !cmake_exe || !ninja_exe)
    return;

  const fs::path gen_root = data_dir / "Cache" / "recomp" / "gen";
  const fs::path build_dir = data_dir / "Cache" / "recomp" / "build";
  const fs::path log_file = data_dir / "Logs" / "static_recomp_build.log";
  fs::remove_all(gen_root, ec);
  fs::remove_all(build_dir, ec);
  fs::create_directories(gen_root, ec);
  fs::create_directories(build_dir, ec);
  fs::create_directories(dest_dir, ec);
  fs::create_directories(log_file.parent_path(), ec);

  const char* cur_path = std::getenv("PATH");
#if defined(_WIN32)
  const std::string new_path = clang_exe->parent_path().string() + ";" +
                               cmake_exe->parent_path().string() + ";" +
                               ninja_exe->parent_path().string() + ";" + exe_dir.string() +
                               (cur_path ? (std::string(";") + cur_path) : "");
  _putenv_s("PATH", new_path.c_str());
#else
  const std::string new_path = clang_exe->parent_path().string() + ":" +
                               cmake_exe->parent_path().string() + ":" +
                               ninja_exe->parent_path().string() + ":" + exe_dir.string() +
                               (cur_path ? (std::string(":") + cur_path) : "");
  setenv("PATH", new_path.c_str(), 1);
#endif

  EmitProgress(0.75, "Lifting Mario Party 7 DOL to C (DolRecomp)...");
  const std::string lift_cmd = "\"" + dolrecomp_exe.string() +
                               "\" --backend=c --cpu gekko --gamecube \"" +
                               (game_dir / "sys" / "main.dol").string() + "\" \"" +
                               gen_root.string() + "\"";
  if (!RunLoggedCommand(lift_cmd, exe_dir, log_file, false))
    return;
  fs::copy_file(game_dir / "sys" / "main.dol", gen_root / "generated" / "main.dol",
                fs::copy_options::overwrite_existing, ec);

  EmitProgress(0.82, "Compiling Mario Party 7 natively with Clang (-O2)...");
  const std::string cfg_cmd =
      "\"" + cmake_exe->string() + "\" -S \"" + tpl_dir.string() + "\" -B \"" +
      build_dir.string() + "\" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=\"" +
      clang_exe->generic_string() + "\" -DGAME_ID=GP7E01 -DGENERATED_DIR=\"" +
      (gen_root / "generated").generic_string() + "\" -DGXRUNTIME_DIR=\"" +
      gx_dir.generic_string() + "\" -DCHASSIS_ABI_DIR=\"" + abi_dir.generic_string() +
      "\" -DRECOMPCORE_MODULE_OPT_LEVEL=2";
  if (!RunLoggedCommand(cfg_cmd, exe_dir, log_file, true))
    return;

  const std::string build_cmd = "\"" + cmake_exe->string() + "\" --build \"" + build_dir.string() + "\"";
  if (!RunLoggedCommand(build_cmd, exe_dir, log_file, true))
    return;

  const fs::path built_mod = build_dir / mod_name;
  if (fs::is_regular_file(built_mod, ec))
  {
    fs::copy_file(built_mod, dest_mod, fs::copy_options::overwrite_existing, ec);
    if (!ec)
      EmitProgress(0.98, "Native static-recomp module ready");
  }
}

void PrintUsage()
{
  std::cerr << "usage: MP7RecompPrepare --data <recompdata-dir> [--game=<disc-or-folder>] [--force] [--skip-recomp]\n";
}
}  // namespace

int main(int argc, char** argv)
{
  const fs::path exe_dir = ExecutableDirectory(argv[0]);
  fs::path data_dir;
  fs::path source_path;
  bool force = false;
  bool skip_recomp = false;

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

  if (data_dir.empty())
  {
    std::cerr << "--data <dir> (or RECOMPLAUNCHER_DATA) is required\n";
    return 2;
  }

  std::error_code ec;
  EnsureDataDirectories(data_dir);

  // Clean up any partial extraction left behind by a previously cancelled run.
  const fs::path game_dir = data_dir / "Game";
  const fs::path staging_dir = data_dir / "Game.extracting";
  fs::remove_all(staging_dir, ec);
  ec.clear();

  // Re-runs after an update (keeps_copy=true) may omit --game. If the extracted
  // tree is already valid, refresh settings and finish immediately.
  if (!force && IsValidExtractedMp7(game_dir) && source_path.empty())
  {
    WriteGameSettings(data_dir, game_dir / "sys" / "main.dol");
    EnsureFourGameCubePorts(data_dir);
    EnsureDefaultControllerConfig(data_dir);
    TryBuildStaticModule(exe_dir, data_dir, game_dir, skip_recomp);
    EmitProgress(1.0, "Already set up");
    return 0;
  }

  if (source_path.empty())
  {
    EmitWrongInput("No Mario Party 7 (USA / GP7E01) disc image or extracted folder was provided.");
    return 1;
  }

  if (!fs::exists(source_path, ec))
  {
    EmitWrongInput("Selected game file or folder does not exist.");
    return 1;
  }

  // If the player re-ran setup with the same copy and Game/ is already valid.
  if (!force && IsValidExtractedMp7(game_dir))
  {
    WriteGameSettings(data_dir, game_dir / "sys" / "main.dol");
    EnsureFourGameCubePorts(data_dir);
    EnsureDefaultControllerConfig(data_dir);
    TryBuildStaticModule(exe_dir, data_dir, game_dir, skip_recomp);
    EmitProgress(1.0, "Already set up");
    return 0;
  }

  EmitProgress(0.01, "Opening " + source_path.filename().string());

  if (fs::is_directory(source_path, ec))
  {
    if (!IsValidExtractedMp7(source_path))
    {
      EmitWrongInput("Selected folder is not an extracted Mario Party 7 (USA / GP7E01) copy.");
      return 1;
    }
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
    if (disc_id != kRequiredDiscId)
    {
      EmitWrongInput("Expected Mario Party 7 USA (GP7E01), but this disc is " +
                     (disc_id.empty() ? std::string("unknown") : disc_id) + ".");
      return 1;
    }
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
                0.06 + 0.89 * (static_cast<double>(completed) / static_cast<double>(total));
            EmitProgress(frac, "Extracting " + rel_path);
          }
          return false;
        });
  }

  EmitProgress(0.96, "Verifying extracted files");
  if (!IsValidExtractedMp7(staging_dir))
  {
    fs::remove_all(staging_dir, ec);
    EmitWrongInput("Extracted files failed Mario Party 7 (GP7E01) validation.");
    return 1;
  }

  fs::remove_all(game_dir, ec);
  ec.clear();
  fs::rename(staging_dir, game_dir, ec);
  if (ec)
  {
    fs::remove_all(staging_dir, ec);
    std::cerr << "Could not finalize extracted game folder: " << ec.message() << '\n';
    return 1;
  }

  WriteGameSettings(data_dir, game_dir / "sys" / "main.dol");
  EnsureFourGameCubePorts(data_dir);
  EnsureDefaultControllerConfig(data_dir);
  TryBuildStaticModule(exe_dir, data_dir, game_dir, skip_recomp);
  EmitProgress(1.0, "Setup complete");
  return 0;
}
