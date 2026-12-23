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
inline constexpr std::size_t kMaxMetaSize = 16384;
inline constexpr std::uint32_t kMaxSections = 32;

inline constexpr std::uint32_t kSecCoreVersion = 1;
inline constexpr std::uint32_t kSecRamVersion = 1;
inline constexpr std::uint32_t kSecDevicesVersion = 1;
inline constexpr std::uint32_t kSecAramVersion = 1;
inline constexpr std::uint32_t kSecAudioVersion = 1;
inline constexpr std::uint32_t kSecHleVersion = 1;
inline constexpr std::uint32_t kSecVideoVersion = 1;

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
inline constexpr std::uint32_t kSecMeta = MakeTag('M', 'E', 'T', 'A');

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

struct Meta {
  std::string app_version;
  std::string picture_format;       // "4:3" or "16:9" (empty if absent)
  std::string internal_resolution;  // e.g. "1x", "2x", "3x", "auto" (empty if absent)
  std::string antialiasing;         // e.g. "none", "msaa2", "msaa4", "ssaa2" (empty if absent)
  std::string renderer;             // e.g. "Vulkan", "D3D12", "D3D11", "Null" (empty if absent)
  std::uint32_t ver_core = 1;
  std::uint32_t ver_ram = 1;
  std::uint32_t ver_devices = 1;
  std::uint32_t ver_aram = 1;
  std::uint32_t ver_audio = 1;
  std::uint32_t ver_hle = 1;
  std::uint32_t ver_video = 1;
};

struct SettingsDiff {
  struct Item {
    std::string saved;
    std::string current;
  };
  std::vector<Item> diffs;
  bool picture_format_differs = false;

  bool Any() const { return !diffs.empty(); }
};

// Serializes optional META section as UTF-8 key=value lines.
std::vector<std::uint8_t> EncodeMeta(const Meta &meta);

// Parses optional META section (unknown keys ignored; size capped at kMaxMetaSize).
bool DecodeMeta(const std::uint8_t *data, std::size_t size, Meta &out, std::string *error);

// Refuses any section version newer than this build supports.
bool CheckSectionVersions(const Meta &meta, std::string *error);

// Serializes header + sections into a complete .gp7state byte buffer.
bool EncodeFile(const Header &header, const std::vector<Section> &sections,
                std::vector<std::uint8_t> &out, std::string *error);

// Parses and validates magic, format version, lengths, section bounds, and
// full-payload hash. Does NOT check compatibility against `expected` yet.
bool DecodeFile(std::vector<std::uint8_t> raw, ParsedFile &out, std::string *error);

// Checks hard compatibility requirements (format version, platform, region,
// revision, video kind/ABI, audio mode). Module/overlay differences are allowed
// and reported via `build_differs`; picture format differences are handled via
// CompareSettings + confirmation.
bool CheckCompatibility(const Header &actual, const Header &expected, std::string *error,
                        bool *build_differs = nullptr);

// Compares recorded settings (picture format, internal resolution, antialiasing,
// renderer) between a state and the current session. Unrecorded fields and
// app_version never produce warnings.
SettingsDiff CompareSettings(const Header &actual_header, const Meta *actual_meta,
                             const Header &current_header, const Meta &current_meta);

// Formats a 1-2 line warning message naming what differs. When slot > 0, prompts
// to press F<slot> again; when slot <= 0 (CLI), notes that it is loading anyway.
std::string FormatSettingsWarning(const SettingsDiff &diff, int slot, const std::string &label);

// Tracks the "press the same slot again within 6 seconds" confirmation window.
class ConfirmTracker {
public:
  static constexpr std::int64_t kWindowMs = 6000;

  void Cancel();
  bool IsArmed() const { return m_active; }
  // Returns true if this matches the armed confirmation within kWindowMs (and disarms).
  // Otherwise arms for this slot/file/timestamp and returns false.
  bool CheckOrArm(int slot, const std::filesystem::path &path, std::uint64_t file_size,
                  std::int64_t file_mtime_ns, std::int64_t now_ms);

private:
  bool m_active = false;
  int m_slot = 0;
  std::filesystem::path m_path;
  std::uint64_t m_file_size = 0;
  std::int64_t m_file_mtime_ns = 0;
  std::int64_t m_armed_at_ms = 0;
};

// Reads file size and modification timestamp (ns) for change detection.
bool FileFingerprint(const std::filesystem::path &path, std::uint64_t &size,
                     std::int64_t &mtime_ns);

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
