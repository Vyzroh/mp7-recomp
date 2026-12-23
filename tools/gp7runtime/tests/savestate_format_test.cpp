// Unit tests for the native save-state container format (savestate_format.{hpp,cpp}):
// round-trip, header checks (region, revision, 16:9, module/overlay stamps, video/audio,
// platform, format version), truncation, bit-flip corruption, old Dolphin state refusal,
// atomic file write, and slot naming.
#include "savestate_format.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool cond, const char *expr, int line) {
  ++g_checks;
  if (!cond) {
    ++g_failures;
    std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
  }
}

#define CHECK(x) Check((x), #x, __LINE__)

using namespace gp7::savestate;

Header SampleHeader() {
  Header h;
  h.format_version = kFormatVersion;
  h.platform_tag = CurrentPlatformTag();
  h.region_id = "GP7E01";
  h.revision = 1;
  h.widescreen_16_9 = false;
  h.video_kind = 2;
  h.audio_native = true;
  h.module_num_chunks = 512;
  h.module_chunk_hash = 0x1122334455667788ull;
  h.overlay_stamp = "overlays-v1-abc123";
  h.video_state_abi = 0xCAFEBABEu;
  return h;
}

std::vector<Section> SampleSections() {
  return {
      {kSecCore, {1, 2, 3, 4}},
      {kSecRam, {0xAA, 0xBB, 0xCC, 0xDD, 0xEE}},
      {kSecDevices, {9, 8, 7}},
  };
}

void TestRoundTripAndSections() {
  const Header expected = SampleHeader();
  std::vector<std::uint8_t> encoded;
  std::string err;
  CHECK(EncodeFile(expected, SampleSections(), encoded, &err));
  CHECK(encoded.size() > 32);

  ParsedFile parsed;
  CHECK(DecodeFile(encoded, parsed, &err));
  CHECK(CheckCompatibility(parsed.header, expected, &err));
  CHECK(parsed.sections.size() == 3);
  const SectionView *core = parsed.Find(kSecCore);
  const SectionView *ram = parsed.Find(kSecRam);
  const SectionView *devs = parsed.Find(kSecDevices);
  CHECK(core && core->size == 4 && core->data[0] == 1 && core->data[3] == 4);
  CHECK(ram && ram->size == 5 && ram->data[0] == 0xAA && ram->data[4] == 0xEE);
  CHECK(devs && devs->size == 3 && devs->data[2] == 7);
  CHECK(parsed.Find(kSecAram) == nullptr);
}

void TestCompatibilityRefusals() {
  const Header expected = SampleHeader();
  std::string err;

  // Wrong region.
  {
    Header h = expected;
    h.region_id = "GP7P01";
    err.clear();
    CHECK(!CheckCompatibility(h, expected, &err));
    CHECK(err.find("GP7P01") != std::string::npos);
  }
  // Wrong revision.
  {
    Header h = expected;
    h.revision = 0;
    err.clear();
    CHECK(!CheckCompatibility(h, expected, &err));
    CHECK(err.find("Rev 0") != std::string::npos);
  }
  // Wrong 16:9.
  {
    Header h = expected;
    h.widescreen_16_9 = true;
    err.clear();
    CHECK(!CheckCompatibility(h, expected, &err));
    CHECK(err.find("16:9") != std::string::npos);
  }
  // Wrong module chunk count / hash / overlay stamp.
  {
    Header h = expected;
    h.module_num_chunks = 999;
    CHECK(!CheckCompatibility(h, expected, &err));
  }
  {
    Header h = expected;
    h.module_chunk_hash ^= 1ull;
    CHECK(!CheckCompatibility(h, expected, &err));
  }
  {
    Header h = expected;
    h.overlay_stamp = "other-stamp";
    CHECK(!CheckCompatibility(h, expected, &err));
  }
  // Wrong platform tag.
  {
    Header h = expected;
    h.platform_tag ^= 0x01000000u;
    err.clear();
    CHECK(!CheckCompatibility(h, expected, &err));
    CHECK(err.find("platform") != std::string::npos || err.find("OS") != std::string::npos);
  }
  // Wrong video kind / ABI.
  {
    Header h = expected;
    h.video_kind = 1;
    CHECK(!CheckCompatibility(h, expected, &err));
  }
  {
    Header h = expected;
    h.video_state_abi ^= 1u;
    CHECK(!CheckCompatibility(h, expected, &err));
  }
  // Wrong audio mode.
  {
    Header h = expected;
    h.audio_native = false;
    CHECK(!CheckCompatibility(h, expected, &err));
  }
}

