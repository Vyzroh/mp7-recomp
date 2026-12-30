// Unit tests for tools/gp7runtime/src/save_paths.cpp (path resolution, copy-only
// migration, invalid-size skip, raw-card hint, atomic SRAM write-back, and backup
// rotation). Uses temporary directories and injectable known-folder paths; never
// touches the real Documents or LocalAppData. Run by tests/test_save_paths.py.

#include "save_paths.hpp"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace {

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const char *what, int line) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAIL line %d: %s\n", line, what);
  }
}
#define CHECK(x) Check((x), #x, __LINE__)

std::vector<std::uint8_t> MakeGci(const char gamecode[4], std::uint16_t blocks,
                                  std::uint8_t fill, std::size_t size_override = 0) {
  const std::size_t total = size_override ? size_override : (64 + static_cast<std::size_t>(blocks) * 8192);
  std::vector<std::uint8_t> data(total, fill);
  if (total >= 6) {
    std::memcpy(data.data(), gamecode, 4);
    data[4] = '0';
    data[5] = '1';
  }
  if (total >= 0x3A) {
    data[0x38] = static_cast<std::uint8_t>((blocks >> 8) & 0xFF);
    data[0x39] = static_cast<std::uint8_t>(blocks & 0xFF);
  }
  return data;
}

void WriteBytes(const fs::path &path, const std::vector<std::uint8_t> &bytes) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

