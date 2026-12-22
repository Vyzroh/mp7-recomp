// Recompiles the overlays (REL files) on the player's PC, for MP7RecompPrepare.
//
// Writes the same C code as tools/build_overlays.py --all, without Python. The
// patches of the 16:9 code come from config/overlay_patches.txt instead of the
// Gecko code itself. tests/test_prepare_overlays.py compares the two.

#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace mp7
{
// Runs DolRecomp: input file, output folder, linked address. False: it failed.
using RecompileFn = std::function<bool(const std::filesystem::path&, const std::filesystem::path&,
                                       std::uint32_t)>;
using ProgressFn = std::function<void(std::size_t done, std::size_t total)>;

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

// ABI versions that the library has to match.
std::string OverlayAbiTag();

// Writes generated/, real_mode/ and patched/ into work_dir, which must be empty,
// and returns the C files to compile. Throws std::runtime_error if the game files
// aren't the supported version or something else is wrong.
std::vector<std::filesystem::path>
GenerateOverlayCode(const std::filesystem::path& game_dir, const std::filesystem::path& patch_table,
                    const std::filesystem::path& work_dir, std::size_t workers,
                    const RecompileFn& recompile, const ProgressFn& progress);

// Loads the library once and checks its description. Returns the problem, or an
// empty string.
std::string CheckOverlayLibrary(const std::filesystem::path& library,
                                const std::filesystem::path& game_dir);
}  // namespace mp7
