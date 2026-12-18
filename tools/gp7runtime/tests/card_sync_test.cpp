// Test of src/card_sync.cpp (netplay save sync) without game files: framing round
// trips, rejected messages and names, Collect's filter and WriteFolder's copy in a
// temporary folder. Prints "card_sync_test: N checks OK"; exit code 0 only if all pass.
// Run by tests/test_card_sync.py. The save files here are made up.

#include "card_sync.hpp"

#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace gp7::card_sync;
namespace fs = std::filesystem;

namespace {

int g_checks = 0, g_failed = 0;

void Check(bool ok, const char *what, int line) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAIL line %d: %s\n", line, what);
  }
}
#define CHECK(x) Check((x), #x, __LINE__)

std::vector<std::uint8_t> Bytes(const std::string &head, std::size_t size, std::uint8_t fill) {
  std::vector<std::uint8_t> data(head.begin(), head.end());
  data.resize(size, fill);
  return data;
}

void WriteRaw(const fs::path &path, const std::vector<std::uint8_t> &data) {
  std::ofstream out(path, std::ios::binary);
  out.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
}

std::vector<std::uint8_t> ReadRaw(const fs::path &path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

} // namespace

int main() {
  // Names.
  CHECK(SafeName("01-GP7E-MarioParty7.gci"));
  CHECK(SafeName("MC_SYSTEM_AREA"));
  CHECK(!SafeName(""));
  CHECK(!SafeName(".."));
  CHECK(!SafeName("../x.gci"));
  CHECK(!SafeName("a\\b.gci"));
  CHECK(!SafeName("C:x.gci"));
  CHECK(!SafeName(std::string(256, 'a')));

  // A file round trip, the size of MP7's save (6 blocks + header, 49216 bytes).
  File save{"01-GP7E-MarioParty7.gci", Bytes("GP7E01", 49216, 0x5A)};
  save.data[100] = 1;
  File decoded;
  std::string error;
  CHECK(DecodeFile(EncodeFile(save), &decoded, &error));
  CHECK(decoded.name == save.name && decoded.data == save.data);
  // An empty file is fine too.
  File empty{"MC_SYSTEM_AREA", {}};
  CHECK(DecodeFile(EncodeFile(empty), &decoded, &error) && decoded.data.empty());

  // Broken file messages.
  std::vector<std::uint8_t> payload = EncodeFile(save);
  CHECK(!DecodeFile({}, &decoded, &error));
  CHECK(!DecodeFile({5, 0, 'a'}, &decoded, &error));
  auto shorter = payload;
  shorter.pop_back();
  CHECK(!DecodeFile(shorter, &decoded, &error));
  auto longer = payload;
  longer.push_back(0);
  CHECK(!DecodeFile(longer, &decoded, &error));
  CHECK(!DecodeFile(EncodeFile({"../evil.gci", {1, 2}}), &decoded, &error));
  CHECK(!DecodeFile(EncodeFile({"big.gci", std::vector<std::uint8_t>(kMaxFile + 1)}), &decoded, &error));

  // The end message and the hash.
  Card card;
  card.present = true;
  for (int i = 0; i < 64; ++i)
    card.sram[i] = static_cast<std::uint8_t>(i * 3);
  card.files = {empty, save};
  Card back;
  std::uint32_t count = 0;
  std::uint64_t hash = 0;
  CHECK(DecodeDone(EncodeDone(card), &back, &count, &hash, &error));
  CHECK(back.present && back.sram == card.sram && count == 2 && hash == Hash(card));
  back.files = card.files;
  CHECK(Hash(back) == Hash(card));
  {
    Card other = card;
    other.files[1].data[5000] ^= 1;  // one bit of a save
    CHECK(Hash(other) != Hash(card));
    other = card;
    other.sram[20] ^= 1;
    CHECK(Hash(other) != Hash(card));
    other = card;
    other.present = false;
    CHECK(Hash(other) != Hash(card));
    other = card;
    other.files[0].name = "MC_SYSTEM_AREB";
    CHECK(Hash(other) != Hash(card));
    other = card;
    other.files.pop_back();
    CHECK(Hash(other) != Hash(card));
  }
  auto done = EncodeDone(card);
  CHECK(!DecodeDone({}, &back, &count, &hash, &error));
  done.push_back(0);
  CHECK(!DecodeDone(done, &back, &count, &hash, &error));
  done = EncodeDone(card);
  done[0] = 2;
  CHECK(!DecodeDone(done, &back, &count, &hash, &error));
  Card none;
  CHECK(DecodeDone(EncodeDone(none), &back, &count, &hash, &error) && !back.present && count == 0);

  // Collect and WriteFolder in a temporary folder.
  const fs::path root = fs::temp_directory_path() / ("gp7-card-sync-test-" + std::to_string(std::rand()));
  fs::remove_all(root);
  const fs::path own = root / "Card A", session = root / "Netplay" / "Card A";
  fs::create_directories(own);
  WriteRaw(own / "01-GP7E-MarioParty7.gci", save.data);
  WriteRaw(own / "MC_SYSTEM_AREA", Bytes("", 8192, 0x11));
  WriteRaw(own / "01-GZLE-Zelda.gci", Bytes("GZLE01", 8256, 0x22));     // another game's save
  WriteRaw(own / "01-GP7E-Old.gci.deleted", Bytes("GP7E01", 64, 0x33));  // a deleted save
  WriteRaw(own / "01-GP7E-MarioParty7.gci.tmp", Bytes("GP7E01", 64, 0x44));
  fs::create_directories(own / "sub");
  WriteRaw(own / "sub" / "x.gci", Bytes("GP7E01", 64, 0x55));
  std::vector<File> files;
  CHECK(Collect(own, "GP7E01", &files, &error));
  CHECK(files.size() == 2);
  if (files.size() == 2) {
    CHECK(files[0].name == "01-GP7E-MarioParty7.gci" && files[0].data == save.data);
    CHECK(files[1].name == "MC_SYSTEM_AREA" && files[1].data.size() == 8192);
  }
  std::vector<File> nothing{{"x", {1}}};
  CHECK(Collect(root / "missing", "GP7E01", &nothing, &error) && nothing.empty());

  // A session folder with leftovers of an earlier session: emptied, then the copy.
  fs::create_directories(session);
  WriteRaw(session / "01-GP7E-MarioParty7.gci", Bytes("GP7E01", 49216, 0x77));
  WriteRaw(session / "leftover.gci", Bytes("GP7E01", 10, 0x77));
  CHECK(WriteFolder(session, files, &error));
  std::vector<File> copied;
  CHECK(Collect(session, "GP7E01", &copied, &error));
  Card a, b;
  a.present = b.present = true;
  a.files = files;
  b.files = copied;
  CHECK(copied.size() == 2 && Hash(a) == Hash(b));
  CHECK(!fs::exists(session / "leftover.gci"));
  CHECK(ReadRaw(session / "01-GP7E-MarioParty7.gci") == save.data);
  // The source folder is untouched.
  CHECK(fs::exists(own / "01-GZLE-Zelda.gci") && fs::exists(own / "01-GP7E-Old.gci.deleted"));
  CHECK(ReadRaw(own / "01-GP7E-MarioParty7.gci") == save.data);
  // An empty card empties the session folder.
  CHECK(WriteFolder(session, {}, &error));
  CHECK(fs::is_directory(session) && fs::is_empty(session));
  fs::remove_all(root);

  if (g_failed) {
    std::printf("card_sync_test: %d of %d checks FAILED\n", g_failed, g_checks);
    return 1;
  }
  std::printf("card_sync_test: %d checks OK\n", g_checks);
  return 0;
}
