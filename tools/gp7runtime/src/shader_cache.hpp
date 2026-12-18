#pragma once
// The renderer's shader caches in <user>/Cache (see gp7video::GetShaderCacheInfo):
//  - a shader seed: GPU-independent pipeline lists (GP7E01.uidcache, GP7E01.uberuidcache) from a
//    coverage run, merged into the user's lists so the renderer compiles those pipelines before
//    the game starts instead of at their first draw;
//  - a stamp (Cache/Shaders/gp7-shaders.txt) with the backend, shader host config, GPU and driver
//    the driver-specific files were made for, one line per backend;
//  - stale files: when the host config of a backend changes, its old files are deleted.
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

#include "gp7video/video_core.hpp"

namespace gp7 {

// The seed folder: --shader-seed, else <exe dir>/ShaderSeed. Empty if there is none.
std::filesystem::path FindShaderSeed(const std::filesystem::path &flag, const std::filesystem::path &exe_dir);

// The seed the renderer merges before it starts (MakeGp7Video); empty: none.
void SetShaderSeed(const std::filesystem::path &seed_dir);
const std::filesystem::path &ShaderSeed();

struct SeedMerge {
  std::size_t added = 0, uber_added = 0;  // records new to the user's lists
  std::size_t total = 0, uber_total = 0;  // records in the user's lists afterwards
};
// Adds the seed's records missing from <user>/Cache/<game>.uidcache and .uberuidcache (a missing
// or unreadable user list is replaced by the seed's). Lists of another format version are left.
SeedMerge MergeShaderSeed(const std::filesystem::path &seed_dir, const std::filesystem::path &user_dir,
                          const std::string &game_id = "GP7E01");

struct StampCheck {
  bool first = false;    // no earlier line for this backend
  bool changed = false;  // host config, device/driver or UID version differs from the line
  std::string before;    // the earlier line
  std::size_t removed_files = 0;
  std::uintmax_t removed_bytes = 0;
};
// After the renderer started: compares with the stamp, deletes this API's cache files whose host
// config is neither the current one nor one another backend of the same API (D3D11/D3D12) last
// used, and writes the stamp. Prints one "[shaders]" line.
StampCheck UpdateShaderStamp(const std::filesystem::path &user_dir, const gp7video::ShaderCacheInfo &info);

} // namespace gp7