void TestTruncationCorruptionAndOldDolphin() {
  const Header expected = SampleHeader();
  std::vector<std::uint8_t> encoded;
  std::string err;
  CHECK(EncodeFile(expected, SampleSections(), encoded, &err));

  // Truncation at every byte offset must fail cleanly.
  for (std::size_t cut = 0; cut < encoded.size(); ++cut) {
    std::vector<std::uint8_t> trunc(encoded.begin(), encoded.begin() + static_cast<std::ptrdiff_t>(cut));
    ParsedFile parsed;
    CHECK(!DecodeFile(std::move(trunc), parsed, &err));
  }

  // Trailing byte must fail.
  {
    std::vector<std::uint8_t> extra = encoded;
    extra.push_back(0);
    ParsedFile parsed;
    CHECK(!DecodeFile(std::move(extra), parsed, &err));
  }

  // Bit flip in payload must fail checksum.
  {
    std::vector<std::uint8_t> bad = encoded;
    bad.back() ^= 0x01;
    ParsedFile parsed;
    err.clear();
    CHECK(!DecodeFile(std::move(bad), parsed, &err));
    CHECK(err.find("checksum") != std::string::npos || err.find("corrupt") != std::string::npos);
  }

  // Format version mismatch must fail.
  {
    std::vector<std::uint8_t> bad = encoded;
    bad[8] = 99;  // format_version low byte
    ParsedFile parsed;
    err.clear();
    CHECK(!DecodeFile(std::move(bad), parsed, &err));
    CHECK(err.find("version") != std::string::npos);
  }

  // Old Dolphin zstd state refused with a clear message.
  {
    std::vector<std::uint8_t> dolphin_zstd(64, 0);
    dolphin_zstd[0] = 0x28;
    dolphin_zstd[1] = 0xB5;
    dolphin_zstd[2] = 0x2F;
    dolphin_zstd[3] = 0xFD;
    ParsedFile parsed;
    err.clear();
    CHECK(!DecodeFile(std::move(dolphin_zstd), parsed, &err));
    CHECK(err.find("Dolphin") != std::string::npos);
  }

  // Old Dolphin game-ID header state refused.
  {
    std::vector<std::uint8_t> dolphin_id(64, 0);
    std::memcpy(dolphin_id.data(), "GP7E01", 6);
    ParsedFile parsed;
    err.clear();
    CHECK(!DecodeFile(std::move(dolphin_id), parsed, &err));
    CHECK(err.find("Dolphin") != std::string::npos);
  }
}

void TestAtomicWriteAndSlotPath() {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / "gp7_savestate_format_test";
  std::error_code ec;
  fs::remove_all(dir, ec);

  const fs::path slot1 = SlotPath(dir / "StateSaves", "GP7E01", 1);
  CHECK(slot1.filename() == "GP7E01.slot1.gp7state");
  CHECK(slot1.extension() == ".gp7state");

  // An old Dolphin state in the same folder stays untouched.
  fs::create_directories(dir / "StateSaves", ec);
  const fs::path old_dolphin = dir / "StateSaves" / "GP7E01.s01";
  std::string err;
  const std::vector<std::uint8_t> sentinel = {'D', 'O', 'L', 'P', 'H', 'I', 'N'};
  CHECK(WriteFileAtomic(old_dolphin, sentinel.data(), sentinel.size(), &err));

  std::vector<std::uint8_t> encoded;
  CHECK(EncodeFile(SampleHeader(), SampleSections(), encoded, &err));
  CHECK(WriteFileAtomic(slot1, encoded.data(), encoded.size(), &err));
  CHECK(!fs::exists(fs::path(slot1).concat(".tmp"), ec));

  std::vector<std::uint8_t> read_back;
  CHECK(ReadFileBytes(slot1, read_back, &err));
  CHECK(read_back == encoded);

  std::vector<std::uint8_t> old_back;
  CHECK(ReadFileBytes(old_dolphin, old_back, &err));
  CHECK(old_back == sentinel);

  fs::remove_all(dir, ec);
}

} // namespace

int main() {
  TestRoundTripAndSections();
  TestCompatibilityRefusals();
  TestTruncationCorruptionAndOldDolphin();
  TestAtomicWriteAndSlotPath();
  if (g_failures != 0) {
    std::fprintf(stderr, "%d of %d checks FAILED\n", g_failures, g_checks);
    return 1;
  }
  std::printf("gp7-savestate-test: %d checks OK\n", g_checks);
  return 0;
}
