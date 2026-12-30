#include "save_paths.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <limits>
#include <thread>

#ifdef _WIN32
#include <io.h>
#include <shlobj.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace gp7 {
namespace {

namespace fs = std::filesystem;

constexpr std::uint64_t kGciHeaderSize = 64;
constexpr std::uint64_t kGciBlockSize = 8192;

bool HasGciExtension(const fs::path &path) {
  std::string ext = PathToUtf8(path.extension());
  for (char &c : ext)
    if (c >= 'A' && c <= 'Z')
      c = static_cast<char>(c - 'A' + 'a');
  return ext == ".gci";
}

bool NameMentionsCode(const fs::path &path, const std::string &game_code) {
  std::string name = PathToUtf8(path.filename());
  for (char &c : name)
    if (c >= 'a' && c <= 'z')
      c = static_cast<char>(c - 'a' + 'A');
  return name.find(game_code) != std::string::npos;
}

struct BackupStamp {
  std::string base;
  std::uint64_t suffix = 0;
};

bool IsAsciiDigit(char c) { return c >= '0' && c <= '9'; }

std::optional<BackupStamp> ParseBackupStamp(const std::string &name) {
  if (name.size() < 15)
    return std::nullopt;
  for (int i = 0; i < 8; ++i)
    if (!IsAsciiDigit(name[i]))
      return std::nullopt;
  if (name[8] != '-')
    return std::nullopt;
  for (int i = 9; i < 15; ++i)
    if (!IsAsciiDigit(name[i]))
      return std::nullopt;
  BackupStamp stamp;
  stamp.base = name.substr(0, 15);
  if (name.size() == 15)
    return stamp;
  if (name[15] != '-' || name.size() == 16)
    return std::nullopt;
  std::uint64_t n = 0;
  for (std::size_t i = 16; i < name.size(); ++i) {
    if (!IsAsciiDigit(name[i]))
      return std::nullopt;
    const std::uint64_t digit = static_cast<std::uint64_t>(name[i] - '0');
    if (n > (std::numeric_limits<std::uint64_t>::max() - digit) / 10)
      return std::nullopt;
    n = n * 10 + digit;
  }
  stamp.suffix = n;
  return stamp;
}

bool SamePath(const fs::path &a, const fs::path &b) {
  if (a.empty() || b.empty())
    return false;
  std::error_code ec;
  if (fs::exists(a, ec) && fs::exists(b, ec)) {
    const bool eq = fs::equivalent(a, b, ec);
    if (!ec)
      return eq;
  }
  const fs::path ca = fs::weakly_canonical(a, ec);
  if (ec)
    return a == b;
  const fs::path cb = fs::weakly_canonical(b, ec);
  if (ec)
    return a == b;
  return ca == cb;
}

std::string FormatTimestamp(const char *fmt) {
  const std::time_t now = std::time(nullptr);
  std::tm local{};
#ifdef _WIN32
  localtime_s(&local, &now);
#else
  localtime_r(&now, &local);
#endif
  char buf[64];
  std::strftime(buf, sizeof(buf), fmt, &local);
  return buf;
}

bool CommitFile(std::FILE *file) {
#ifdef _WIN32
  return _commit(_fileno(file)) == 0;
#else
  return fsync(fileno(file)) == 0;
#endif
}

bool ReplaceFileAtomic(const fs::path &tmp, const fs::path &dst) {
  for (int attempt = 0; attempt < 10; ++attempt) {
#ifdef _WIN32
    if (MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
      return true;
#else
    std::error_code ec;
    fs::rename(tmp, dst, ec);
    if (!ec)
      return true;
#endif
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return false;
}

enum class GciCheck {
  ValidMp7,
  InvalidMp7,
  NotMp7,
};

GciCheck InspectGci(const fs::path &path, std::string *reason, const SaveRegion &region) {
  if (!HasGciExtension(path))
    return GciCheck::NotMp7;
  std::error_code ec;
  if (!fs::is_regular_file(path, ec))
    return GciCheck::NotMp7;
  const std::uint64_t size = fs::file_size(path, ec);
  if (ec) {
    if (NameMentionsCode(path, region.game_code)) {
      if (reason)
        *reason = "could not read file size";
      return GciCheck::InvalidMp7;
    }
    return GciCheck::NotMp7;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (NameMentionsCode(path, region.game_code)) {
      if (reason)
        *reason = "could not open file";
      return GciCheck::InvalidMp7;
    }
    return GciCheck::NotMp7;
  }
  std::array<std::uint8_t, kGciHeaderSize> header{};
  const std::streamsize want = static_cast<std::streamsize>(std::min<std::uint64_t>(size, kGciHeaderSize));
  in.read(reinterpret_cast<char *>(header.data()), want);
  const std::streamsize got = in.gcount();

  const bool header_code = got >= 4 && std::memcmp(header.data(), region.game_code.data(), 4) == 0;
  if (!header_code) {
    if (got < 4 && NameMentionsCode(path, region.game_code)) {
      if (reason)
        *reason = "file smaller than 64-byte GCI header (" + std::to_string(size) + " bytes)";
      return GciCheck::InvalidMp7;
    }
    return GciCheck::NotMp7;
  }

  if (size < kGciHeaderSize || got < static_cast<std::streamsize>(kGciHeaderSize)) {
    if (reason)
      *reason = "file smaller than 64-byte GCI header (" + std::to_string(size) + " bytes)";
    return GciCheck::InvalidMp7;
  }

  const std::uint16_t blocks =
      static_cast<std::uint16_t>((static_cast<std::uint16_t>(header[0x38]) << 8) | header[0x39]);
  if (blocks == 0) {
    if (reason)
      *reason = "header block count is 0";
    return GciCheck::InvalidMp7;
  }
  const std::uint64_t expected = kGciHeaderSize + static_cast<std::uint64_t>(blocks) * kGciBlockSize;
  if (size != expected) {
    if (reason)
      *reason = "size " + std::to_string(size) + " != expected " + std::to_string(expected) +
                " (64 + " + std::to_string(blocks) + "*8192)";
    return GciCheck::InvalidMp7;
  }
  return GciCheck::ValidMp7;
}

#ifndef _WIN32
fs::path HomeDir() {
  const char *home = std::getenv("HOME");
  return home && *home ? fs::path(home) : fs::path();
}

// $XDG_DATA_HOME (an absolute path only, as the XDG specification says), else ~/.local/share.
fs::path XdgDataDir() {
  if (const char *xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg == '/')
    return fs::path(xdg);
  const fs::path home = HomeDir();
  return home.empty() ? fs::path() : home / ".local" / "share";
}

// XDG_DOCUMENTS_DIR="$HOME/..." from user-dirs.dirs, which names localised folders.
fs::path XdgDocumentsDir(const fs::path &home) {
  if (const char *env = std::getenv("XDG_DOCUMENTS_DIR"); env && *env == '/')
    return fs::path(env);
  const char *config = std::getenv("XDG_CONFIG_HOME");
  std::ifstream in((config && *config == '/' ? fs::path(config) : home / ".config") / "user-dirs.dirs");
  const std::string key = "XDG_DOCUMENTS_DIR=\"";
  for (std::string line; std::getline(in, line);) {
    if (line.compare(0, key.size(), key) != 0)
      continue;
    const std::size_t end = line.rfind('"');
    if (end == std::string::npos || end < key.size())
      continue;
    std::string value = line.substr(key.size(), end - key.size());
    if (value.compare(0, 5, "$HOME") == 0)
      return home / fs::path(value.substr(5)).relative_path();
    if (!value.empty() && value[0] == '/')
      return fs::path(value);
  }
  return {};
}
#endif

bool HasAnyValidMp7Gci(const fs::path &card_dir, const SaveRegion &region) {
  std::error_code ec;
  if (!fs::is_directory(card_dir, ec))
    return false;
  for (auto it = fs::directory_iterator(card_dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
    if (InspectGci(it->path(), nullptr, region) == GciCheck::ValidMp7)
      return true;
  }
  return false;
}

} // namespace

std::string PathToUtf8(const fs::path &path) {
#ifdef _WIN32
  const std::wstring &w = path.native();
  if (w.empty())
    return {};
  const int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                         nullptr, 0, nullptr, nullptr);
  if (needed <= 0)
    return {};
  std::string out(static_cast<std::size_t>(needed), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                      out.data(), needed, nullptr, nullptr);
  return out;
#else
  const std::u8string u8 = path.u8string();
  return std::string(reinterpret_cast<const char *>(u8.data()), u8.size());
#endif
}

fs::path SystemDocumentsDir() {
#ifdef _WIN32
  PWSTR wide = nullptr;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &wide)) && wide) {
    fs::path result(wide);
    CoTaskMemFree(wide);
    return result;
  }
  if (wide)
    CoTaskMemFree(wide);
  return {};