std::vector<std::uint8_t> ReadBytes(const fs::path &path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::string ReadText(const fs::path &path) {
  std::ifstream in(path);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

struct TempDir {
  fs::path path;
  explicit TempDir(const std::string &tag) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    path = fs::temp_directory_path() / ("gp7_save_paths_test_" + tag + "_" + std::to_string(stamp));
    std::error_code ec;
    fs::remove_all(path, ec);
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

} // namespace

int main() {
  TempDir tmp("all");

  // 1. ResolveSaveRoot rules.
  {
    const fs::path docs = tmp.path / "FakeDocs";
    const fs::path user = tmp.path / "FakeUser";
    const fs::path explicit_dir = tmp.path / "ExplicitSave";
    const gp7::SavePathEnv env{docs, tmp.path / "FakeLocal"};

    // --save-dir overrides everything (interactive and non-interactive).
    const auto r1 = gp7::ResolveSaveRoot({explicit_dir, user, true}, env);
    CHECK(r1.root == explicit_dir && r1.reason == "--save-dir");
    const auto r2 = gp7::ResolveSaveRoot({explicit_dir, user, false}, env);
    CHECK(r2.root == explicit_dir && r2.reason == "--save-dir");

    // --user-dir takes precedence over Documents (truly portable saves on all OSes).
    const auto r3 = gp7::ResolveSaveRoot({{}, user, true}, env);
    CHECK(r3.root == user);
    CHECK(r3.reason.find("portable") != std::string::npos);

    // Without --save-dir or --user-dir, interactive runs fall back to Documents\My Games\Mario Party 7 Recompiled.
    const auto r3_docs = gp7::ResolveSaveRoot({{}, {}, true}, env);
    CHECK(r3_docs.root == docs / "My Games" / "Mario Party 7 Recompiled");
    CHECK(r3_docs.reason.find("Documents") != std::string::npos);

    // Without Documents or --user-dir, the data folder (XDG on Linux) is used.
    const gp7::SavePathEnv data_only{fs::path{}, tmp.path / "FakeLocal", tmp.path / "FakeData"};
    const auto r7 = gp7::ResolveSaveRoot({{}, {}, true}, data_only);
    CHECK(r7.root == tmp.path / "FakeData" / "Mario Party 7 Recompiled");

    // Non-interactive (automation) uses --user-dir and never Documents.
    const auto r5 = gp7::ResolveSaveRoot({{}, user, false}, env);
    CHECK(r5.root == user && r5.reason.find("non-interactive") != std::string::npos);

    // Non-interactive with no --user-dir returns empty root.
    const auto r6 = gp7::ResolveSaveRoot({{}, {}, false}, env);
    CHECK(r6.root.empty());

    // Interactive with no --user-dir and no Documents returns empty root.
    const gp7::SavePathEnv no_docs{fs::path{}, tmp.path / "FakeLocal"};
    const auto r4 = gp7::ResolveSaveRoot({{}, {}, true}, no_docs);
    CHECK(r4.root.empty());
  }

  // 2. GCI validation.
  {
    const fs::path dir = tmp.path / "validate";
    const fs::path ok = dir / "01-GP7E-MARIPA7.gci";
    const fs::path bad_size = dir / "01-GP7E-TRUNC.gci";
    const fs::path zero_blocks = dir / "01-GP7E-ZERO.gci";
    const fs::path other_game = dir / "01-GALE-SSBM.gci";

    WriteBytes(ok, MakeGci("GP7E", 6, 0xA5));
    WriteBytes(bad_size, MakeGci("GP7E", 6, 0xA5, 64 + 6 * 8192 - 10));
    WriteBytes(zero_blocks, MakeGci("GP7E", 0, 0xA5, 64));
    WriteBytes(other_game, MakeGci("GALE", 2, 0x11));

    CHECK(gp7::IsValidMp7Gci(ok));
    std::string reason;
    CHECK(!gp7::IsValidMp7Gci(bad_size, &reason) && !reason.empty());
    CHECK(!gp7::IsValidMp7Gci(zero_blocks, &reason));
    CHECK(!gp7::IsValidMp7Gci(other_game));
  }

  // 3. Migration: newest-source choice, copy-only (byte-for-byte source unchanged),
  //    invalid-size skip, SRAM.raw copied from winning root, migrated-from.txt written.
  {
    const fs::path case_dir = tmp.path / "migrate_newest";
    const fs::path save_root = case_dir / "Docs" / "My Games" / "Mario Party 7 Recompiled";
    const fs::path user_dir = case_dir / "PortableUser";
    const fs::path local_app = case_dir / "LocalAppData";
    const fs::path exe_dir = case_dir / "ExeDir";
    const gp7::SavePathEnv env{case_dir / "Docs", local_app};

    const auto old_gci = MakeGci("GP7E", 6, 0x11);
    const auto new_gci = MakeGci("GP7E", 6, 0x22);
    const auto bad_gci = MakeGci("GP7E", 6, 0x33, 64 + 100);
    std::vector<std::uint8_t> old_sram(68, 0xAA);
    std::vector<std::uint8_t> new_sram(68, 0xBB);

    const fs::path user_gci_path = user_dir / "GC" / "USA" / "Card A" / "01-GP7E-MARIPA7.gci";
    const fs::path user_sram_path = user_dir / "GC" / "SRAM.raw";
    WriteBytes(user_gci_path, old_gci);
    WriteBytes(user_sram_path, old_sram);

    const fs::path local_gci_path = local_app / "MP7Recomp" / "GC" / "USA" / "Card A" / "01-GP7E-MARIPA7.gci";
    const fs::path local_bad_path = local_app / "MP7Recomp" / "GC" / "USA" / "Card A" / "01-GP7E-BAD.gci";
    const fs::path local_sram_path = local_app / "MP7Recomp" / "GC" / "SRAM.raw";
    WriteBytes(local_gci_path, new_gci);
    WriteBytes(local_bad_path, bad_gci);
    WriteBytes(local_sram_path, new_sram);

    // Make LocalAppData's save newer than user_dir's save.
    const auto now = fs::file_time_type::clock::now();
    fs::last_write_time(user_gci_path, now - std::chrono::hours(2));
    fs::last_write_time(local_gci_path, now - std::chrono::minutes(5));

    const auto res = gp7::MigrateSavesIfNeeded(save_root, user_dir, exe_dir, env);
    CHECK(res.migrated);
    CHECK(res.source_root == local_app / "MP7Recomp");

    // Destination got the newer valid save and its SRAM, not the invalid GCI.
    const fs::path dst_gci = save_root / "GC" / "USA" / "Card A" / "01-GP7E-MARIPA7.gci";
    const fs::path dst_bad = save_root / "GC" / "USA" / "Card A" / "01-GP7E-BAD.gci";
    const fs::path dst_sram = save_root / "GC" / "SRAM.raw";
    CHECK(fs::is_regular_file(dst_gci) && ReadBytes(dst_gci) == new_gci);
    CHECK(!fs::exists(dst_bad));
    CHECK(fs::is_regular_file(dst_sram) && ReadBytes(dst_sram) == new_sram);

    // Invalid GCI was logged.
    bool saw_skip_log = false;
    for (const std::string &line : res.logs)
      if (line.find("skipping invalid save") != std::string::npos)
        saw_skip_log = true;
    CHECK(saw_skip_log);

    // migrated-from.txt exists and names source + files.
    const fs::path marker = save_root / "GC" / "migrated-from.txt";
    CHECK(fs::is_regular_file(marker));
    const std::string marker_text = ReadText(marker);
    CHECK(marker_text.find("MP7Recomp") != std::string::npos);
    CHECK(marker_text.find("01-GP7E-MARIPA7.gci") != std::string::npos);
    CHECK(marker_text.find("SRAM.raw") != std::string::npos);

    // Copy-only: every source file still exists and is unchanged byte-for-byte.
    CHECK(ReadBytes(user_gci_path) == old_gci);
    CHECK(ReadBytes(user_sram_path) == old_sram);
    CHECK(ReadBytes(local_gci_path) == new_gci);
    CHECK(ReadBytes(local_bad_path) == bad_gci);
    CHECK(ReadBytes(local_sram_path) == new_sram);
  }

  // 4. No migration when destination already has a valid GP7E save.
  {
    const fs::path case_dir = tmp.path / "no_overwrite";
    const fs::path save_root = case_dir / "Dest";
    const fs::path user_dir = case_dir / "Source";
    const gp7::SavePathEnv env{case_dir / "Docs", case_dir / "Local"};

    const auto dest_gci = MakeGci("GP7E", 6, 0x55);
    const auto src_gci = MakeGci("GP7E", 6, 0x66);
    WriteBytes(save_root / "GC" / "USA" / "Card A" / "01-GP7E-MARIPA7.gci", dest_gci);
    WriteBytes(user_dir / "GC" / "USA" / "Card A" / "01-GP7E-MARIPA7.gci", src_gci);

    const auto res = gp7::MigrateSavesIfNeeded(save_root, user_dir, case_dir / "Exe", env);
    CHECK(!res.migrated);
    CHECK(ReadBytes(save_root / "GC" / "USA" / "Card A" / "01-GP7E-MARIPA7.gci") == dest_gci);
    CHECK(!fs::exists(save_root / "GC" / "migrated-from.txt"));
  }

  // 5. Launcher case: save_root == user_dir migrates from LocalAppData\MP7Recomp into {data}.
  {
    const fs::path case_dir = tmp.path / "launcher_migrate";
    const fs::path data_dir = case_dir / "LauncherData";
    const fs::path local_app = case_dir / "LocalAppData";
    const gp7::SavePathEnv env{case_dir / "Docs", local_app};

    const auto local_gci = MakeGci("GP7E", 6, 0x77);
    WriteBytes(local_app / "MP7Recomp" / "GC" / "USA" / "Card A" / "01-GP7E-MARIPA7.gci", local_gci);

    const auto res = gp7::MigrateSavesIfNeeded(data_dir, data_dir, case_dir / "Exe", env);
    CHECK(res.migrated);
    CHECK(ReadBytes(data_dir / "GC" / "USA" / "Card A" / "01-GP7E-MARIPA7.gci") == local_gci);
    CHECK(ReadBytes(local_app / "MP7Recomp" / "GC" / "USA" / "Card A" / "01-GP7E-MARIPA7.gci") == local_gci);
  }

  // 6. Raw memory card hint when no .gci exists.
  {
    const fs::path case_dir = tmp.path / "raw_hint";
    const fs::path save_root = case_dir / "Dest";
    const fs::path user_dir = case_dir / "OldUser";
    const gp7::SavePathEnv env{case_dir / "Docs", case_dir / "Local"};

    const fs::path raw_card = user_dir / "GC" / "MemoryCardA.USA.raw";
    WriteBytes(raw_card, std::vector<std::uint8_t>(1024, 0xEE));

    const auto res = gp7::MigrateSavesIfNeeded(save_root, user_dir, case_dir / "Exe", env);
    CHECK(!res.migrated);
    CHECK(res.raw_card_hints.size() == 1 && res.raw_card_hints[0] == raw_card);
    bool saw_hint = false;
    for (const std::string &line : res.logs)
      if (line.find("MemoryCardA.USA.raw") != std::string::npos)
        saw_hint = true;
    CHECK(saw_hint);
    CHECK(fs::is_regular_file(raw_card));
  }

  // 7. Atomic SRAM write-back preserves 4-byte prefix + 64-byte settings.
  {
    const fs::path root = tmp.path / "sram_write";
    const std::array<std::uint8_t, 4> prefix = {0x12, 0x34, 0x56, 0x78};
    std::array<std::uint8_t, 64> sram{};
    for (std::size_t i = 0; i < sram.size(); ++i)
      sram[i] = static_cast<std::uint8_t>(i + 1);

    CHECK(gp7::WriteSramAtomic(root, prefix, sram));
    const fs::path sram_file = root / "GC" / "SRAM.raw";
    const auto got = ReadBytes(sram_file);
    CHECK(got.size() == 68);
    CHECK(std::memcmp(got.data(), prefix.data(), 4) == 0);
    CHECK(std::memcmp(got.data() + 4, sram.data(), 64) == 0);
    CHECK(!fs::exists(root / "GC" / "SRAM.raw.tmp"));
  }

  // 8. Backup before write and rotation (keep newest 10, delete older only inside GC/Backups).
  {
    const fs::path root = tmp.path / "backups";
    // Empty save root creates no backup.
    CHECK(!gp7::BackupSaves(root, 10, "20261220-000000"));
    CHECK(!fs::exists(root / "GC" / "Backups"));

    const auto save_bytes = MakeGci("GP7E", 6, 0x99);
    const std::vector<std::uint8_t> sram_bytes(68, 0x42);
    WriteBytes(root / "GC" / "USA" / "Card A" / "01-GP7E-MARIPA7.gci", save_bytes);
    WriteBytes(root / "GC" / "SRAM.raw", sram_bytes);

    for (int i = 1; i <= 12; ++i) {
      char stamp[32];
      std::snprintf(stamp, sizeof(stamp), "20261220-0000%02d", i);
      CHECK(gp7::BackupSaves(root, 10, stamp));
    }

    const fs::path backups_dir = root / "GC" / "Backups";
    int count = 0;
    for (const auto &entry : fs::directory_iterator(backups_dir))
      if (entry.is_directory())
        ++count;
    CHECK(count == 10);
    CHECK(!fs::exists(backups_dir / "20261220-000001"));
    CHECK(!fs::exists(backups_dir / "20261220-000002"));
    CHECK(fs::is_directory(backups_dir / "20261220-000003"));
    CHECK(fs::is_directory(backups_dir / "20261220-000012"));
    CHECK(ReadBytes(backups_dir / "20261220-000012" / "01-GP7E-MARIPA7.gci") == save_bytes);
    CHECK(ReadBytes(backups_dir / "20261220-000012" / "SRAM.raw") == sram_bytes);
    // Original saves untouched.
    CHECK(ReadBytes(root / "GC" / "USA" / "Card A" / "01-GP7E-MARIPA7.gci") == save_bytes);
    CHECK(ReadBytes(root / "GC" / "SRAM.raw") == sram_bytes);
  }

  // 9. Backup rotation ignores user folders and sorts numeric -N suffixes properly.
  {
    const fs::path root = tmp.path / "backups_rotation";
    const auto save_bytes = MakeGci("GP7E", 6, 0x33);
    WriteBytes(root / "GC" / "USA" / "Card A" / "01-GP7E-MARIPA7.gci", save_bytes);

    const fs::path backups_dir = root / "GC" / "Backups";
    const fs::path keep_user = backups_dir / "00-keep";
    const fs::path keep_manual = backups_dir / "2025-manual";
    const fs::path keep_bad_suffix = backups_dir / "20261220-000012-keep";
    const fs::path keep_non_ascii = backups_dir / fs::path(L"\u0431\u044D\u043A\u0430\u043F-\u00E9");
    fs::create_directories(keep_user);
    fs::create_directories(keep_manual);
    fs::create_directories(keep_bad_suffix);
    fs::create_directories(keep_non_ascii);
    WriteBytes(keep_user / "note.txt", {'o', 'k'});

    // Create 20261220-000012, -2, -3, ..., -10 first without pruning.
    for (int i = 1; i <= 10; ++i)
      CHECK(gp7::BackupSaves(root, 20, "20261220-000012"));
    // Now rotate to 2: numeric sort keeps -11 and -10 (not -9/-2).
    CHECK(gp7::BackupSaves(root, 2, "20261220-000012"));

    CHECK(fs::is_directory(keep_user));
    CHECK(fs::is_regular_file(keep_user / "note.txt"));
    CHECK(fs::is_directory(keep_manual));
    CHECK(fs::is_directory(keep_bad_suffix));
    CHECK(fs::is_directory(keep_non_ascii));
    CHECK(fs::is_directory(backups_dir / "20261220-000012-11"));
    CHECK(fs::is_directory(backups_dir / "20261220-000012-10"));
    CHECK(!fs::exists(backups_dir / "20261220-000012"));
    CHECK(!fs::exists(backups_dir / "20261220-000012-2"));
    CHECK(!fs::exists(backups_dir / "20261220-000012-9"));
  }

  // 10. Failed backup (copied == 0) removes empty folder and does not rotate existing backups.
  {
    const fs::path root = tmp.path / "backups_copy_fail";
    const fs::path backups_dir = root / "GC" / "Backups";
    const fs::path existing = backups_dir / "20261220-000001";
    const fs::path sram_path = root / "GC" / "SRAM.raw";
    WriteBytes(existing / "SRAM.raw", std::vector<std::uint8_t>(68, 0x11));
    WriteBytes(sram_path, std::vector<std::uint8_t>(68, 0x22));

#ifdef _WIN32
    HANDLE locked = CreateFileW(sram_path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(locked != INVALID_HANDLE_VALUE);
    const bool ok = gp7::BackupSaves(root, 1, "20261220-000002");
    if (locked != INVALID_HANDLE_VALUE)
      CloseHandle(locked);
    CHECK(!ok);
    CHECK(!fs::exists(backups_dir / "20261220-000002"));
    CHECK(fs::is_directory(existing));
    CHECK(fs::is_regular_file(existing / "SRAM.raw"));
#endif
  }

  // 11. Non-ASCII (accented + Cyrillic) save root: PathToUtf8, resolve, migrate, SRAM, backup.
  {
    const fs::path case_dir = tmp.path / fs::path(L"Jos\u00E9_\u0416_saves");
    const fs::path docs = case_dir / fs::path(L"\u0414\u043E\u043A\u00E9");
    const fs::path user_dir = case_dir / fs::path(L"User_\u0416\u00E9");
    const fs::path local_app = case_dir / fs::path(L"Local_\u00E9\u0416");
    const gp7::SavePathEnv env{docs, local_app};

    const auto resolved = gp7::ResolveSaveRoot({{}, {}, true}, env);
    const fs::path save_root = resolved.root;
    const std::string utf8_root = gp7::PathToUtf8(save_root);
    CHECK(!utf8_root.empty());
    CHECK(utf8_root.find("\xC3\xA9") != std::string::npos); // UTF-8 'é'
    CHECK(utf8_root.find("\xD0\x96") != std::string::npos); // UTF-8 'Ж'

    const auto save_bytes = MakeGci("GP7E", 6, 0xAB);
    const std::vector<std::uint8_t> old_sram(68, 0xCD);
    const fs::path src_gci = user_dir / "GC" / "USA" / "Card A" / fs::path(L"01-GP7E-\u00E9\u0416.gci");
    WriteBytes(src_gci, save_bytes);
    WriteBytes(user_dir / "GC" / "SRAM.raw", old_sram);

    const auto mig = gp7::MigrateSavesIfNeeded(save_root, user_dir, case_dir / "Exe", env);
    CHECK(mig.migrated);
    const fs::path dst_gci = save_root / "GC" / "USA" / "Card A" / fs::path(L"01-GP7E-\u00E9\u0416.gci");
    CHECK(fs::is_regular_file(dst_gci) && ReadBytes(dst_gci) == save_bytes);
    CHECK(fs::is_regular_file(save_root / "GC" / "migrated-from.txt"));

    const std::array<std::uint8_t, 4> prefix = {1, 2, 3, 4};
    std::array<std::uint8_t, 64> sram{};
    sram.fill(0x5A);
    CHECK(gp7::WriteSramAtomic(save_root, prefix, sram));
    CHECK(ReadBytes(save_root / "GC" / "SRAM.raw").size() == 68);

    CHECK(gp7::BackupSaves(save_root, 10, "20261220-120000"));
    CHECK(fs::is_regular_file(save_root / "GC" / "Backups" / "20261220-120000" / fs::path(L"01-GP7E-\u00E9\u0416.gci")));
    CHECK(fs::is_regular_file(save_root / "GC" / "Backups" / "20261220-120000" / "SRAM.raw"));
  }

  // 12. Regions: every region's saves, SRAM and backups are apart from the others'.
  {
    const gp7::SaveRegion usa;
    const gp7::SaveRegion eur{"EUR", "GP7P"};
    const gp7::SaveRegion jap{"JAP", "GP7J"};
    CHECK(usa.Usa() && usa.SramName() == "SRAM.raw" && usa.BackupsFolder() == "Backups");
    CHECK(eur.SramName() == "SRAM.EUR.raw" && jap.SramName() == "SRAM.JAP.raw");

    const fs::path root = tmp.path / "regions" / "Dest";
    const fs::path user = tmp.path / "regions" / "User";
    const gp7::SavePathEnv env{tmp.path / "regions" / "Docs", tmp.path / "regions" / "Local"};
    const auto usa_gci = MakeGci("GP7E", 6, 0x01);
    const auto eur_gci = MakeGci("GP7P", 6, 0x02);
    const std::vector<std::uint8_t> usa_sram(68, 0x11);
    const std::vector<std::uint8_t> eur_sram(68, 0x22);
    const fs::path usa_source = user / "GC" / "USA" / "Card A" / "a.gci";
    const fs::path eur_source = user / "GC" / "EUR" / "Card A" / "a.gci";
    WriteBytes(usa_source, usa_gci);
    WriteBytes(user / "GC" / "SRAM.raw", usa_sram);
    CHECK(gp7::IsValidMp7Gci(usa_source) && !gp7::IsValidMp7Gci(usa_source, nullptr, eur));

    // Only a USA save around: nothing for the others, and nothing written.
    CHECK(!gp7::MigrateSavesIfNeeded(root, user, tmp.path / "none", env, eur).migrated);
    CHECK(!gp7::MigrateSavesIfNeeded(root, user, tmp.path / "none", env, jap).migrated);
    CHECK(!gp7::BackupSaves(user, 10, "20261222-000000", eur));
    CHECK(!fs::exists(root / "GC" / "USA") && !fs::exists(root / "GC" / "SRAM.raw"));
    CHECK(!fs::exists(user / "GC" / "Backups"));
    // A USA save in the European folder isn't a European one.
    WriteBytes(user / "GC" / "EUR" / "Card A" / "b.gci", usa_gci);
    CHECK(!gp7::MigrateSavesIfNeeded(root, user, tmp.path / "none", env, eur).migrated);

    WriteBytes(eur_source, eur_gci);
    WriteBytes(user / "GC" / "SRAM.EUR.raw", eur_sram);
    CHECK(gp7::MigrateSavesIfNeeded(root, user, tmp.path / "none", env, eur).migrated);
    CHECK(ReadBytes(root / "GC" / "EUR" / "Card A" / "a.gci") == eur_gci);
    CHECK(!fs::exists(root / "GC" / "EUR" / "Card A" / "b.gci"));
    CHECK(ReadBytes(root / "GC" / "SRAM.EUR.raw") == eur_sram);
    CHECK(fs::is_regular_file(root / "GC" / "migrated-from.EUR.txt"));
    CHECK(!fs::exists(root / "GC" / "USA") && !fs::exists(root / "GC" / "SRAM.raw") &&
          !fs::exists(root / "GC" / "migrated-from.txt"));

    // The USA import still works next to them.
    CHECK(gp7::MigrateSavesIfNeeded(root, user, tmp.path / "none", env).migrated);
    CHECK(ReadBytes(root / "GC" / "USA" / "Card A" / "a.gci") == usa_gci);
    CHECK(ReadBytes(root / "GC" / "SRAM.raw") == usa_sram);

    // European settings and backups leave the USA ones alone, also when rotating.
    std::array<std::uint8_t, 64> sram{};
    sram.fill(0x33);
    CHECK(gp7::WriteSramAtomic(root, {}, sram, eur));
    CHECK(ReadBytes(root / "GC" / "SRAM.EUR.raw").back() == 0x33);
    CHECK(ReadBytes(root / "GC" / "SRAM.raw") == usa_sram);
    const fs::path backups = root / "GC" / "Backups";
    CHECK(gp7::BackupSaves(root, 1, "20261222-000001"));
    CHECK(gp7::BackupSaves(root, 1, "20261222-000002", eur));
    CHECK(gp7::BackupSaves(root, 1, "20261222-000003", eur));
    CHECK(ReadBytes(backups / "20261222-000001" / "a.gci") == usa_gci);
    CHECK(!fs::exists(backups / "EUR" / "20261222-000002"));
    CHECK(ReadBytes(backups / "EUR" / "20261222-000003" / "a.gci") == eur_gci);
    CHECK(gp7::BackupSaves(root, 1, "20261222-000004"));
    CHECK(!fs::exists(backups / "20261222-000001"));
    CHECK(fs::is_directory(backups / "EUR" / "20261222-000003"));
  }

  // 13. Portable migration from Documents/My Games/Mario Party 7 Recompiled into user_dir.
  {
    const fs::path case_dir = tmp.path / "portable_docs_migrate";
    const fs::path docs = case_dir / "Docs";
    const fs::path docs_root = docs / "My Games" / "Mario Party 7 Recompiled";
    const fs::path user_dir = case_dir / "PortableUser";
    const gp7::SavePathEnv env{docs, case_dir / "Local"};

    const auto docs_gci = MakeGci("GP7E", 6, 0x88);
    const std::vector<std::uint8_t> docs_sram(68, 0x77);
    const fs::path docs_gci_path = docs_root / "GC" / "USA" / "Card A" / "01-GP7E-MARIPA7.gci";
    const fs::path docs_sram_path = docs_root / "GC" / "SRAM.raw";
    WriteBytes(docs_gci_path, docs_gci);
    WriteBytes(docs_sram_path, docs_sram);

    // Portable user_dir with empty GC/ copies from Documents without modifying or deleting originals.
    const auto mig = gp7::MigrateSavesIfNeeded(user_dir, user_dir, case_dir / "Exe", env);
    CHECK(mig.migrated);
    CHECK(mig.source_root == docs_root);
    CHECK(ReadBytes(user_dir / "GC" / "USA" / "Card A" / "01-GP7E-MARIPA7.gci") == docs_gci);
    CHECK(ReadBytes(user_dir / "GC" / "SRAM.raw") == docs_sram);
    CHECK(ReadBytes(docs_gci_path) == docs_gci);
    CHECK(ReadBytes(docs_sram_path) == docs_sram);

    // Once user_dir has a valid save, migration does not overwrite it.
    const auto newer_user_gci = MakeGci("GP7E", 6, 0x99);
    WriteBytes(user_dir / "GC" / "USA" / "Card A" / "01-GP7E-MARIPA7.gci", newer_user_gci);
    const auto mig2 = gp7::MigrateSavesIfNeeded(user_dir, user_dir, case_dir / "Exe", env);
    CHECK(!mig2.migrated);
    CHECK(ReadBytes(user_dir / "GC" / "USA" / "Card A" / "01-GP7E-MARIPA7.gci") == newer_user_gci);
    CHECK(ReadBytes(docs_gci_path) == docs_gci);
  }

  if (g_failed) {
    std::printf("save_paths_test: %d of %d checks FAILED\n", g_failed, g_checks);
    return 1;
  }
  std::printf("save_paths_test: %d checks OK\n", g_checks);
  return 0;
}
