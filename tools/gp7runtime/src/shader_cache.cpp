// Shader seed, stamp and stale cache files; see shader_cache.hpp.
#include "shader_cache.hpp"

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <tuple>
#include <vector>

namespace gp7 {
namespace fs = std::filesystem;
namespace {

constexpr const char *kStampName = "gp7-shaders.txt";

// A pipeline list: header (u32 magic, u32 version) and whole records. False if the file is
// missing or has another magic or version; a torn last record is dropped.
bool ReadList(const fs::path &path, std::uint32_t magic, std::uint32_t version, std::size_t record,
              std::vector<std::string> *records) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return false;
  std::uint32_t header[2] = {};
  if (!in.read(reinterpret_cast<char *>(header), sizeof(header)) || header[0] != magic || header[1] != version)
    return false;
  std::string buffer(record, '\0');
  while (in.read(buffer.data(), static_cast<std::streamsize>(record)))
    records->push_back(buffer);
  return true;
}

bool WriteList(const fs::path &path, std::uint32_t magic, std::uint32_t version,
               const std::vector<std::string> &records) {
  const fs::path temp = path.string() + ".tmp";
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out)
      return false;
    const std::uint32_t header[2] = {magic, version};
    out.write(reinterpret_cast<const char *>(header), sizeof(header));
    for (const std::string &r : records)
      out.write(r.data(), static_cast<std::streamsize>(r.size()));
    if (!out)
      return false;
  }
  std::error_code ec;
  fs::rename(temp, path, ec);
  return !ec;
}

// Returns {added, total}.
std::pair<std::size_t, std::size_t> MergeList(const fs::path &seed, const fs::path &user, std::uint32_t magic,
                                              std::uint32_t version, std::size_t record) {
  std::vector<std::string> seed_records, user_records;
  // The records are the structs in memory: MSVC's (the seed in config/) and GCC/Clang's differ.
  std::error_code size_ec;
  const auto size = fs::file_size(seed, size_ec);
  if (!size_ec && size >= 8 && (size - 8) % record != 0) {
    std::fprintf(stderr, "[shaders] %s was recorded by another build and is ignored\n", seed.string().c_str());
    return {0, 0};
  }
  if (!ReadList(seed, magic, version, record, &seed_records))
    return {0, 0};
  const bool user_ok = ReadList(user, magic, version, record, &user_records);
  std::set<std::string> have(user_records.begin(), user_records.end());
  std::size_t added = 0;
  for (const std::string &r : seed_records) {
    if (have.insert(r).second) {
      user_records.push_back(r);
      ++added;
    }
  }
  if ((added || !user_ok) && !WriteList(user, magic, version, user_records)) {
    std::fprintf(stderr, "[shaders] could not write %s\n", user.string().c_str());
    return {0, 0};
  }
  return {added, user_records.size()};
}

struct StampLine {
  std::string backend, api, host_config, uid_version, device;
  std::string Text() const {
    return "backend=" + backend + "\tapi=" + api + "\thost_config=" + host_config +
           "\tuid_version=" + uid_version + "\tdevice=" + device;
  }
};

std::map<std::string, StampLine> ReadStamp(const fs::path &path) {
  std::map<std::string, StampLine> lines;
  std::ifstream in(path);
  std::string text;
  while (std::getline(in, text)) {
    StampLine line;
    std::stringstream fields(text);
    std::string field;
    while (std::getline(fields, field, '\t')) {
      const auto eq = field.find('=');
      if (eq == std::string::npos)
        continue;
      const std::string key = field.substr(0, eq), value = field.substr(eq + 1);
      if (key == "backend") line.backend = value;
      else if (key == "api") line.api = value;
      else if (key == "host_config") line.host_config = value;
      else if (key == "uid_version") line.uid_version = value;
      else if (key == "device") line.device = value;
    }
    if (!line.backend.empty())
      lines[line.backend] = line;
  }
  return lines;
}