#else
  const fs::path home = HomeDir();
  if (home.empty())
    return {};
  fs::path docs = XdgDocumentsDir(home);
  if (docs.empty())
    docs = home / "Documents";
  // "$HOME/" in user-dirs.dirs means that the folder is turned off.
  std::error_code ec;
  if (!fs::is_directory(docs, ec) || fs::equivalent(docs, home, ec))
    return {};
  return docs;
#endif
}

fs::path SystemLocalAppDataDir() {
#ifdef _WIN32
  PWSTR wide = nullptr;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &wide)) && wide) {
    fs::path result(wide);
    CoTaskMemFree(wide);
    return result;
  }
  if (wide)
    CoTaskMemFree(wide);
  if (const char *env = std::getenv("LOCALAPPDATA"); env && *env)
    return fs::path(env);
  return {};
#else
  return XdgDataDir();
#endif
}

SaveRootResult ResolveSaveRoot(const SaveRootQuery &query, const SavePathEnv &env) {
  if (!query.save_dir_flag.empty())
    return {query.save_dir_flag, "--save-dir"};
  if (!query.user_dir.empty())
    return {query.user_dir, query.interactive ? "user-dir (portable)" : "user-dir (non-interactive)"};
  if (query.interactive) {
    const fs::path docs = env.documents_dir.has_value() ? *env.documents_dir : SystemDocumentsDir();
    if (!docs.empty())
      return {docs / "My Games" / "Mario Party 7 Recompiled", "Documents (fallback)"};
#ifdef _WIN32
    const fs::path data = env.data_dir.value_or(fs::path());
#else
    const fs::path data = env.data_dir.has_value() ? *env.data_dir
                          : env.documents_dir.has_value() ? fs::path()
                                                          : XdgDataDir();
#endif
    if (!data.empty())
      return {data / "Mario Party 7 Recompiled", "data folder (no Documents folder)"};
    return {{}, "none (Documents unavailable)"};
  }
  return {{}, "none (no --user-dir)"};
}

