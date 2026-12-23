// The memory card in slot A: saves come straight from the GCI folder.
//
// This replaces the functions of the library that talk to the card. Those that
// only look at the directory and the block table (open, close, status, free
// space, serial number) stay recompiled code: a mounted card has both tables in
// guest memory, where the library keeps them. The files are handled like
// GCMemcardDirectory does, so the emulated card can be used on the same folder.
#include "mp7_hle.hpp"
#include "mp7_region.hpp"

// The card format (GCIFile, Header, Directory, BlockAlloc) still comes from the
// emulator's card classes; settings and paths come from the host.
#include "Common/FileSearch.h"
#include "Common/FileUtil.h"
#include "Common/IOFile.h"
#include "Core/HW/GCMemcard/GCIFile.h"
#include "Core/HW/GCMemcard/GCMemcard.h"
#include "Core/HW/GCMemcard/GCMemcardUtils.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <iostream>
#include <optional>
#include <thread>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace mp7::hle {
namespace {

using Memcard::BLOCK_SIZE;
using Memcard::DENTRY_SIZE;
using Memcard::DEntry;

// The library's results.
enum : s32 {
  kReady = 0,
  kNoCard = -3,
  kNoFile = -4,
  kIoError = -5,
  kExist = -7,
  kNoEntry = -8,
  kNoSpace = -9,
  kNoPermission = -10,
  kLimit = -11,
  kNameTooLong = -12,
  kFatal = -128,
};

// The library's state of slot A, and what is used of it.
Region::Card s_card = ActiveRegion().card;
constexpr u32 kAttached = 0, kResult = 4, kSizeMbit = 8, kSectorSize = 12, kBlocks = 16,
              kMountStep = 36, kWorkArea = 128, kDirectory = 132, kBlockTable = 136,
              kDiskId = 268;
constexpr u32 kMounted = 7;

constexpr u32 kReadUnit = 512;
constexpr u8 kPublic = 4;  // file permission: other games can read it
constexpr u32 kNone = 0xFFFFFFFF;
constexpr u32 kBusClock = 0x800000F8;

// What is in the work area. The library also has room for the tables' copies.
struct WorkArea {
  Memcard::Header header;
  std::array<Memcard::Directory, 2> directory;
  std::array<Memcard::BlockAlloc, 2> blocks;
};
static_assert(sizeof(WorkArea) == 5 * BLOCK_SIZE);

// The files behind the directory's entries. Only this game's have their data.
std::array<Memcard::GCIFile, Memcard::DIRLEN> s_files;

bool IsUsed(const DEntry &entry) { return entry.m_gamecode != DEntry::UNINITIALIZED_GAMECODE; }

bool IsOwn(CPUState *cpu, const DEntry &entry) {
  const u8 *id = Pointer(cpu, Read32(cpu, s_card.slot + kDiskId), 6);
  return id && !std::memcmp(&entry, id, 6);
}

bool IsWritable() { return host::Current().SaveDataWritable(); }

// Ends with a slash.
std::string Folder(Host &host) { return host.GciFolder(); }

u16 CardSizeMbit() {
  const int size = host::Current().MemoryCardSizeSetting();
  return size >= 0 && size <= 4 ? Memcard::MBIT_SIZE_MEMORY_CARD_59 << size :
                                  Memcard::MBIT_SIZE_MEMORY_CARD_2043;
}

bool Commit(std::FILE *file) {
#ifdef _WIN32
  return _commit(_fileno(file)) == 0;
#else
  return fsync(fileno(file)) == 0;
#endif
}

void EnsureSessionBackup() {
  static bool backed_up = false;
  if (!backed_up && IsWritable()) {
    backed_up = true;
    host::Current().BackupSavesBeforeWrite();
  }
}

// The old file stays until the new one is completely on the disk.
bool Store(const Memcard::GCIFile &save) {
  if (!IsWritable())
    return true;
  EnsureSessionBackup();
  const std::string temporary = save.m_filename + ".tmp";
  File::CreateFullPath(temporary);
  bool written = false;
  {
    File::IOFile file(temporary, "wb");
    written = file.WriteBytes(&save.m_gci_header, DENTRY_SIZE) &&
              file.WriteBytes(save.m_save_data.data(), save.m_save_data.size() * BLOCK_SIZE) &&
              file.Flush() && Commit(file.GetHandle());
    written = file.Close() && written;
  }
  // A virus scanner can have the old file open for a moment.
  for (int attempt = 0; written && attempt < 10; ++attempt) {
    if (File::Rename(temporary, save.m_filename))
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  std::cerr << "card: can't write " << save.m_filename << '\n';
  File::Delete(temporary, File::IfAbsentBehavior::NoConsoleWarning);
  return false;
}

// Deleted saves stay in the folder under another name.
bool Remove(Memcard::GCIFile *save) {
  if (IsWritable()) {
    EnsureSessionBackup();
    if (!File::Rename(save->m_filename, save->m_filename + ".deleted")) {
      std::cerr << "card: can't delete " << save->m_filename << '\n';
      return false;
    }
  }
  *save = {};
  return true;
}

// Puts the save on the card. `free` blocks have to stay free.
bool Insert(WorkArea *card, int *count, Memcard::GCIFile save, bool own, u32 free) {
  const u32 blocks = save.m_gci_header.m_block_count;
  Memcard::BlockAlloc &table = card->blocks[0];
  const char *problem = nullptr;
  if (blocks == 0 || File::GetSize(save.m_filename) != DENTRY_SIZE + blocks * BLOCK_SIZE ||
      (own && !save.LoadSaveBlocks()))
    problem = "isn't a complete save";
  else if (std::any_of(s_files.begin(), s_files.begin() + *count, [&save](const auto &other) {
             return Memcard::HasSameIdentity(save.m_gci_header, other.m_gci_header);
           }))
    problem = "is the same save as another file";
  else if (*count == Memcard::DIRLEN || blocks + free > table.m_free_blocks)
    problem = "doesn't fit on the card";
  if (problem) {
    std::cerr << "card: " << save.m_filename << ' ' << problem << '\n';
    return false;
  }
  save.m_gci_header.m_first_block = table.AssignBlocksContiguous(static_cast<u16>(blocks));
  card->directory[0].Replace(save.m_gci_header, *count);
  s_files[(*count)++] = std::move(save);
  return true;
}

// Reads the folder and builds the tables of a card with these saves.
void Load(Host &host, CPUState *cpu, WorkArea *card) {
  const std::string folder = Folder(host);
  const u16 size = CardSizeMbit();

  // The game remembers the serial number to notice another card. It comes from
  // the header; without a saved one the same is made every time.
  const CardFlashId flash_id = host.CardFlashId();
  card->header = Memcard::Header(flash_id, size, false, 0, 0, 0);
  if (const std::string name = folder + "MC_SYSTEM_AREA"; File::Exists(name))
    File::IOFile(name, "rb").ReadBytes(&card->header, BLOCK_SIZE);
  card->directory[0] = {};
  card->blocks[0] = Memcard::BlockAlloc(size);

  std::vector<Memcard::GCIFile> others;
  int count = 0;
  s_files.fill({});
  for (const std::string &name : Common::DoFileSearch(folder, ".gci")) {
    Memcard::GCIFile save;
    save.m_filename = name;
    if (!save.LoadHeader())
      std::cerr << "card: can't read " << name << '\n';
    else if (IsOwn(cpu, save.m_gci_header))
      Insert(card, &count, std::move(save), true, 0);
    else if (!host.GciFolderCurrentGameOnly())
      others.push_back(std::move(save));
  }
  // Other games' saves take up space too, but leave some of it and some entries.
  for (Memcard::GCIFile &save : others) {
    if (count > 112)
      break;
    Insert(card, &count, std::move(save), false, Memcard::MbitToFreeBlocks(size) / 10);
  }
  card->directory[0].FixChecksums();
  card->directory[1] = card->directory[0];
  card->blocks[1] = card->blocks[0];
}

WorkArea *Mounted(CPUState *cpu) {
  return Read32(cpu, s_card.slot + kAttached) ?
             reinterpret_cast<WorkArea *>(
                 Pointer(cpu, Read32(cpu, s_card.slot + kWorkArea), sizeof(WorkArea))) :
             nullptr;
}

std::optional<std::string> Name(CPUState *cpu, u32 address) {
  std::string name;
  while (const u8 c = Read8(cpu, address++)) {
    if (name.size() == Memcard::DENTRY_STRLEN)
      return std::nullopt;
    name += static_cast<char>(c);
  }
  return name;
}

// This game's save with that name, or -1.
int Find(CPUState *cpu, const WorkArea &card, const std::string &name) {
  const auto &entries = card.directory[0].m_dir_entries;
  const auto found = std::find_if(entries.begin(), entries.end(), [&](const DEntry &entry) {
    const char *other = reinterpret_cast<const char *>(entry.m_filename.data());
    return IsUsed(entry) && IsOwn(cpu, entry) &&
           name == std::string_view(other, strnlen(other, entry.m_filename.size()));
  });
  return found == entries.end() ? -1 : static_cast<int>(found - entries.begin());
}

// The file of an entry, or nullptr if the folder was read for another state of
// guest memory.
Memcard::GCIFile *FileOf(const WorkArea &card, u32 index) {
  Memcard::GCIFile &save = s_files[index];
  return Memcard::HasSameIdentity(save.m_gci_header, card.directory[0].m_dir_entries[index]) &&
                 !save.m_save_data.empty() ?
             &save :
             nullptr;
}

// Replaces a save, on the disk first.
s32 Replace(WorkArea *card, u32 index, Memcard::GCIFile save) {
  if (!Store(save))
    return kIoError;
  card->directory[0].m_dir_entries[index] = save.m_gci_header;
  s_files[index] = std::move(save);
  return kReady;
}

u32 Now(CPUState *cpu) {
  const u32 ticks_per_second = Read32(cpu, kBusClock) / 4;
  return ticks_per_second ? static_cast<u32>(cpu->timebase / ticks_per_second) : 0;
}

s32 Probe(Host &, CPUState *cpu) {
  if (cpu->gpr[4])
    Write32(cpu, cpu->gpr[4], CardSizeMbit());
  if (cpu->gpr[5])
    Write32(cpu, cpu->gpr[5], BLOCK_SIZE);
  return kReady;
}

s32 Mount(Host &host, CPUState *cpu) {
  const u32 work = cpu->gpr[4];
  auto *card = reinterpret_cast<WorkArea *>(Pointer(cpu, work, sizeof(WorkArea)));
  if (!card)
    return kFatal;
  Load(host, cpu, card);
  const u16 size = CardSizeMbit();
  Write32(cpu, s_card.slot + kAttached, 1);
  Write32(cpu, s_card.slot + kResult, kReady);
  Write16(cpu, s_card.slot + kSizeMbit, size);
  Write32(cpu, s_card.slot + kSectorSize, BLOCK_SIZE);
  Write16(cpu, s_card.slot + kBlocks, static_cast<u16>(size * Memcard::MBIT_TO_BLOCKS));
  Write32(cpu, s_card.slot + kMountStep, kMounted);
  Write32(cpu, s_card.slot + kWorkArea, work);
  Write32(cpu, s_card.slot + kDirectory, work + offsetof(WorkArea, directory));
  Write32(cpu, s_card.slot + kBlockTable, work + offsetof(WorkArea, blocks));
  return kReady;
}

s32 Check(Host &, CPUState *cpu) { return Mounted(cpu) ? kReady : kNoCard; }

s32 Unmount(Host &, CPUState *cpu) {
  if (!Read32(cpu, s_card.slot + kAttached))
    return kNoCard;
  Write32(cpu, s_card.slot + kAttached, 0);
  Write32(cpu, s_card.slot + kResult, static_cast<u32>(kNoCard));
  Write32(cpu, s_card.slot + kMountStep, 0);
  return kReady;
}

s32 Format(Host &host, CPUState *cpu) {
  WorkArea *card = Mounted(cpu);
  if (!card)
    return kNoCard;
  for (Memcard::GCIFile &save : s_files) {
    if (!save.m_filename.empty() && !Remove(&save))
      return kIoError;
  }
  Load(host, cpu, card);
  return kReady;
}

s32 Create(Host &host, CPUState *cpu) {
  const u32 size = cpu->gpr[5], info = cpu->gpr[6];
  const auto name = Name(cpu, cpu->gpr[4]);
  if (!name)
    return kNameTooLong;
  WorkArea *card = Mounted(cpu);
  if (!card)
    return kNoCard;
  const u8 *id = Pointer(cpu, Read32(cpu, s_card.slot + kDiskId), 6);
  if (!id || size == 0 || size % BLOCK_SIZE)
    return kFatal;
  if (Find(cpu, *card, *name) >= 0)
    return kExist;
  const auto &entries = card->directory[0].m_dir_entries;
  const auto entry = std::find_if_not(entries.begin(), entries.end(), IsUsed);
  if (entry == entries.end())
    return kNoEntry;
  Memcard::BlockAlloc blocks = card->blocks[0];
  if (size / BLOCK_SIZE > blocks.m_free_blocks)
    return kNoSpace;

  Memcard::GCIFile save;
  DEntry &header = save.m_gci_header;
  std::memcpy(&header, id, 6);
  header.m_banner_and_icon_flags = 0;
  header.m_filename.fill(0);
  std::copy(name->begin(), name->end(), header.m_filename.begin());
  header.m_modification_time = Now(cpu);
  header.m_icon_format = 0;
  header.m_animation_speed = 1;
  header.m_file_permissions = kPublic;
  header.m_copy_counter = 0;
  header.m_block_count = static_cast<u16>(size / BLOCK_SIZE);
  header.m_first_block = blocks.AssignBlocksContiguous(header.m_block_count);
  save.m_save_data.resize(header.m_block_count);

  // A file that isn't a usable save keeps its name.
  const std::string path = Folder(host) + Memcard::GenerateFilename(header);
  std::string suffix;
  while (File::Exists(path + suffix + ".gci"))
    suffix += '0';
  save.m_filename = path + suffix + ".gci";

  const u32 index = static_cast<u32>(entry - entries.begin());
  const u16 first_block = header.m_first_block;
  if (const s32 result = Replace(card, index, std::move(save)); result != kReady)
    return result;
  card->blocks[0] = blocks;
  Write32(cpu, info, 0);
  Write32(cpu, info + 4, index);
  Write32(cpu, info + 8, 0);
  Write16(cpu, info + 16, first_block);
  return kReady;
}

// Arguments of a read or a write: file, buffer, length, offset.
s32 CheckTransfer(CPUState *cpu, u32 unit, WorkArea **card, Memcard::GCIFile **save) {
  const u32 info = cpu->gpr[3], length = cpu->gpr[5], offset = cpu->gpr[6];
  const u32 index = Read32(cpu, info + 4);
  *card = Mounted(cpu);
  if (!*card)
    return kNoCard;
  if (index >= Memcard::DIRLEN || length % unit || offset % unit ||
      !Pointer(cpu, cpu->gpr[4], length))
    return kFatal;
  const DEntry &entry = (*card)->directory[0].m_dir_entries[index];
  if (!IsUsed(entry))
    return kNoFile;
  if (!IsOwn(cpu, entry))
    return kNoPermission;
  const u32 size = entry.m_block_count * BLOCK_SIZE;
  if (offset >= size || length > size - offset)
    return kLimit;
  *save = FileOf(**card, index);
  return *save ? kReady : kIoError;
}

s32 ReadFile(Host &, CPUState *cpu) {
  WorkArea *card;
  Memcard::GCIFile *save;
  if (const s32 result = CheckTransfer(cpu, kReadUnit, &card, &save); result != kReady)
    return result;
  const u32 length = cpu->gpr[5];
  std::memcpy(Pointer(cpu, cpu->gpr[4], length), save->m_save_data[0].m_block.data() + cpu->gpr[6],
              length);
  return kReady;
}

s32 WriteFile(Host &, CPUState *cpu) {
  WorkArea *card;
  Memcard::GCIFile *save;
  if (const s32 result = CheckTransfer(cpu, BLOCK_SIZE, &card, &save); result != kReady)
    return result;
  const u32 length = cpu->gpr[5];
  Memcard::GCIFile changed = *save;
  std::memcpy(changed.m_save_data[0].m_block.data() + cpu->gpr[6],
              Pointer(cpu, cpu->gpr[4], length), length);
  changed.m_gci_header.m_modification_time = Now(cpu);
  return Replace(card, static_cast<u32>(save - s_files.data()), std::move(changed));
}

s32 Delete(Host &host, CPUState *cpu) {
  WorkArea *card = Mounted(cpu);
  if (!card)
    return kNoCard;
  const auto name = Name(cpu, cpu->gpr[4]);
  const int index = name ? Find(cpu, *card, *name) : -1;
  if (index < 0)
    return kNoFile;
  Memcard::GCIFile *save = FileOf(*card, index);
  if (!save || !Remove(save))
    return kIoError;
  Load(host, cpu, card);
  return kReady;
}

// The library also puts the offsets of the pictures into the caller's structure,
// but the game doesn't look at it again.
s32 SetStatus(Host &, CPUState *cpu) {
  const u32 index = cpu->gpr[4], status = cpu->gpr[5];
  const u32 image = Read32(cpu, status + 48), comment = Read32(cpu, status + 56);
  if (index >= Memcard::DIRLEN || (image != kNone && image >= kReadUnit) ||
      (comment != kNone && comment % BLOCK_SIZE > BLOCK_SIZE - 64))
    return kFatal;
  WorkArea *card = Mounted(cpu);
  if (!card)
    return kNoCard;
  const DEntry &entry = card->directory[0].m_dir_entries[index];
  if (!IsUsed(entry))
    return kNoFile;
  if (!IsOwn(cpu, entry))
    return kNoPermission;
  const Memcard::GCIFile *save = FileOf(*card, index);
  if (!save)
    return kIoError;
  Memcard::GCIFile changed = *save;
  DEntry &header = changed.m_gci_header;
  header.m_banner_and_icon_flags = Read8(cpu, status + 46);
  header.m_image_offset = image;
  header.m_icon_format = Read16(cpu, status + 52);
  header.m_animation_speed = Read16(cpu, status + 54);
  if (image == kNone)
    header.m_animation_speed = (header.m_animation_speed & ~3) | 1;
  header.m_comments_address = comment;
  header.m_modification_time = Now(cpu);
  return Replace(card, index, std::move(changed));
}

// Slot B has the microphone: the library finds out that it's no card. The same
// goes for a card in slot A that isn't a folder.
bool IsFolderCard(u32 channel) {
  return channel == 0 && host::Current().SlotAIsGciFolder();
}

// For functions that wait until the card is done, or don't have to.
template <s32 (*Function)(Host &, CPUState *), bool FirstIsFile = false>
bool Handler(Host &host, CPUState *cpu) {
  const u32 channel = FirstIsFile ? Read32(cpu, cpu->gpr[3]) : cpu->gpr[3];
  if (!IsFolderCard(channel))
    return false;
  cpu->gpr[3] = static_cast<u32>(Function(host, cpu));
  return true;
}

// The only asynchronous call in the game. Its callback (0x800591B0) stores the
// result and clears the flag that both callers set before they call this and
// wait for after it, so it can run before this returns. It leaves the channel in
// r3, which is 0, the result of a call that has started.
bool WriteAsync(Host &host, CPUState *cpu) {
  if (!IsFolderCard(Read32(cpu, cpu->gpr[3])))
    return false;
  const u32 callback = cpu->gpr[7];
  const s32 result = WriteFile(host, cpu);
  if (result != kReady && result != kIoError) {
    cpu->gpr[3] = static_cast<u32>(result);
    return true;
  }
  cpu->gpr[3] = 0;
  cpu->gpr[4] = static_cast<u32>(result);
  if (callback)
    cpu->pc = callback;
  return true;
}

// The unlock of a card in the mount sequence (0x800BFCAC, called only by the
// async mount at 0x800C276C). It runs the card's DSP unlock program, which
// needs a real card. The caller tests the result with `or.`/`blt` and, if it is
// negative, puts the control block back with that result and returns it, so the
// answer for a card that isn't there needs no callback of its own.
bool Unlock(Host &host, CPUState *cpu) {
  // A host with card hardware runs the library's unlock for a raw memory card.
  if (host.EmulatesCardHardware())
    return false;
  std::cerr << "[hle] __CARDUnlock: no emulated card, returning no card\n";
  cpu->gpr[3] = static_cast<u32>(kNoCard);
  return true;
}

} // namespace

// The other asynchronous functions are only called by those here.
void AddCard(Functions *functions) {
  s_card = ActiveRegion().card;
  functions->insert(functions->end(), {{s_card.card_unlock, Unlock, "__CARDUnlock"},
                                       {s_card.card_check, Handler<Check>, "CARDCheck"},
                                       {s_card.card_probe_ex, Handler<Probe>, "CARDProbeEx"},
                                       {s_card.card_mount, Handler<Mount>, "CARDMount"},
                                       {s_card.card_unmount, Handler<Unmount>, "CARDUnmount"},
                                       {s_card.card_format, Handler<Format>, "CARDFormat"},
                                       {s_card.card_create, Handler<Create>, "CARDCreate"},
                                       {s_card.card_read, Handler<ReadFile, true>, "CARDRead"},
                                       {s_card.card_write_async, WriteAsync, "CARDWriteAsync"},
                                       {s_card.card_write, Handler<WriteFile, true>, "CARDWrite"},
                                       {s_card.card_delete, Handler<Delete>, "CARDDelete"},
                                       {s_card.card_set_status, Handler<SetStatus>, "CARDSetStatus"}});
}

void CardOnStateLoad(Host &host, CPUState *cpu) {
  // Never overwrite or roll back real .gci files on disk.
  // If Slot A is mounted in the loaded state:
  // - When the disk's own-game saves still match the loaded WorkArea directory
  //   (same files & modification times, e.g. fresh-process --load-state or
  //   deterministic reload), repopulate s_files without touching guest RAM.
  // - When the disk changed since the state was saved (e.g. player saved in-game
  //   after taking the state and then loaded the older state), re-sync both
  //   s_files and WorkArea from disk so real saves are never damaged or duplicated.
  if (!host.SlotAIsGciFolder()) {
    s_files.fill({});
    return;
  }
  WorkArea *card = Mounted(cpu);
  if (!card) {
    s_files.fill({});
    return;
  }

  const std::string folder = Folder(host);
  std::vector<Memcard::GCIFile> disk_own;
  for (const std::string &name : Common::DoFileSearch(folder, ".gci")) {
    Memcard::GCIFile save;
    save.m_filename = name;
    if (save.LoadHeader() && IsOwn(cpu, save.m_gci_header) && save.LoadSaveBlocks())
      disk_own.push_back(std::move(save));
  }

  std::array<Memcard::GCIFile, Memcard::DIRLEN> matched{};
  bool all_matched = true;
  const auto &entries = card->directory[0].m_dir_entries;
  for (std::size_t i = 0; i < Memcard::DIRLEN; ++i) {
    const DEntry &entry = entries[i];
    if (!IsUsed(entry) || !IsOwn(cpu, entry))
      continue;
    auto it = std::find_if(disk_own.begin(), disk_own.end(), [&](const Memcard::GCIFile &g) {
      return Memcard::HasSameIdentity(g.m_gci_header, entry) &&
             g.m_gci_header.m_block_count == entry.m_block_count &&
             g.m_gci_header.m_modification_time == entry.m_modification_time;
    });
    if (it == disk_own.end()) {
      all_matched = false;
      break;
    }
    matched[i] = std::move(*it);
    disk_own.erase(it);
  }
  if (all_matched && disk_own.empty()) {
    s_files = std::move(matched);
    return;
  }
  Load(host, cpu, card);
}

} // namespace mp7::hle