// "<api>-...-<8 hex>.cache" -> the hex part, else "".
std::string HostConfigOf(const std::string &name, const std::string &api) {
  const std::string prefix = api + "-", suffix = ".cache";
  if (name.size() < prefix.size() + suffix.size() + 9 || name.compare(0, prefix.size(), prefix) != 0 ||
      name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0)
    return {};
  const std::string stem = name.substr(0, name.size() - suffix.size());
  const auto dash = stem.rfind('-');
  if (dash == std::string::npos || dash < prefix.size() - 1)
    return {};
  const std::string hex = stem.substr(dash + 1);
  if (hex.size() < 6 || hex.size() > 8)
    return {};
  for (char c : hex)
    if (!std::isxdigit(static_cast<unsigned char>(c)))
      return {};
  return hex;
}

} // namespace

namespace {
fs::path g_seed_dir;
}
void SetShaderSeed(const fs::path &seed_dir) { g_seed_dir = seed_dir; }
const fs::path &ShaderSeed() { return g_seed_dir; }

fs::path FindShaderSeed(const fs::path &flag, const fs::path &exe_dir) {
  std::error_code ec;
  if (!flag.empty())
    return fs::is_directory(flag, ec) ? flag : fs::path{};
  const fs::path dir = exe_dir / "ShaderSeed";
  return fs::is_directory(dir, ec) ? dir : fs::path{};
}

SeedMerge MergeShaderSeed(const fs::path &seed_dir, const fs::path &user_dir, const std::string &game_id) {
  SeedMerge result;
  if (seed_dir.empty() || user_dir.empty())
    return result;
  const gp7video::UidCacheFormat format = gp7video::GetUidCacheFormat();
  const fs::path cache = user_dir / "Cache";
  std::error_code ec;
  fs::create_directories(cache, ec);
  std::tie(result.added, result.total) = MergeList(seed_dir / (game_id + ".uidcache"), cache / (game_id + ".uidcache"),
                                                   format.magic, format.version, format.record_size);
  std::tie(result.uber_added, result.uber_total) =
      MergeList(seed_dir / (game_id + ".uberuidcache"), cache / (game_id + ".uberuidcache"), format.uber_magic,
                format.version, format.uber_record_size);
  std::printf("[shaders] seed %s: %zu new pipelines (%zu known), %zu new uber pipelines (%zu known)\n",
              seed_dir.string().c_str(), result.added, result.total, result.uber_added, result.uber_total);
  return result;
}

StampCheck UpdateShaderStamp(const fs::path &user_dir, const gp7video::ShaderCacheInfo &info) {
  StampCheck check;
  if (user_dir.empty() || info.api.empty())
    return check;
  const fs::path shaders = user_dir / "Cache" / "Shaders";
  std::map<std::string, StampLine> lines = ReadStamp(shaders / kStampName);
  StampLine now{info.backend, info.api, info.host_config, std::to_string(info.uid_version), info.device};
  const auto old = lines.find(info.backend);
  check.first = old == lines.end();
  if (!check.first) {
    check.before = old->second.Text();
    check.changed = old->second.Text() != now.Text();
  }

  // Keep the current host config and the one each other backend of this API last used.
  std::set<std::string> keep = {info.host_config};
  for (const auto &[backend, line] : lines)
    if (backend != info.backend && line.api == info.api)
      keep.insert(line.host_config);
  std::error_code ec;
  for (const auto &entry : fs::directory_iterator(shaders, ec)) {
    if (!entry.is_regular_file(ec))
      continue;
    const std::string name = entry.path().filename().string();
    const std::string hc = HostConfigOf(name, info.api);
    if (hc.empty() || keep.count(hc))
      continue;
    const std::uintmax_t size = entry.file_size(ec);
    if (fs::remove(entry.path(), ec)) {
      ++check.removed_files;
      check.removed_bytes += size;
    }
  }

  lines[info.backend] = now;
  std::ofstream out(shaders / kStampName, std::ios::trunc);
  for (const auto &[backend, line] : lines)
    out << line.Text() << '\n';

  const char *state = check.first ? "first use" : check.changed ? "changed, pipelines rebuilt" : "unchanged";
  std::printf("[shaders] %s cache %s: host config %s, %s; removed %zu stale files (%.1f MB)\n",
              info.backend.c_str(), state, info.host_config.c_str(), info.device.c_str(), check.removed_files,
              static_cast<double>(check.removed_bytes) / (1024.0 * 1024.0));
  if (check.changed)
    std::printf("[shaders] was: %s\n", check.before.c_str());
  return check;
}

} // namespace gp7
