#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace gp7 {

// Injectable known-folder paths so unit tests never touch the real Documents or LocalAppData.
// std::nullopt queries the OS; an empty path simulates an unavailable known folder.
struct SavePathEnv {
  std::optional<std::filesystem::path> documents_dir;
  std::optional<std::filesystem::path> local_app_data_dir;
};

struct SaveRootQuery {
  std::filesystem::path save_dir_flag;  // --save-dir <folder> (contains GC/)
  std::filesystem::path user_dir;       // --user-dir <folder>
  bool interactive = false;             // --window and no automation/test/check flags
};

struct SaveRootResult {
  std::filesystem::path root;  // folder that contains GC/ (empty if no card)
  std::string reason;          // for "[native] saves: <folder> (<reason>)"
};

// Converts a filesystem path to UTF-8 without using the Windows ANSI code page
// (never throws for characters outside ACP).
std::string PathToUtf8(const std::filesystem::path &path);

// Queries the OS Documents folder (SHGetKnownFolderPath(FOLDERID_Documents) on Windows,
// $HOME/Documents on POSIX). Empty if unavailable.
std::filesystem::path SystemDocumentsDir();

// Queries %LOCALAPPDATA% (SHGetKnownFolderPath(FOLDERID_LocalAppData) on Windows).
std::filesystem::path SystemLocalAppDataDir();

// Resolves which folder holds GC/ (USA/Card A, SRAM.raw, Backups, Netplay):
//   1. --save-dir <folder> overrides everything (used by RecompLauncher: --save-dir {data}).
//   2. Interactive runs use <Documents>/My Games/Mario Party 7 Recompiled.
//   3. Non-interactive/automation runs use --user-dir (never touching Documents).
// Call this from UI code (e.g. settings_ui.cpp) with interactive=true to display the
// active save folder.
SaveRootResult ResolveSaveRoot(const SaveRootQuery &query, const SavePathEnv &env = {});

// Validates a Mario Party 7 (USA, GP7E) .gci file:
//   - .gci extension (case-insensitive)
//   - size >= 64, header[0..3] == "GP7E"
//   - big-endian u16 block count at offset 0x38 > 0
//   - file size == 64 + blocks * 8192
bool IsValidMp7Gci(const std::filesystem::path &path, std::string *reason = nullptr);

struct MigrationResult {
  bool migrated = false;
  std::filesystem::path source_root;
  std::vector<std::string> copied_files;  // relative to GC/
  std::vector<std::filesystem::path> raw_card_hints;
  std::vector<std::string> logs;
};

// Copy-only migration into `save_root` when `save_root/GC/USA/Card A` has no valid GP7E .gci.
// Searches candidate roots in order:
//   1. user_dir
//   2. <LocalAppData>/MP7Recomp
//   3. exe_dir / "user"
// Picks the candidate whose newest valid GP7E .gci has the latest modification time (ties
// keep the earlier candidate), copies its valid GP7E .gci files plus GC/SRAM.raw (if present),
// writes GC/migrated-from.txt, and never modifies, renames, or deletes any source file.
MigrationResult MigrateSavesIfNeeded(const std::filesystem::path &save_root,
                                     const std::filesystem::path &user_dir,
                                     const std::filesystem::path &exe_dir,
                                     const SavePathEnv &env = {});

// Writes the 68-byte GC/SRAM.raw (4-byte prefix + 64-byte settings) atomically via tmp + rename.
bool WriteSramAtomic(const std::filesystem::path &save_root,
                     const std::array<std::uint8_t, 4> &prefix,
                     const std::array<std::uint8_t, 64> &sram);

// Copies current GC/USA/Card A/*.gci and GC/SRAM.raw into GC/Backups/<YYYYMMDD-HHMMSS>/
// (skipped if neither exists). Keeps at most `max_backups` newest backup folders inside
// GC/Backups and deletes older ones. `stamp_override` is for deterministic tests.
bool BackupSaves(const std::filesystem::path &save_root,
                 int max_backups = 10,
                 const std::string &stamp_override = {});

} // namespace gp7
