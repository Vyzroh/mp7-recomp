// Netplay save sync (card_sync.hpp).
#include "card_sync.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <system_error>

namespace gp7::card_sync {
namespace {

namespace fs = std::filesystem;

void Put16(std::vector<std::uint8_t> *out, std::uint32_t value) {
  out->push_back(static_cast<std::uint8_t>(value));
  out->push_back(static_cast<std::uint8_t>(value >> 8));
}
void Put32(std::vector<std::uint8_t> *out, std::uint32_t value) {
  for (int i = 0; i < 4; ++i)
    out->push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}
void Put64(std::vector<std::uint8_t> *out, std::uint64_t value) {
  for (int i = 0; i < 8; ++i)
    out->push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}
std::uint64_t Get(const std::uint8_t *p, int bytes) {
  std::uint64_t value = 0;
  for (int i = bytes - 1; i >= 0; --i)
    value = value << 8 | p[i];
  return value;
}

bool ReadFile(const fs::path &path, std::vector<std::uint8_t> *data) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return false;
  data->assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  return !in.bad();
}

bool HasExtension(const std::string &name, const std::string &extension) {
  if (name.size() < extension.size())
    return false;
  return std::equal(extension.rbegin(), extension.rend(), name.rbegin(),
                    [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) ==
                                                std::tolower(static_cast<unsigned char>(b)); });
}

} // namespace

bool SafeName(const std::string &name) {
  if (name.empty() || name.size() > 255 || name == "." || name == "..")
    return false;
  for (const char c : name)
    if (c == '/' || c == '\\' || c == ':' || static_cast<unsigned char>(c) < 0x20)
      return false;
  return true;
}

bool SameName(const std::string &a, const std::string &b) {
  return a.size() == b.size() && HasExtension(a, b);
}

bool IsCardFile(const std::string &name) {
  if (!SafeName(name))
    return false;
  if (name == "MC_SYSTEM_AREA")
    return true;
  if (!HasExtension(name, ".gci") || name.find_first_of("<>\"|?*") != std::string::npos)
    return false;
  const std::string stem = name.substr(0, name.find('.'));  // "NUL.gci" is still the device
  for (const char *device : {"", "CON", "PRN", "AUX", "NUL"})
    if (SameName(stem, device))
      return false;
  return !(stem.size() == 4 && (SameName(stem.substr(0, 3), "COM") || SameName(stem.substr(0, 3), "LPT")));
}

bool Collect(const fs::path &folder, const std::string &game_id, std::vector<File> *files, std::string *error) {
  files->clear();
  std::error_code ec;
  if (!fs::is_directory(folder, ec))
    return true;
  for (auto it = fs::directory_iterator(folder, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
    if (!it->is_regular_file(ec))
      continue;
    const std::string name = it->path().filename().string();
    const bool system_area = name == "MC_SYSTEM_AREA";
    if (!system_area && !HasExtension(name, ".gci"))
      continue;
    File file;
    file.name = name;
    if (!ReadFile(it->path(), &file.data)) {
      *error = "can't read " + it->path().string();
      return false;
    }
    if (!system_area &&
        (file.data.size() < game_id.size() || !std::equal(game_id.begin(), game_id.end(), file.data.begin())))
      continue;  // another game's save: the game doesn't see it (current game only)
    if (file.data.size() > kMaxFile) {
      *error = name + " is larger than " + std::to_string(kMaxFile) + " bytes";
      return false;
    }
    if (!SafeName(name)) {
      *error = "unusual file name " + name;
      return false;
    }
    files->push_back(std::move(file));
  }
  if (ec) {
    *error = "can't list " + folder.string() + ": " + ec.message();
    return false;
  }
  std::sort(files->begin(), files->end(), [](const File &a, const File &b) { return a.name < b.name; });
  return true;
}

std::uint64_t Hash(const Card &card) {
  std::uint64_t h = 0xCBF29CE484222325ull;
  const auto mix = [&h](const std::uint8_t *p, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i)
      h = (h ^ p[i]) * 0x100000001B3ull;
  };
  const auto mix64 = [&](std::uint64_t value) {
    std::uint8_t bytes[8];
    for (int i = 0; i < 8; ++i)
      bytes[i] = static_cast<std::uint8_t>(value >> (8 * i));
    mix(bytes, 8);
  };
  mix64(card.present ? 1 : 0);
  mix(card.sram.data(), card.sram.size());
  mix64(card.files.size());
  for (const File &file : card.files) {
    mix64(file.name.size());
    mix(reinterpret_cast<const std::uint8_t *>(file.name.data()), file.name.size());
    mix64(file.data.size());
    mix(file.data.data(), file.data.size());
  }
  return h;
}

