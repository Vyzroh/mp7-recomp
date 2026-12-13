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
         "SIDevice3 = 6\n";
}

void EnsureDefaultControllerConfig(const fs::path& data_dir)
{
  const fs::path pad_ini = data_dir / "Config" / "GCPadNew.ini";
  std::error_code ec;
  if (fs::is_regular_file(pad_ini, ec))
    return;
  fs::create_directories(pad_ini.parent_path(), ec);

  std::vector<std::string> gamepads;
  if (SDL_Init(SDL_INIT_GAMEPAD | SDL_INIT_JOYSTICK))
  {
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
        continue;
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
             "Rumble/Motor = `Motor L` | `Motor R`\n";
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
         "[GCPad2]\n[GCPad3]\n[GCPad4]\n";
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
      << "FastDiscSpeed = True\n\n"
      << "[Video_Hacks]\n"
      << "EFBAccessEnable = True\n"
      << "EFBEmulateFormatChanges = True\n"
      << "ImmediateXFBEnable = True\n\n"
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

void PrintUsage()
{
  std::cerr << "usage: MP7RecompPrepare --data <recompdata-dir> [--game=<disc-or-folder>]\n";
}
}  // namespace

int main(int argc, char** argv)
{
  fs::path data_dir;
  fs::path source_path;
  bool force = false;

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
  EmitProgress(1.0, "Setup complete");
  return 0;
}
