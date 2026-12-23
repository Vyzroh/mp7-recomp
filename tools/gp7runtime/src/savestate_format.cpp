#include "savestate_format.hpp"

#include "gp7runtime/state_io.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <thread>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace gp7::savestate {
namespace {

bool CommitFile(std::FILE *file) {
#ifdef _WIN32
  return _commit(_fileno(file)) == 0;
#else
  return fsync(fileno(file)) == 0;
#endif
}

bool ReplaceFileAtomic(const std::filesystem::path &tmp, const std::filesystem::path &dst) {
  for (int attempt = 0; attempt < 10; ++attempt) {
#ifdef _WIN32
    if (MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
      return true;
#else
    std::error_code ec;
    std::filesystem::rename(tmp, dst, ec);
    if (!ec)
      return true;
#endif
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return false;
}

bool LooksLikeDolphinState(const std::uint8_t *data, std::size_t size) {
  if (size < 4)
    return false;
  // Dolphin states are typically zstd (0x28 0xB5 0x2F 0xFD), gzip/zlib (0x1F 0x8B / 0x78),
  // or start with Dolphin's 6-char game ID ("GP7E01", "GP7P01", "GP7J01").
  if (data[0] == 0x28 && data[1] == 0xB5 && data[2] == 0x2F && data[3] == 0xFD)
    return true;
  if (data[0] == 0x1F && data[1] == 0x8B)
    return true;
  if (size >= 6 && std::memcmp(data, "GP7", 3) == 0)
    return true;
  return false;
}

} // namespace

std::uint32_t CurrentPlatformTag() {
  std::uint32_t os = 0;
#if defined(_WIN32)
  os = 1;
#elif defined(__linux__)
  os = 2;
#elif defined(__APPLE__)
  os = 3;
#endif
  std::uint32_t arch = 0;
#if defined(_M_X64) || defined(__x86_64__)
  arch = 1;
#elif defined(_M_ARM64) || defined(__aarch64__)
  arch = 2;
#endif
  std::uint32_t compiler = 0;
#if defined(_MSC_VER) && !defined(__clang__)
  compiler = 1;
#elif defined(__clang__)
  compiler = 2;
#elif defined(__GNUC__)
  compiler = 3;
#endif
  const std::uint32_t ptr_bits = static_cast<std::uint32_t>(sizeof(void *) * 8u);
  return (os << 24) | (arch << 16) | (compiler << 8) | ptr_bits;
}

std::uint64_t HashBytes(const std::uint8_t *data, std::size_t size) {
  std::uint64_t h = 0xCBF29CE484222325ull;
  for (std::size_t i = 0; i < size; ++i) {
    h ^= data[i];
    h *= 0x100000001B3ull;
  }
  return h;
}

const SectionView *ParsedFile::Find(std::uint32_t tag) const {
  for (const SectionView &s : sections) {
    if (s.tag == tag)
      return &s;
  }
  return nullptr;
}

bool EncodeFile(const Header &header, const std::vector<Section> &sections,
                std::vector<std::uint8_t> &out, std::string *error) {
  if (header.region_id.empty() || header.region_id.size() > 8) {
    if (error)
      *error = "invalid region_id in save-state header";
    return false;
  }
  if (header.overlay_stamp.size() > kMaxOverlayStampLen) {
    if (error)
      *error = "overlay stamp too long for save-state header";
    return false;
  }
  if (sections.size() > kMaxSections) {
    if (error)
      *error = "too many sections in save state";
    return false;
  }

  StateWriter payload;
  payload.WriteU32(static_cast<std::uint32_t>(sections.size()));
  for (const Section &sec : sections) {
    payload.WriteU32(sec.tag);
    payload.WriteU32(static_cast<std::uint32_t>(sec.data.size()));
    payload.WriteBytes(sec.data.data(), sec.data.size());
  }
  const std::uint64_t payload_size = payload.Size();
  const std::uint64_t payload_hash = HashBytes(payload.Data().data(), payload.Size());

  StateWriter body;
  body.WriteU32(header.platform_tag);
  char region_buf[8]{};
  std::memcpy(region_buf, header.region_id.data(), header.region_id.size());
  body.WriteBytes(region_buf, sizeof(region_buf));
  body.WriteU8(header.revision);
  body.WriteBool(header.widescreen_16_9);
  body.WriteU8(header.video_kind);
  body.WriteBool(header.audio_native);
  body.WriteU32(header.module_num_chunks);
  body.WriteU64(header.module_chunk_hash);
  body.WriteString(header.overlay_stamp);
  body.WriteU32(header.video_state_abi);

  // Fixed prefix: 8 (magic) + 4 (version) + 4 (header_size) + 8 (payload_size) + 8 (payload_hash) = 32 bytes.
  const std::uint32_t header_size = static_cast<std::uint32_t>(32u + body.Size());
  if (header_size + payload_size > kMaxFileSize) {
    if (error)
      *error = "save state exceeds maximum file size";
    return false;
  }

  StateWriter file;
  file.Reserve(static_cast<std::size_t>(header_size + payload_size));
  file.WriteBytes(kMagic, sizeof(kMagic));
  file.WriteU32(header.format_version);
  file.WriteU32(header_size);
  file.WriteU64(payload_size);
  file.WriteU64(payload_hash);
  file.WriteBytes(body.Data().data(), body.Size());
  file.WriteBytes(payload.Data().data(), payload.Size());
  out = std::move(file.Data());
  return true;
}

bool DecodeFile(std::vector<std::uint8_t> raw, ParsedFile &out, std::string *error) {
  out = {};
  if (raw.size() < 32) {
    if (error)
      *error = LooksLikeDolphinState(raw.data(), raw.size())
                   ? "old Dolphin save state cannot be loaded in the native host"
                   : "save state file is truncated or too small";
    return false;
  }
  if (std::memcmp(raw.data(), kMagic, sizeof(kMagic)) != 0) {
    if (error)
      *error = LooksLikeDolphinState(raw.data(), raw.size())
                   ? "old Dolphin save state cannot be loaded in the native host"
                   : "not a valid MP7NativeHost save state";
    return false;
  }

  StateReader r(raw.data(), raw.size());
  r.Skip(8);
  std::uint32_t version = 0, header_size = 0;
  std::uint64_t payload_size = 0, payload_hash = 0;
  if (!r.ReadU32(version) || !r.ReadU32(header_size) || !r.ReadU64(payload_size) ||
      !r.ReadU64(payload_hash)) {
    if (error)
      *error = "save state header is truncated";
    return false;
  }
  if (version != kFormatVersion) {
    if (error)
      *error = "unsupported save state format version " + std::to_string(version) + " (expected " +
               std::to_string(kFormatVersion) + ")";
    return false;
  }
  if (header_size < 32 || header_size > raw.size()) {
    if (error)
      *error = "save state header size is out of bounds";
    return false;
  }
  if (payload_size > raw.size() - header_size || header_size + payload_size != raw.size()) {
    if (error)
      *error = "save state is truncated or has trailing data";
    return false;
  }

  StateReader hr(raw.data() + 32, header_size - 32);
  Header hdr{};
  hdr.format_version = version;
  char region_buf[8]{};
  if (!hr.ReadU32(hdr.platform_tag) || !hr.ReadBytes(region_buf, sizeof(region_buf)) ||
      !hr.ReadU8(hdr.revision) || !hr.ReadBool(hdr.widescreen_16_9) || !hr.ReadU8(hdr.video_kind) ||
      !hr.ReadBool(hdr.audio_native) || !hr.ReadU32(hdr.module_num_chunks) ||
      !hr.ReadU64(hdr.module_chunk_hash) || !hr.ReadString(hdr.overlay_stamp, kMaxOverlayStampLen) ||
      !hr.ReadU32(hdr.video_state_abi) || !hr.AtEnd()) {
    if (error)
      *error = "save state header is corrupt";
    return false;
  }
  std::size_t reg_len = 0;
  while (reg_len < sizeof(region_buf) && region_buf[reg_len] != '\0')
    ++reg_len;
  hdr.region_id.assign(region_buf, reg_len);

  const std::uint8_t *payload_ptr = raw.data() + header_size;
  const std::uint64_t actual_hash = HashBytes(payload_ptr, static_cast<std::size_t>(payload_size));
  if (actual_hash != payload_hash) {
    if (error)
      *error = "save state checksum mismatch (file is corrupt)";
    return false;
  }

  StateReader pr(payload_ptr, static_cast<std::size_t>(payload_size));
  std::uint32_t section_count = 0;
  if (!pr.ReadU32(section_count) || section_count > kMaxSections) {
    if (error)
      *error = "save state section table is corrupt";
    return false;
  }
  std::vector<SectionView> sections;
  sections.reserve(section_count);
  for (std::uint32_t i = 0; i < section_count; ++i) {
    std::uint32_t tag = 0, len = 0;
    if (!pr.ReadU32(tag) || !pr.ReadU32(len)) {
      if (error)
        *error = "save state section header is truncated";
      return false;
    }
    const std::uint8_t *slice = pr.Slice(len);
    if (!slice) {
      if (error)
        *error = "save state section data is truncated";
      return false;
    }
    sections.push_back({tag, slice, len});
  }
  if (!pr.AtEnd()) {
    if (error)
      *error = "save state payload has trailing bytes";
    return false;
  }

  out.header = std::move(hdr);
  out.raw = std::move(raw);
  // Re-point section views into `out.raw` (moving std::vector keeps the buffer,
  // but recomputing offsets is guaranteed even if small-buffer or debug iterators exist).
  const std::uint8_t *base = out.raw.data() + header_size;
  StateReader pr2(base, static_cast<std::size_t>(payload_size));
  pr2.Skip(4);
  out.sections.clear();
  out.sections.reserve(section_count);
  for (std::uint32_t i = 0; i < section_count; ++i) {
    std::uint32_t tag = 0, len = 0;
    pr2.ReadU32(tag);
    pr2.ReadU32(len);
    out.sections.push_back({tag, pr2.Slice(len), len});
  }
  return true;
}

bool CheckCompatibility(const Header &actual, const Header &expected, std::string *error) {
  if (actual.format_version != expected.format_version) {
    if (error)
      *error = "save state format version mismatch";
    return false;
  }
  if (actual.platform_tag != expected.platform_tag) {
    if (error)
      *error = "save state was created on a different OS, architecture, or compiler";
    return false;
  }
  if (actual.region_id != expected.region_id || actual.revision != expected.revision) {
    if (error)
      *error = "save state is for " + actual.region_id + " Rev " +
               std::to_string(actual.revision) + ", not " + expected.region_id + " Rev " +
               std::to_string(expected.revision);
    return false;
  }
  if (actual.widescreen_16_9 != expected.widescreen_16_9) {
    if (error)
      *error = std::string("save state is ") + (actual.widescreen_16_9 ? "16:9" : "4:3") +
               ", but the game is running in " + (expected.widescreen_16_9 ? "16:9" : "4:3");
    return false;
  }
  if (actual.module_num_chunks != expected.module_num_chunks ||
      actual.module_chunk_hash != expected.module_chunk_hash ||
      actual.overlay_stamp != expected.overlay_stamp) {
    if (error)
      *error = "save state does not match this native code build (module or overlays differ)";
    return false;
  }
  if (actual.video_kind != expected.video_kind || actual.video_state_abi != expected.video_state_abi) {
    if (error)
      *error = "save state video mode does not match the current renderer";
    return false;
  }
  if (actual.audio_native != expected.audio_native) {
    if (error)
      *error = "save state audio mode does not match";
    return false;
  }
  return true;
}

bool WriteFileAtomic(const std::filesystem::path &path, const std::uint8_t *data,
                     std::size_t size, std::string *error) {
  std::error_code ec;
  if (path.has_parent_path()) {
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
      if (error)
        *error = "cannot create save-state directory: " + ec.message();
      return false;
    }
  }
  std::filesystem::path tmp = path;
  tmp += ".tmp";

  bool ok = false;
  {
#ifdef _WIN32
    std::FILE *f = _wfopen(tmp.c_str(), L"wb");
#else
    std::FILE *f = std::fopen(tmp.c_str(), "wb");
#endif
    if (f) {
      ok = (size == 0 || std::fwrite(data, 1, size, f) == size) && std::fflush(f) == 0 &&
           CommitFile(f);
      ok = (std::fclose(f) == 0) && ok;
    }
  }
  if (!ok || !ReplaceFileAtomic(tmp, path)) {
    std::filesystem::remove(tmp, ec);
    if (error)
      *error = "could not write save state file";
    return false;
  }
  return true;
}

bool ReadFileBytes(const std::filesystem::path &path, std::vector<std::uint8_t> &out,
                   std::string *error) {
  out.clear();
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) {
    if (error)
      *error = "save state file not found";
    return false;
  }
  const std::uintmax_t sz = std::filesystem::file_size(path, ec);
  if (ec || sz > kMaxFileSize) {
    if (error)
      *error = "save state file is unreadable or too large";
    return false;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (error)
      *error = "cannot open save state file";
    return false;
  }
  out.resize(static_cast<std::size_t>(sz));
  if (sz > 0 && !in.read(reinterpret_cast<char *>(out.data()), static_cast<std::streamsize>(sz))) {
    out.clear();
    if (error)
      *error = "failed to read save state file";
    return false;
  }
  return true;
}

std::filesystem::path SlotPath(const std::filesystem::path &state_dir,
                               const std::string &region_id, int slot) {
  return state_dir / (region_id + ".slot" + std::to_string(slot) + ".gp7state");
}

} // namespace gp7::savestate