std::vector<std::uint8_t> EncodeFile(const File &file) {
  std::vector<std::uint8_t> out;
  out.reserve(6 + file.name.size() + file.data.size());
  Put16(&out, static_cast<std::uint32_t>(file.name.size()));
  out.insert(out.end(), file.name.begin(), file.name.end());
  Put32(&out, static_cast<std::uint32_t>(file.data.size()));
  out.insert(out.end(), file.data.begin(), file.data.end());
  return out;
}

bool DecodeFile(const std::vector<std::uint8_t> &payload, File *file, std::string *error) {
  if (payload.size() < 2) {
    *error = "save file message too short";
    return false;
  }
  const std::size_t name_size = Get(payload.data(), 2);
  if (payload.size() < 2 + name_size + 4) {
    *error = "save file message too short";
    return false;
  }
  file->name.assign(payload.begin() + 2, payload.begin() + 2 + static_cast<std::ptrdiff_t>(name_size));
  const std::size_t data_size = Get(payload.data() + 2 + name_size, 4);
  if (payload.size() != 2 + name_size + 4 + data_size) {
    *error = "save file message has the wrong length";
    return false;
  }
  if (!SafeName(file->name)) {
    *error = "save file with an unusable name";
    return false;
  }
  if (data_size > kMaxFile) {
    *error = "save file too large";
    return false;
  }
  file->data.assign(payload.begin() + static_cast<std::ptrdiff_t>(2 + name_size + 4), payload.end());
  return true;
}

std::vector<std::uint8_t> EncodeDone(const Card &card) {
  std::vector<std::uint8_t> out;
  out.push_back(card.present ? 1 : 0);
  out.insert(out.end(), card.sram.begin(), card.sram.end());
  Put32(&out, static_cast<std::uint32_t>(card.files.size()));
  Put64(&out, Hash(card));
  return out;
}

bool DecodeDone(const std::vector<std::uint8_t> &payload, Card *card, std::uint32_t *count, std::uint64_t *hash,
                std::string *error) {
  if (payload.size() != 1 + 64 + 4 + 8 || payload[0] > 1) {
    *error = "save sync end message has the wrong length";
    return false;
  }
  card->present = payload[0] != 0;
  std::copy_n(payload.begin() + 1, 64, card->sram.begin());
  *count = static_cast<std::uint32_t>(Get(payload.data() + 65, 4));
  *hash = Get(payload.data() + 69, 8);
  return true;
}

bool WriteFolder(const fs::path &folder, const std::vector<File> &files, std::string *error) {
  std::error_code ec;
  fs::create_directories(folder, ec);
  if (!fs::is_directory(folder, ec)) {
    *error = "can't create " + folder.string();
    return false;
  }
  // Only plain files directly in the session folder (what an earlier session wrote).
  std::vector<fs::path> old;
  for (auto it = fs::directory_iterator(folder, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
    if (it->is_regular_file(ec))
      old.push_back(it->path());
  for (const fs::path &path : old) {
    if (!fs::remove(path, ec) || ec) {
      *error = "can't remove " + path.string();
      return false;
    }
  }
  for (const File &file : files) {
    if (!SafeName(file.name)) {
      *error = "unusable file name " + file.name;
      return false;
    }
    const fs::path path = folder / file.name;
    {
      std::ofstream out(path, std::ios::binary | std::ios::trunc);
      out.write(reinterpret_cast<const char *>(file.data.data()), static_cast<std::streamsize>(file.data.size()));
      if (!out.flush()) {
        *error = "can't write " + path.string();
        return false;
      }
    }
    std::vector<std::uint8_t> back;
    if (!ReadFile(path, &back) || back != file.data) {
      *error = path.string() + " reads back different";
      return false;
    }
  }
  return true;
}

} // namespace gp7::card_sync
