// Netplay save sync (netplay.hpp): at connect the host sends every joiner its slot A card (this
// game's .gci files and MC_SYSTEM_AREA) and its settings memory (SRAM); a joiner
// plays the session on a copy of them in a folder of its own, so all machines
// boot with byte-identical cards and its own saves are never touched.
//
// Messages (payloads of the netplay messages CardFile and CardDone, netplay_protocol.hpp):
//   file  name length u16 LE, name (plain file name, no folders), data length u32 LE, data
//   done  present u8 (0: the host has no card), SRAM 64 bytes, file count u32 LE,
//         hash u64 LE of the whole card (Hash below)
// Standard library only, so tests/card_sync_test.cpp can run it without game files.
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace gp7::card_sync {

struct File {
  std::string name;  // e.g. "01-GP7E-MarioParty7.gci"
  std::vector<std::uint8_t> data;
};

struct Card {
  bool present = false;  // false: the host plays without a memory card (no user folder)
  std::array<std::uint8_t, 64> sram{};
  std::vector<File> files;  // sorted by name
};

// The largest file the host sends (one netplay message each).
constexpr std::size_t kMaxFile = 1000 * 1024;

// A plain file name that is safe to create in the session folder.
bool SafeName(const std::string &name);

// Of the names SafeName allows, those a card folder holds: MC_SYSTEM_AREA and *.gci, without
// characters or device names Windows treats specially. For names from the network.
bool IsCardFile(const std::string &name);
// Whether both names are the same file on Windows (no case).
bool SameName(const std::string &a, const std::string &b);

// The files of `folder` the game sees in slot A (mp7_hle_card.cpp, current game only):
// MC_SYSTEM_AREA and the .gci files whose first 6 bytes are `game_id`. Sorted by name.
// A missing folder is an empty card. False with `error` if a file can't be read or is
// larger than kMaxFile.
bool Collect(const std::filesystem::path &folder, const std::string &game_id, std::vector<File> *files,
             std::string *error);

// Of the whole card: presence, SRAM, names, sizes and contents.
std::uint64_t Hash(const Card &card);

std::vector<std::uint8_t> EncodeFile(const File &file);
bool DecodeFile(const std::vector<std::uint8_t> &payload, File *file, std::string *error);
std::vector<std::uint8_t> EncodeDone(const Card &card);
// Fills present and sram; *count and *hash are what the host sent.
bool DecodeDone(const std::vector<std::uint8_t> &payload, Card *card, std::uint32_t *count, std::uint64_t *hash,
                std::string *error);

// Empties `folder` (creating it) and writes `files` into it, then reads them back
// and checks they are byte-identical. False with `error` otherwise.
bool WriteFolder(const std::filesystem::path &folder, const std::vector<File> &files, std::string *error);

} // namespace gp7::card_sync
