// Recompiles the overlays (REL files) on the player's PC, for MP7RecompPrepare.
//
// Builds one small index library (metadata for all RELs, plus real-mode code
// and patched main.dol code) and one pack library per REL (the REL's compiled
// functions, section table and, if it has one, its 16:9 patched version).
// Mirrors tools/build_overlays.py; tests/test_prepare_overlays.py compares them.

#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace mp7
{
// Runs DolRecomp: input file, output folder, linked address. False: it failed.
using RecompileFn = std::function<bool(const std::filesystem::path&, const std::filesystem::path&,
                                       std::uint32_t)>;
using ProgressFn = std::function<void(std::size_t done, std::size_t total)>;

enum class RelKind
{
  Menu,
  Board,
  Minigame,
};

struct RelInfo
{
  std::filesystem::path path;
  std::string name;        // canonical filename, e.g. "m701DLL.rel"
  std::string stem_lower;  // lowercase stem, e.g. "m701dll"
  RelKind kind = RelKind::Menu;
  std::uint32_t base = 0;
  std::uint32_t text_size = 0;
  std::uint32_t num_chunks = 0;
  bool has_patched = false;
  std::uint32_t patched_text_size = 0;
};

RelKind ClassifyRel(std::string_view rel_name);
std::string LowerStem(std::string_view rel_name);

// Calls job(0) to job(count - 1) on several threads. Stops early and returns
// false when one of them returns false.
bool ParallelFor(std::size_t count, std::size_t workers,
                 const std::function<bool(std::size_t)>& job);

std::string Sha1OfFile(const std::filesystem::path& path);
// Without its carriage returns: the Windows release's text files have CRLF, the others' LF,
// and the stamps made from this must be equal for netplay between them.
std::string Sha1OfTextFile(const std::filesystem::path& path);

// Changes when main.dol or any overlay changes.
std::string Sha1OfGameCode(const std::filesystem::path& game_dir);

// Total bytes of executable (.text) sections in main.dol.
std::uint64_t DolCodeBytes(const std::filesystem::path& main_dol);

// ABI versions that the library has to match.
std::string OverlayAbiTag();

// Reads all .rel headers and patch metadata without running DolRecomp.
std::vector<RelInfo> InspectOverlays(const std::filesystem::path& game_dir,
                                     const std::filesystem::path& patch_table,
                                     std::uint32_t chunk_instructions = 1024);

// Writes the index library's C code (metadata for all RELs, plus real-mode code
// and patched main.dol / insert hooks) into work_dir and returns the C files to
// compile. Does not run DolRecomp on any of the 129 RELs.
std::vector<std::filesystem::path>
GenerateOverlayIndexCode(const std::filesystem::path& game_dir,
                         const std::filesystem::path& patch_table,
                         const std::filesystem::path& work_dir, std::size_t workers,
                         const RecompileFn& recompile, const ProgressFn& progress,
                         std::uint32_t chunk_instructions = 1024);

// Writes one REL's pack C code (and its 16:9 patched version if it has one) into
// work_dir and returns the C files to compile.
std::vector<std::filesystem::path>
GenerateOverlayPackCode(const std::filesystem::path& game_dir,
                        const std::filesystem::path& patch_table, std::string_view rel_name,
                        const std::filesystem::path& work_dir, const RecompileFn& recompile,
                        std::uint32_t chunk_instructions = 1024);

// Legacy test helper: writes index + every REL's pack into work_dir (used by
// MP7RecompPrepare --write-overlay-code and tests/test_prepare_overlays.py).
std::vector<std::filesystem::path>
GenerateOverlayCode(const std::filesystem::path& game_dir, const std::filesystem::path& patch_table,
                    const std::filesystem::path& work_dir, std::size_t workers,
                    const RecompileFn& recompile, const ProgressFn& progress,
                    std::uint32_t chunk_instructions = 1024);

// Loads the index library once and checks its description. Returns the problem,
// or an empty string.
std::string CheckOverlayLibrary(const std::filesystem::path& library,
                                const std::filesystem::path& game_dir);

// Loads a pack library once and checks its description. Returns the problem, or
// an empty string.
std::string CheckOverlayPack(const std::filesystem::path& library,
                             const std::filesystem::path& game_dir, std::string_view rel_name,
                             bool expect_patched);
}  // namespace mp7
