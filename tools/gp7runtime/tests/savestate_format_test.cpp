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
  // Different 16:9 is NOT a hard refusal (handled by settings warning + runtime switch).
  {
    Header h = expected;
    h.widescreen_16_9 = true;
    bool build_differs = true;
    CHECK(CheckCompatibility(h, expected, &err, &build_differs));
    CHECK(!build_differs);
  }
  // Different module chunk count / hash / overlay stamp are allowed and flag build_differs.
  {
    Header h = expected;
    h.module_num_chunks = 999;
    bool build_differs = false;
    CHECK(CheckCompatibility(h, expected, &err, &build_differs));
    CHECK(build_differs);
  }
  {
    Header h = expected;
    h.module_chunk_hash ^= 1ull;
    bool build_differs = false;
    CHECK(CheckCompatibility(h, expected, &err, &build_differs));
    CHECK(build_differs);
  }
  {
    Header h = expected;
    h.overlay_stamp = "other-stamp";
    bool build_differs = false;
    CHECK(CheckCompatibility(h, expected, &err, &build_differs));
    CHECK(build_differs);
  }
  // Identical build leaves build_differs false.
  {
    bool build_differs = true;
    CHECK(CheckCompatibility(expected, expected, &err, &build_differs));
    CHECK(!build_differs);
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

void TestMetaAndSectionVersions() {
  Meta m;
  m.app_version = "0.3.8";
  m.picture_format = "16:9";
  m.internal_resolution = "3x";
  m.antialiasing = "msaa4";
  m.renderer = "D3D";  // normalized to D3D11
  const std::vector<std::uint8_t> encoded_meta = EncodeMeta(m);

  Meta decoded;
  std::string err;
  CHECK(DecodeMeta(encoded_meta.data(), encoded_meta.size(), decoded, &err));
  CHECK(decoded.app_version == "0.3.8");
  CHECK(decoded.picture_format == "16:9");
  CHECK(decoded.internal_resolution == "3x");
  CHECK(decoded.antialiasing == "msaa4");
  CHECK(decoded.renderer == "D3D11");
  CHECK(decoded.ver_core == 1 && decoded.ver_ram == 1 && decoded.ver_devices == 1 &&
        decoded.ver_aram == 1 && decoded.ver_audio == 1 && decoded.ver_hle == 1 &&
        decoded.ver_video == 1);
  CHECK(CheckSectionVersions(decoded, &err));

  // Unknown keys are ignored and absent version keys default to 1.
  {
    const std::string text =
        "app_version=0.4.0\r\nfuture_key=some_value\nrenderer=Vulkan\n\nanother_unknown=123\n";
    Meta parsed_meta;
    CHECK(DecodeMeta(reinterpret_cast<const std::uint8_t *>(text.data()), text.size(), parsed_meta,
                     &err));
    CHECK(parsed_meta.app_version == "0.4.0");
    CHECK(parsed_meta.renderer == "Vulkan");
    CHECK(parsed_meta.ver_core == 1 && parsed_meta.ver_video == 1);
    CHECK(CheckSectionVersions(parsed_meta, &err));
  }

  // Newer section version is refused with the exact user-facing message.
  {
    const std::string text = "app_version=0.9.0\nver_core=2\n";
    Meta parsed_meta;
    CHECK(DecodeMeta(reinterpret_cast<const std::uint8_t *>(text.data()), text.size(), parsed_meta,
                     &err));
    CHECK(parsed_meta.ver_core == 2);
    err.clear();
    CHECK(!CheckSectionVersions(parsed_meta, &err));
    CHECK(err == "made by a newer version of the game; update to load it");
  }
  {
    const std::string text = "ver_video=3\n";
    Meta parsed_meta;
    CHECK(DecodeMeta(reinterpret_cast<const std::uint8_t *>(text.data()), text.size(), parsed_meta,
                     &err));
    err.clear();
    CHECK(!CheckSectionVersions(parsed_meta, &err));
    CHECK(err == "made by a newer version of the game; update to load it");
  }

  // Corrupt or oversized META is refused.
  {
    const std::string bad_line = "no_equals_sign\n";
    Meta parsed_meta;
    CHECK(!DecodeMeta(reinterpret_cast<const std::uint8_t *>(bad_line.data()), bad_line.size(),
                      parsed_meta, &err));
  }
  {
    const std::string bad_ver = "ver_core=0\n";
    Meta parsed_meta;
    CHECK(!DecodeMeta(reinterpret_cast<const std::uint8_t *>(bad_ver.data()), bad_ver.size(),
                      parsed_meta, &err));
  }
  {
    const std::string bad_ver = "ver_ram=abc\n";
    Meta parsed_meta;
    CHECK(!DecodeMeta(reinterpret_cast<const std::uint8_t *>(bad_ver.data()), bad_ver.size(),
                      parsed_meta, &err));
  }
  {
    std::vector<std::uint8_t> huge(kMaxMetaSize + 1, static_cast<std::uint8_t>('a'));
    Meta parsed_meta;
    CHECK(!DecodeMeta(huge.data(), huge.size(), parsed_meta, &err));
  }

  // META round-trips inside .gp7state container alongside existing sections.
  {
    std::vector<Section> secs = SampleSections();
    secs.push_back({kSecMeta, encoded_meta});
    std::vector<std::uint8_t> file_bytes;
    CHECK(EncodeFile(SampleHeader(), secs, file_bytes, &err));
    ParsedFile parsed;
    CHECK(DecodeFile(std::move(file_bytes), parsed, &err));
    const SectionView *sec_meta = parsed.Find(kSecMeta);
    CHECK(sec_meta != nullptr);
    Meta m2;
    CHECK(DecodeMeta(sec_meta->data, sec_meta->size, m2, &err));
    CHECK(m2.renderer == "D3D11" && m2.internal_resolution == "3x");
  }
}

void TestSettingsCompareAndWarnings() {
  Header cur_hdr = SampleHeader();
  cur_hdr.widescreen_16_9 = true;
  Meta cur_meta;
  cur_meta.app_version = "0.3.8";
  cur_meta.picture_format = "16:9";
  cur_meta.internal_resolution = "1x";
  cur_meta.antialiasing = "none";
  cur_meta.renderer = "Vulkan";

  // 0.3.7 state (no META): same picture format -> no warning even with current 1x/none/Vulkan.
  {
    Header old_hdr = cur_hdr;
    const SettingsDiff d = CompareSettings(old_hdr, nullptr, cur_hdr, cur_meta);
    CHECK(!d.Any());
  }
  // 0.3.7 state (no META): different picture format -> warns only about 4:3 vs 16:9.
  {
    Header old_hdr = cur_hdr;
    old_hdr.widescreen_16_9 = false;
    const SettingsDiff d = CompareSettings(old_hdr, nullptr, cur_hdr, cur_meta);
    CHECK(d.Any() && d.picture_format_differs && d.diffs.size() == 1);
    const std::string msg = FormatSettingsWarning(d, 1, "slot 1");
    CHECK(msg.find("Slot 1 was saved in 4:3 (you're in 16:9).") != std::string::npos);
    CHECK(msg.find("Press F1 again to load it anyway.") != std::string::npos);
  }
  // Different app_version only -> no warning.
  {
    Meta saved_meta = cur_meta;
    saved_meta.app_version = "0.3.7";
    const SettingsDiff d = CompareSettings(cur_hdr, &saved_meta, cur_hdr, cur_meta);
    CHECK(!d.Any());
  }
  // D3D vs D3D11 normalization -> no warning.
  {
    Meta saved_meta = cur_meta;
    saved_meta.renderer = "D3D";
    Meta cur_d3d11 = cur_meta;
    cur_d3d11.renderer = "D3D11";
    const SettingsDiff d = CompareSettings(cur_hdr, &saved_meta, cur_hdr, cur_d3d11);
    CHECK(!d.Any());
  }
  // Resolution, AA, renderer differences -> warns and names all of them.
  {
    Meta saved_meta = cur_meta;
    saved_meta.internal_resolution = "3x";
    saved_meta.antialiasing = "msaa4";
    saved_meta.renderer = "D3D12";
    const SettingsDiff d = CompareSettings(cur_hdr, &saved_meta, cur_hdr, cur_meta);
    CHECK(d.Any() && !d.picture_format_differs && d.diffs.size() == 3);
    const std::string msg = FormatSettingsWarning(d, 2, "slot 2");
    CHECK(msg.find("3x") != std::string::npos && msg.find("4x MSAA") != std::string::npos &&
          msg.find("D3D12") != std::string::npos);
    CHECK(msg.find("Press F2 again") != std::string::npos);
    const std::string cli_msg = FormatSettingsWarning(d, 0, "state.gp7state");
    CHECK(cli_msg.find("loading anyway") != std::string::npos);
    CHECK(cli_msg.find("Press F") == std::string::npos);
  }
}

void TestConfirmTracker() {
  ConfirmTracker t;
  const std::filesystem::path p1 = "GP7E01.slot1.gp7state";
  const std::filesystem::path p2 = "GP7E01.slot2.gp7state";

  // First press arms, second press within 6s confirms and disarms.
  CHECK(!t.CheckOrArm(1, p1, 1000, 5000, 10000));
  CHECK(t.IsArmed());
  CHECK(t.CheckOrArm(1, p1, 1000, 5000, 16000));  // exactly 6000ms -> confirmed
  CHECK(!t.IsArmed());
  // Next press must arm again.
  CHECK(!t.CheckOrArm(1, p1, 1000, 5000, 16500));

  // Timeout (> 6000ms) cancels old arm and re-arms.
  CHECK(!t.CheckOrArm(1, p1, 1000, 5000, 22501));
  CHECK(t.CheckOrArm(1, p1, 1000, 5000, 25000));

  // Pressing another slot cancels the first slot.
  CHECK(!t.CheckOrArm(1, p1, 1000, 5000, 30000));
  CHECK(!t.CheckOrArm(2, p2, 2000, 6000, 31000));
  CHECK(!t.CheckOrArm(1, p1, 1000, 5000, 32000));

  // Explicit cancel (e.g. save) disarms.
  t.Cancel();
  CHECK(!t.IsArmed());
  CHECK(!t.CheckOrArm(1, p1, 1000, 5000, 33000));

  // Changed file size cancels confirmation.
  CHECK(!t.CheckOrArm(1, p1, 1001, 5000, 34000));
  // Changed file mtime cancels confirmation.
  CHECK(!t.CheckOrArm(1, p1, 1001, 5001, 35000));
  // Matching new fingerprint confirms.
  CHECK(t.CheckOrArm(1, p1, 1001, 5001, 36000));
}

} // namespace

int main() {
  TestRoundTripAndSections();
  TestCompatibilityRefusals();
  TestTruncationCorruptionAndOldDolphin();
  TestAtomicWriteAndSlotPath();
  TestMetaAndSectionVersions();
  TestSettingsCompareAndWarnings();
  TestConfirmTracker();
  if (g_failures != 0) {
    std::fprintf(stderr, "%d of %d checks FAILED\n", g_failures, g_checks);
    return 1;
  }
  std::printf("gp7-savestate-test: %d checks OK\n", g_checks);
  return 0;
}
