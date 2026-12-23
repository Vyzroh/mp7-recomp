// Native save-state file container (.gp7state): header, platform/build stamps,
// section framing, full-payload hash, validation, and atomic file write.
// Pure C++ standard library so unit tests can exercise it without the runtime.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace gp7::savestate {

inline constexpr char kMagic[8] = {'G', 'P', '7', 'S', 'T', 'A', 'T', 'E'};
inline constexpr std::uint32_t kFormatVersion = 1;
inline constexpr std::uint64_t kMaxFileSize = 256ull * 1024ull * 1024ull;
inline constexpr std::size_t kMaxOverlayStampLen = 2048;
inline constexpr std::uint32_t kMaxSections = 32;

inline constexpr std::uint32_t MakeTag(char a, char b, char c, char d) {
  return static_cast<std::uint32_t>(static_cast<unsigned char>(a)) |
         (static_cast<std::uint32_t>(static_cast<unsigned char>(b)) << 8) |
         (static_cast<std::uint32_t>(static_cast<unsigned char>(c)) << 16) |
         (static_cast<std::uint32_t>(static_cast<unsigned char>(d)) << 24);
}

inline constexpr std::uint32_t kSecCore = MakeTag('C', 'O', 'R', 'E');
inline constexpr std::uint32_t kSecRam = MakeTag('M', 'R', 'A', 'M');
inline constexpr std::uint32_t kSecDevices = MakeTag('D', 'E', 'V', 'S');
inline constexpr std::uint32_t kSecAram = MakeTag('A', 'R', 'A', 'M');
inline constexpr std::uint32_t kSecAudio = MakeTag('A', 'U', 'D', 'I');
inline constexpr std::uint32_t kSecHle = MakeTag('H', 'L', 'E', ' ');
inline constexpr std::uint32_t kSecVideo = MakeTag('V', 'I', 'D', 'O');

// Encodes OS, architecture, compiler, and pointer size so states created on
// another system/compiler are refused cleanly instead of crashing.
std::uint32_t CurrentPlatformTag();

// 64-bit FNV-1a hash over raw bytes.
std::uint64_t HashBytes(const std::uint8_t *data, std::size_t size);

struct Header {
  std::uint32_t format_version = kFormatVersion;
  std::uint32_t platform_tag = CurrentPlatformTag();
  std::string region_id;         // e.g. "GP7E01" (max 8 bytes)
  std::uint8_t revision = 0;
  bool widescreen_16_9 = false;
  std::uint8_t video_kind = 0;   // 0 = video_null, 1 = gp7video Null, 2 = gp7video GPU
  bool audio_native = false;
  std::uint32_t module_num_chunks = 0;
  std::uint64_t module_chunk_hash = 0;
  std::string overlay_stamp;
  std::uint32_t video_state_abi = 0;
};

struct Section {
  std::uint32_t tag = 0;
  std::vector<std::uint8_t> data;
};

struct SectionView {
  std::uint32_t tag = 0;
  const std::uint8_t *data = nullptr;
  std::size_t size = 0;
};

struct ParsedFile {
  Header header;
  std::vector<std::uint8_t> raw;
  std::vector<SectionView> sections;

  const SectionView *Find(std::uint32_t tag) const;
};

// Serializes header + sections into a complete .gp7state byte buffer.
bool EncodeFile(const Header &header, const std::vector<Section> &sections,
                std::vector<std::uint8_t> &out, std::string *error);

// Parses and validates magic, format version, lengths, section bounds, and
// full-payload hash. Does NOT check compatibility against `expected` yet.
bool DecodeFile(std::vector<std::uint8_t> raw, ParsedFile &out, std::string *error);

// Checks that `actual` matches `expected` (platform, region, revision, 16:9,
// native-code stamps, video mode, audio mode).
bool CheckCompatibility(const Header &actual, const Header &expected, std::string *error);

// Writes bytes to `<path>.tmp`, flushes/fsyncs, and atomically renames to `<path>`.
bool WriteFileAtomic(const std::filesystem::path &path, const std::uint8_t *data,
                     std::size_t size, std::string *error);

// Reads a file up to `kMaxFileSize` into `out`.
bool ReadFileBytes(const std::filesystem::path &path, std::vector<std::uint8_t> &out,
                   std::string *error);

// Slot filename inside `<state_dir>` (e.g. `GP7E01.slot1.gp7state`).
// Uses `.gp7state` so old Dolphin `.s01`/`.sav` states are never touched.
std::filesystem::path SlotPath(const std::filesystem::path &state_dir,
                               const std::string &region_id, int slot);

} // namespace gp7::savestate