bool IsValidMp7Gci(const fs::path &path, std::string *reason, const SaveRegion &region) {
  return InspectGci(path, reason, region) == GciCheck::ValidMp7;
}

MigrationResult MigrateSavesIfNeeded(const fs::path &save_root,
                                     const fs::path &user_dir,
                                     const fs::path &exe_dir,
                                     const SavePathEnv &env,
                                     const SaveRegion &region) {
  MigrationResult result;
  if (save_root.empty())
    return result;

  const auto log = [&](const std::string &line) {
    result.logs.push_back(line);
    std::fprintf(stderr, "%s\n", line.c_str());
  };

  const fs::path dest_gc = save_root / "GC";
  const fs::path dest_card = dest_gc / region.folder / "Card A";
  if (HasAnyValidMp7Gci(dest_card, region))
    return result;

  const fs::path docs_dir =
      env.documents_dir.has_value() ? *env.documents_dir : SystemDocumentsDir();
  const fs::path local_app_data =
      env.local_app_data_dir.has_value() ? *env.local_app_data_dir : SystemLocalAppDataDir();

  std::vector<fs::path> raw_candidates;
  if (!user_dir.empty())
    raw_candidates.push_back(user_dir);
  if (!docs_dir.empty())
    raw_candidates.push_back(docs_dir / "My Games" / "Mario Party 7 Recompiled");
  if (!local_app_data.empty())
    raw_candidates.push_back(local_app_data / "MP7Recomp");
  if (!exe_dir.empty())
    raw_candidates.push_back(exe_dir / "user");

  std::vector<fs::path> candidates;
  for (const fs::path &cand : raw_candidates) {
    if (cand.empty() || SamePath(cand, save_root))
      continue;
    bool duplicate = false;
    for (const fs::path &existing : candidates) {
      if (SamePath(cand, existing)) {
        duplicate = true;
        break;
      }
    }
    if (!duplicate)
      candidates.push_back(cand);
  }

  struct FoundSource {
    fs::path root;
    std::vector<fs::path> valid_gcis;
    fs::file_time_type newest_time = fs::file_time_type::min();
  };

  std::optional<FoundSource> best;
  std::error_code ec;

  for (const fs::path &cand : candidates) {
    const fs::path cand_gc = cand / "GC";
    const fs::path cand_card = cand_gc / region.folder / "Card A";
    FoundSource found;
    found.root = cand;

    if (fs::is_directory(cand_card, ec)) {
      std::vector<fs::path> entries;
      for (auto it = fs::directory_iterator(cand_card, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
        entries.push_back(it->path());
      std::sort(entries.begin(), entries.end());

      for (const fs::path &p : entries) {
        std::string reason;
        const GciCheck status = InspectGci(p, &reason, region);
        if (status == GciCheck::InvalidMp7) {
          log("[native] saves: skipping invalid save " + PathToUtf8(p) + " (" + reason + ")");
        } else if (status == GciCheck::ValidMp7) {
          const fs::file_time_type mtime = fs::last_write_time(p, ec);
          if (!ec && (found.valid_gcis.empty() || mtime > found.newest_time))
            found.newest_time = mtime;
          found.valid_gcis.push_back(p);
        }
      }
    }

    if (!found.valid_gcis.empty()) {
      if (!best.has_value() || found.newest_time > best->newest_time)
        best = std::move(found);
    } else {
      const fs::path raw_card = cand_gc / ("MemoryCardA." + region.folder + ".raw");
      if (fs::is_regular_file(raw_card, ec)) {
        result.raw_card_hints.push_back(raw_card);
        log("[native] saves: found raw memory card " + PathToUtf8(raw_card) +
            " (not imported automatically; export its .gci in Dolphin Memory Card Manager into " +
            PathToUtf8(dest_card) + ")");
      }
    }
  }

  if (!best.has_value())
    return result;

  fs::create_directories(dest_card, ec);
  if (ec) {
    log("[native] saves: could not create " + PathToUtf8(dest_card) + ": " + ec.message());
    return result;
  }

  for (const fs::path &src : best->valid_gcis) {
    const fs::path dst = dest_card / src.filename();
    if (fs::exists(dst, ec))
      continue;
    fs::copy_file(src, dst, fs::copy_options::none, ec);
    if (ec) {
      log("[native] saves: failed to copy " + PathToUtf8(src) + " -> " + PathToUtf8(dst) + ": " + ec.message());
      ec.clear();
      continue;
    }
    log("[native] saves: migrated " + PathToUtf8(src) + " -> " + PathToUtf8(dst));
    result.copied_files.push_back(region.folder + "/Card A/" + PathToUtf8(src.filename()));
  }

  const fs::path src_sram = best->root / "GC" / region.SramName();
  const fs::path dst_sram = dest_gc / region.SramName();
  if (fs::is_regular_file(src_sram, ec) && !fs::exists(dst_sram, ec)) {
    fs::copy_file(src_sram, dst_sram, fs::copy_options::none, ec);
    if (ec) {
      log("[native] saves: failed to copy " + PathToUtf8(src_sram) + " -> " + PathToUtf8(dst_sram) + ": " + ec.message());
      ec.clear();
    } else {
      log("[native] saves: migrated " + PathToUtf8(src_sram) + " -> " + PathToUtf8(dst_sram));
      result.copied_files.push_back(region.SramName());
    }
  }

  if (!result.copied_files.empty()) {
    result.migrated = true;
    result.source_root = best->root;
    std::ofstream marker(dest_gc / (region.Usa() ? "migrated-from.txt" : "migrated-from." + region.folder + ".txt"),
                         std::ios::trunc);
    if (marker) {
      marker << "source: " << PathToUtf8(best->root) << "\n";
      marker << "date: " << FormatTimestamp("%Y-%m-%d %H:%M:%S") << "\n";
      marker << "files:\n";
      for (const std::string &f : result.copied_files)
        marker << "  " << f << "\n";
    }
  }
  return result;
}

bool WriteSramAtomic(const fs::path &save_root,
                     const std::array<std::uint8_t, 4> &prefix,
                     const std::array<std::uint8_t, 64> &sram,
                     const SaveRegion &region) {
  if (save_root.empty())
    return false;
  std::error_code ec;
  const fs::path gc_dir = save_root / "GC";
  fs::create_directories(gc_dir, ec);
  if (ec)
    return false;

  const fs::path dst = gc_dir / region.SramName();
  const fs::path tmp = gc_dir / (region.SramName() + ".tmp");

  std::array<std::uint8_t, 68> raw{};
  std::memcpy(raw.data(), prefix.data(), prefix.size());
  std::memcpy(raw.data() + 4, sram.data(), sram.size());

  bool ok = false;
  {
#ifdef _WIN32
    std::FILE *f = _wfopen(tmp.c_str(), L"wb");
#else
    std::FILE *f = std::fopen(tmp.c_str(), "wb");
#endif
    if (f) {
      ok = std::fwrite(raw.data(), 1, raw.size(), f) == raw.size() &&
           std::fflush(f) == 0 && CommitFile(f);
      ok = (std::fclose(f) == 0) && ok;
    }
  }
  if (!ok || !ReplaceFileAtomic(tmp, dst)) {
    std::fprintf(stderr, "[native] saves: could not write %s\n", PathToUtf8(dst).c_str());
    fs::remove(tmp, ec);
    return false;
  }
  return true;
}

bool BackupSaves(const fs::path &save_root, int max_backups, const std::string &stamp_override,
                 const SaveRegion &region) {
  if (save_root.empty())
    return false;
  std::error_code ec;
  const fs::path gc_dir = save_root / "GC";
  const fs::path card_dir = gc_dir / region.folder / "Card A";
  const fs::path sram_path = gc_dir / region.SramName();

  std::vector<fs::path> gcis;
  if (fs::is_directory(card_dir, ec)) {
    for (auto it = fs::directory_iterator(card_dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
      if (it->is_regular_file(ec) && HasGciExtension(it->path()))
        gcis.push_back(it->path());
    }
    std::sort(gcis.begin(), gcis.end());
  }
  const bool has_sram = fs::is_regular_file(sram_path, ec);
  if (gcis.empty() && !has_sram)
    return false;

  const fs::path backups_root = gc_dir / region.BackupsFolder();
  fs::create_directories(backups_root, ec);
  if (ec)
    return false;

  const std::string base_stamp = stamp_override.empty() ? FormatTimestamp("%Y%m%d-%H%M%S") : stamp_override;
  fs::path backup_dir = backups_root / base_stamp;
  for (int n = 2; fs::exists(backup_dir, ec); ++n)
    backup_dir = backups_root / (base_stamp + "-" + std::to_string(n));

  fs::create_directories(backup_dir, ec);
  if (ec)
    return false;

  int copied = 0;
  for (const fs::path &gci : gcis) {
    fs::copy_file(gci, backup_dir / gci.filename(), fs::copy_options::overwrite_existing, ec);
    if (!ec)
      ++copied;
    else
      ec.clear();
  }
  if (has_sram) {
    fs::copy_file(sram_path, backup_dir / region.SramName(), fs::copy_options::overwrite_existing, ec);
    if (!ec)
      ++copied;
    else
      ec.clear();
  }
  if (copied == 0) {
    fs::remove_all(backup_dir, ec);
    return false;
  }
  std::fprintf(stderr, "[native] saves: backed up %d file(s) to %s\n", copied, PathToUtf8(backup_dir).c_str());

  // Rotate: keep the newest `max_backups` auto-generated timestamp folders inside GC/Backups only.
  if (max_backups > 0) {
    struct BackupEntry {
      fs::path path;
      BackupStamp stamp;
    };
    std::vector<BackupEntry> dirs;
    for (auto it = fs::directory_iterator(backups_root, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
      if (it->is_directory(ec) && !it->is_symlink(ec)) {
        if (auto stamp = ParseBackupStamp(PathToUtf8(it->path().filename())))
          dirs.push_back({it->path(), std::move(*stamp)});
      }
    }
    std::sort(dirs.begin(), dirs.end(), [](const BackupEntry &a, const BackupEntry &b) {
      if (a.stamp.base != b.stamp.base)
        return a.stamp.base > b.stamp.base;
      if (a.stamp.suffix != b.stamp.suffix)
        return a.stamp.suffix > b.stamp.suffix;
      return a.path.native() > b.path.native();
    });
    for (std::size_t i = static_cast<std::size_t>(max_backups); i < dirs.size(); ++i) {
      fs::remove_all(dirs[i].path, ec);
      ec.clear();
    }
  }
  return true;
}

} // namespace gp7
