// See mp7_overlays.hpp. The functions here mirror those in tools/build_overlays.py;
// a change in one has to be made in the other.

#include "mp7_overlays.hpp"
#include "mp7_region.hpp"

#include "Common/Crypto/SHA1.h"
#include "StaticRecompOverlayABI.h"

#include <fmt/format.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace fs = std::filesystem;

namespace
{
using Bytes = std::vector<std::uint8_t>;

constexpr std::uint32_t kFirstBase = 0x80500000;
constexpr std::uint32_t kBaseAlign = 0x1000;
constexpr std::uint32_t kLastAddress = 0x82000000;
constexpr std::uint32_t kRealModeBase = 0x804F0000;
constexpr std::uint32_t kMainChunkBytes = 0x4000;
constexpr std::uint32_t kInsertAddress = 0x80001900;
constexpr std::uint32_t kInsertEnd = 0x80003000;
constexpr std::uint32_t kWrappedText = 0x58;  // offset of the code in a file made by WrapCode()

constexpr std::uint32_t kAddr32 = 1, kAddr16Lo = 4, kAddr16Hi = 5, kAddr16Ha = 6, kRel24 = 10;
constexpr std::uint32_t kNop = 201, kSection = 202, kEnd = 203;

template <typename... Args>
[[noreturn]] void Fail(fmt::format_string<Args...> text, Args&&... args)
{
  throw std::runtime_error(fmt::format(text, std::forward<Args>(args)...));
}

Bytes ReadFile(const fs::path& path)
{
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in)
    Fail("can't read {}", path.string());
  const std::streamoff size = in.tellg();
  if (size < 0)
    Fail("can't read {}", path.string());
  Bytes data(static_cast<std::size_t>(size));
  in.seekg(0, std::ios::beg);
  if (size > 0 && !in.read(reinterpret_cast<char*>(data.data()), size))
    Fail("can't read {}", path.string());
  return data;
}

void WriteFile(const fs::path& path, const void* data, std::size_t size)
{
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
  out.close();
  if (!out)
    Fail("can't write {}", path.string());
}

std::uint32_t Read32(const Bytes& data, std::size_t at)
{
  if (at + 4 > data.size())
    Fail("a game file is damaged: it ends too early");
  return static_cast<std::uint32_t>(data[at]) << 24 |
         static_cast<std::uint32_t>(data[at + 1]) << 16 |
         static_cast<std::uint32_t>(data[at + 2]) << 8 | data[at + 3];
}

void Write32(Bytes& data, std::size_t at, std::uint32_t value)
{
  if (at + 4 > data.size())
    Fail("a game file is damaged: it ends too early");
  for (int i = 0; i < 4; ++i)
    data[at + i] = static_cast<std::uint8_t>(value >> (24 - 8 * i));
}

void Append32(Bytes& data, std::uint32_t value)
{
  data.resize(data.size() + 4);
  Write32(data, data.size() - 4, value);
}

void AppendReloc(Bytes& data, std::uint32_t delta, std::uint32_t type, std::uint32_t section,
                 std::uint32_t addend)
{
  Append32(data, delta << 16 | type << 8 | section);
  Append32(data, addend);
}

void Append(Bytes& data, const Bytes& more)
{
  data.insert(data.end(), more.begin(), more.end());
}

std::string Sha1(const std::uint8_t* data, std::size_t size)
{
  return Common::SHA1::DigestToString(Common::SHA1::CalculateDigest(data, size));
}

bool SameHash(std::string_view a, std::string_view b)
{
  return std::ranges::equal(a, b, [](unsigned char x, unsigned char y) {
    return std::tolower(x) == std::tolower(y);
  });
}

std::uint64_t Fnv1a64(const std::uint8_t* data, std::size_t size)
{
  std::uint64_t value = 0xCBF29CE484222325ull;
  for (std::size_t i = 0; i < size; ++i)
    value = (value ^ data[i]) * 0x100000001B3ull;
  return value;
}

struct Reloc
{
  std::uint32_t offset, type, section, addend;
  auto operator<=>(const Reloc&) const = default;
};

struct Rel
{
  explicit Rel(const fs::path& file)
      : path(file), name(file.filename().string()), data(ReadFile(file))
  {
    module_id = Read32(data, 0);
    const std::uint32_t count = Read32(data, 0x0C), table = Read32(data, 0x10);
    bss_size = Read32(data, 0x20);
    std::size_t code_sections = 0;
    for (std::uint32_t i = 0; i < count; ++i)
    {
      const std::size_t entry = static_cast<std::size_t>(table) + i * std::size_t{8};
      const std::uint32_t offset = Read32(data, entry), size = Read32(data, entry + 4);
      sections.emplace_back(offset, size);
      if ((offset & 1) != 0 && size != 0 && code_sections++ == 0)
        text = i;
    }
    if (code_sections != 1)
      Fail("{}: expected one code section, found {}", name, code_sections);
    text_offset = sections[text].first & ~1u;
    text_size = sections[text].second;
    if (static_cast<std::uint64_t>(text_offset) + text_size > data.size())
      Fail("{}: the code section is cut off", name);
    ReadRelocs();
  }

  void ReadRelocs()
  {
    const std::size_t imports = Read32(data, 0x28), size = Read32(data, 0x2C);
    for (std::size_t entry = imports; entry < imports + size; entry += 8)
    {
      const std::uint32_t module = Read32(data, entry);
      std::size_t cursor = Read32(data, entry + 4);
      if (module != 0 && module != module_id)
        Fail("{}: refers to module {}", name, module);
      std::uint32_t section = 0, offset = 0;
      while (true)
      {
        const std::uint32_t head = Read32(data, cursor), addend = Read32(data, cursor + 4);
        const std::uint32_t type = head >> 8 & 0xFF, target = head & 0xFF;
        cursor += 8;
        if (type == kEnd)
          break;
        if (type == kSection)
        {
          section = target;
          offset = 0;
          continue;
        }
        offset += head >> 16;
        if (section != text || type == 0 || type == kNop)
          continue;
        if (type != kAddr32 && type != kAddr16Lo && type != kAddr16Hi && type != kAddr16Ha &&
            type != kRel24)
          Fail("{}: unsupported relocation type {}", name, type);
        if (module != 0 && target == 0)
          Fail("{}: relocation without a section", name);
        relocs.push_back({offset, type, module != 0 ? target : 0, addend});
      }
    }
    std::ranges::sort(relocs);
  }

  // The code with every relocated bit cleared.
  Bytes MaskedText() const
  {
    Bytes code(data.begin() + text_offset, data.begin() + text_offset + text_size);
    for (const Reloc& reloc : relocs)
    {
      const std::size_t size = reloc.type == kAddr32 || reloc.type == kRel24 ? 4 : 2;
      if (reloc.offset + size > code.size())
        Fail("{}: relocation outside the code", name);
      if (reloc.type == kAddr32)
        Write32(code, reloc.offset, 0);
      else if (reloc.type == kRel24)
        Write32(code, reloc.offset, Read32(code, reloc.offset) & 0xFC000003);
      else
        code[reloc.offset] = code[reloc.offset + 1] = 0;
    }
    return code;
  }

  std::string Stem() const { return path.stem().string(); }

  fs::path path;
  std::string name;
  Bytes data;
  std::uint32_t module_id = 0, bss_size = 0, text = 0, text_offset = 0, text_size = 0;
  std::vector<std::pair<std::uint32_t, std::uint32_t>> sections;  // file offset, size
  std::vector<Reloc> relocs;                                      // only in the code section
  std::uint32_t base = 0;
};

using RelPtr = std::shared_ptr<Rel>;

std::uint32_t NextBase(std::uint32_t base, const Rel& rel)
{
  const std::uint32_t size = static_cast<std::uint32_t>(rel.data.size()) + rel.bss_size;
  return base + ((size + 0x100 + kBaseAlign - 1) & ~(kBaseAlign - 1));
}

// Code in main.dol that runs with address translation off. See REAL_MODE_CODE in
// build_overlays.py.
struct RealModeCode
{
  const char* name;
  std::uint32_t address, size;
  const char* sha1;
  int patched;  // offset of the patched 16-bit value, or -1
  std::vector<std::pair<std::uint32_t, std::uint32_t>> places;  // physical address, value
};

const mp7::Region& RegionForGameDir(const fs::path& game_dir)
{
  const fs::path boot_path = game_dir / "sys" / "boot.bin";
  std::ifstream in(boot_path, std::ios::binary);
  if (in)
  {
    char header[8]{};
    in.read(header, sizeof(header));
    if (in.gcount() == sizeof(header))
    {
      const std::string_view id(header, 6);
      const int revision = static_cast<unsigned char>(header[7]);
      if (const mp7::Region* found = mp7::FindRegion(id, revision))
        return *found;
    }
  }
  return mp7::ActiveRegion();
}

std::vector<RealModeCode> RealModeTable(const mp7::Region& region)
{
  std::vector<std::pair<std::uint32_t, std::uint32_t>> vectors;
  std::uint32_t number = 0;
  for (const std::uint32_t address : {0x100, 0x200, 0x300, 0x400, 0x500, 0x600, 0x700, 0x800,
                                      0x900, 0xC00, 0xD00, 0xF00, 0x1300, 0x1400, 0x1700})
  {
    if (address != 0xC00)
      vectors.emplace_back(address, number);
    ++number;
  }
  std::vector<RealModeCode> out;
  out.reserve(region.real_mode.size());
  for (const mp7::Region::RealModeSnippet& snippet : region.real_mode)
  {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> places;
    if (std::string_view(snippet.name) == "os_vector")
      places = vectors;
    else if (std::string_view(snippet.name) == "os_syscall")
      places = {{0xC00, 0}};
    else
      places = {{snippet.address & 0x3FFFFFFFu, 0}};
    out.push_back({snippet.name, snippet.address, snippet.size, snippet.sha1, snippet.patch_offset,
                   std::move(places)});
  }
  return out;
}

struct DolSection
{
  std::uint32_t offset, address, size;
};

std::vector<DolSection> DolSections(const Bytes& dol)
{
  std::vector<DolSection> sections;
  for (std::size_t i = 0; i < 18; ++i)
    sections.push_back({Read32(dol, i * 4), Read32(dol, 0x48 + i * 4), Read32(dol, 0x90 + i * 4)});
  return sections;
}

Bytes ReadDol(const Bytes& dol, std::uint32_t address, std::uint32_t size)
{
  for (const DolSection& section : DolSections(dol))
  {
    if (section.address > address || std::uint64_t{address} + size >
                                         std::uint64_t{section.address} + section.size)
      continue;
    const std::size_t at = std::size_t{section.offset} + (address - section.address);
    if (at + size > dol.size())
      break;
    return Bytes(dol.begin() + at, dol.begin() + at + size);
  }
  Fail("main.dol has nothing at 0x{:08X}", address);
}

// Writes code as a REL with three sections: none, the code, a value (4 bytes of bss).
RelPtr WrapCode(const fs::path& path, const Bytes& code, const std::vector<Reloc>& relocs)
{
  Bytes stream, imports;
  const std::uint32_t end = kWrappedText + static_cast<std::uint32_t>(code.size());
  if (!relocs.empty())
  {
    AppendReloc(stream, 0, kSection, 1, 0);
    std::uint32_t position = 0;
    for (const Reloc& reloc : relocs)
    {
      AppendReloc(stream, reloc.offset - position, reloc.type, reloc.section, reloc.addend);
      position = reloc.offset;
    }
    AppendReloc(stream, 0, kEnd, 0, 0);
    Append32(imports, 1);
    Append32(imports, end);
  }
  Bytes file;
  for (const std::uint32_t value :
       {1u, 0u, 0u, 3u, 0x40u, 0u, 0u, 1u, 4u, end,
        end + static_cast<std::uint32_t>(stream.size()), static_cast<std::uint32_t>(imports.size())})
    Append32(file, value);
  file.resize(0x40);
  for (const std::uint32_t value :
       {0u, 0u, kWrappedText | 1u, static_cast<std::uint32_t>(code.size()), 0u, 4u})
    Append32(file, value);
  Append(file, code);
  Append(file, stream);
  Append(file, imports);
  WriteFile(path, file.data(), file.size());
  return std::make_shared<Rel>(path);
}

// ---- The patch table ----

struct Patch
{
  bool insert;
  std::uint32_t section, offset;     // section 0: offset is an address in main.dol
  std::vector<std::uint32_t> words;  // the new value, or the inserted code
};

struct PatchedFile
{
  std::string name, sha1;
  std::vector<Patch> patches;
};

struct PatchCode
{
  std::string name;
  std::vector<PatchedFile> files;
};

std::uint32_t ParseHex(const std::string& text)
{
  std::uint32_t value = 0;
  const auto result = std::from_chars(text.data(), text.data() + text.size(), value, 16);
  if (text.empty() || result.ec != std::errc() || result.ptr != text.data() + text.size())
    Fail("the patch table has a bad number: {}", text);
  return value;
}

std::vector<PatchCode> ReadPatchTable(const fs::path& path)
{
  std::ifstream in(path);
  if (!in)
    Fail("can't read {}", path.string());
  std::vector<PatchCode> codes;
  std::string line;
  bool supported = false;
  while (std::getline(in, line))
  {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    if (line.empty() || line[0] == '#')
      continue;
    std::istringstream fields(line);
    std::string kind;
    fields >> kind;
    if (kind == "format")
    {
      std::string version;
      fields >> version;
      supported = version == "1";
    }
    if (!supported)
      Fail("the patch table has an unsupported format");
    if (kind == "format" || kind == "codes")
      continue;
    if (kind == "code")
    {
      std::string name;
      std::getline(fields >> std::ws, name);
      codes.push_back({name, {}});
    }
    else if (kind == "file" && !codes.empty())
    {
      PatchedFile file;
      fields >> file.sha1 >> std::ws;
      std::getline(fields, file.name);
      codes.back().files.push_back(std::move(file));
    }
    else if ((kind == "write" || kind == "insert") && !codes.empty() &&
             !codes.back().files.empty())
    {
      std::vector<std::uint32_t> numbers;
      for (std::string field; fields >> field;)
        numbers.push_back(ParseHex(field));
      if (numbers.size() < 3 || (kind == "write" && numbers.size() != 3))
        Fail("the patch table has a bad line: {}", line);
      codes.back().files.back().patches.push_back(
          {kind == "insert", numbers[0], numbers[1], {numbers.begin() + 2, numbers.end()}});
    }
    else
    {
      Fail("the patch table has a bad line: {}", line);
    }
  }
  if (!supported)
    Fail("the patch table is empty");
  if (codes.size() > 1)  // two codes could change the same chunk
    Fail("only one Gecko code can be built in");
  return codes;
}

std::uint32_t Branch(std::uint32_t source, std::uint32_t target)
{
  return 0x48000000 | ((target - source) & 0x03FFFFFC);
}

struct PatchWrite
{
  std::uint32_t section, offset, original, value, is_branch;
};

struct PatchInsert
{
  RelPtr rel;
  std::vector<std::uint32_t> words;
  std::uint32_t address, section, offset;
};

struct PatchGroup
{
  RelPtr original, patched;  // both null for main.dol
  std::vector<PatchWrite> writes;
  std::vector<PatchInsert> inserts;
};

// One Gecko code as patched code.
class PatchSet
{
public:
  PatchSet(const PatchCode& code, const Bytes& main_dol, const std::vector<RelPtr>& rels,
           const fs::path& folder, std::uint32_t next_base, const mp7::Region& region)
      : name(code.name), m_folder(folder), m_next_base(next_base)
  {
    std::set<std::string> missing;
    for (const PatchedFile& file : code.files)
    {
      if (file.name != "main.dol")
        missing.insert(file.name);
      else if (!SameHash(Sha1(main_dol.data(), main_dol.size()), file.sha1))
        Fail("main.dol isn't the supported version ({} Rev {})", region.name, region.revision);
      else if (!file.patches.empty())
        PatchMain(file.patches, main_dol);
    }
    for (const RelPtr& rel : rels)
    {
      const auto file = std::ranges::find(code.files, rel->name, &PatchedFile::name);
      if (file == code.files.end())
        continue;
      if (!SameHash(Sha1(rel->data.data(), rel->data.size()), file->sha1))
        Fail("{} isn't the supported version ({} Rev {})", rel->name, region.name, region.revision);
      PatchOverlay(rel, file->patches);
      missing.erase(rel->name);
    }
    if (!missing.empty())
      Fail("{}: missing {}", name, *missing.begin());
  }

  std::vector<RelPtr> All() const
  {
    std::vector<RelPtr> all = main;
    all.insert(all.end(), inserts.begin(), inserts.end());
    all.insert(all.end(), overlays.begin(), overlays.end());
    return all;
  }

  std::string name;
  std::vector<RelPtr> main, inserts, overlays;
  std::vector<PatchGroup> groups;

private:
  PatchInsert AddInsert(const Patch& patch)
  {
    std::vector<std::uint32_t> words = patch.words;
    if (words.back() == 0x60000000)  // padding
      words.pop_back();
    Bytes code;
    for (const std::uint32_t word : words)
      Append32(code, word);
    Append32(code, 0x48000000);
    const RelPtr rel = WrapCode(m_folder / fmt::format("insert_{:08X}.rel", m_cursor), code,
                                {{static_cast<std::uint32_t>(words.size() * 4), kRel24, 2, 0}});
    rel->base = m_cursor - kWrappedText;
    const std::uint32_t address = m_cursor;
    m_cursor += static_cast<std::uint32_t>(code.size());
    if (m_cursor > kInsertEnd)
      Fail("{}: too much inserted code", name);
    inserts.push_back(rel);
    return {rel, std::move(words), address, patch.section, patch.offset + 4};
  }

  void PatchMain(const std::vector<Patch>& patches, const Bytes& main_dol)
  {
    PatchGroup group;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> patched;  // address, new word
    for (const Patch& patch : patches)
    {
      const std::uint32_t address = patch.offset;
      const std::uint32_t original = Read32(ReadDol(main_dol, address, 4), 0);
      if (patch.insert)
      {
        group.inserts.push_back(AddInsert(patch));
        const std::uint32_t target = group.inserts.back().address;
        group.writes.push_back({0, address, original, target, 1});
        patched.emplace_back(address, Branch(address, target));
      }
      else
      {
        group.writes.push_back({0, address, original, patch.words[0], 0});
        patched.emplace_back(address, patch.words[0]);
      }
    }
    const std::vector<DolSection> sections = DolSections(main_dol);
    std::set<std::pair<std::uint32_t, std::uint32_t>> chunks;
    for (const auto& [address, word] : patched)
    {
      for (std::size_t i = 0; i < 7; ++i)
      {
        const std::uint32_t start = sections[i].address, size = sections[i].size;
        if (start > address || address - start >= size)
          continue;
        const std::uint32_t first = (address - start) / kMainChunkBytes * kMainChunkBytes;
        chunks.emplace(start + first, std::min(kMainChunkBytes, size - first));
      }
    }
    for (const auto& [start, size] : chunks)
    {
      Bytes code = ReadDol(main_dol, start, size);
      for (const auto& [address, word] : patched)
      {
        if (start <= address && address < start + size)
          Write32(code, address - start, word);
      }
      main.push_back(WrapCode(m_folder / fmt::format("main_{:08X}.rel", start), code, {}));
      main.back()->base = start - kWrappedText;
    }
    groups.push_back(std::move(group));
  }

  void PatchOverlay(const RelPtr& original, const std::vector<Patch>& patches)
  {
    Bytes data = original->data;
    PatchGroup group;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> hooks;
    std::set<std::uint32_t> relocated;
    for (const Reloc& reloc : original->relocs)
      relocated.insert(reloc.offset & ~3u);
    for (const Patch& patch : patches)
    {
      if (patch.section >= original->sections.size() ||
          std::uint64_t{patch.offset} + 4 > original->sections[patch.section].second)
        Fail("{}: {} has no section {}+0x{:X}", name, original->name, patch.section, patch.offset);
      const std::size_t at =
          std::size_t{original->sections[patch.section].first & ~1u} + patch.offset;
      const std::uint32_t word = Read32(data, at);
      if (patch.section == original->text && relocated.contains(patch.offset))
        Fail("{}: {} has a relocation at 0x{:X}", name, original->name, patch.offset);
      if (patch.insert)
      {
        group.inserts.push_back(AddInsert(patch));
        const std::uint32_t address = group.inserts.back().address;
        group.writes.push_back({patch.section, patch.offset, word, address, 1});
        hooks.emplace_back(patch.offset, address);
        Write32(data, at, 0x48000000);
      }
      else
      {
        group.writes.push_back({patch.section, patch.offset, word, patch.words[0], 0});
        Write32(data, at, patch.words[0]);
      }
    }
    // One more import list, with the branches to the inserted code.
    const std::uint32_t imports = Read32(data, 0x28), size = Read32(data, 0x2C);
    if (std::size_t{imports} + size > data.size())
      Fail("{}: the import table is cut off", original->name);
    const Bytes table(data.begin() + imports, data.begin() + imports + size);
    Bytes stream;
    AppendReloc(stream, 0, kSection, original->text, 0);
    std::uint32_t position = 0;
    std::ranges::sort(hooks);
    for (const auto& [offset, address] : hooks)
    {
      for (; offset - position > 0xFFFF; position += 0xFFFF)
        AppendReloc(stream, 0xFFFF, kNop, 0, 0);
      AppendReloc(stream, offset - position, kRel24, 0, address);
      position = offset;
    }
    AppendReloc(stream, 0, kEnd, 0, 0);
    data.resize((data.size() + 3) & ~std::size_t{3});
    const std::uint32_t stream_at = static_cast<std::uint32_t>(data.size());
    Write32(data, 0x28, stream_at + static_cast<std::uint32_t>(stream.size()));
    Write32(data, 0x2C, size + 8);
    Append(data, stream);
    Append(data, table);
    Append32(data, 0);
    Append32(data, stream_at);
    const fs::path path = m_folder / ("patched_" + original->Stem() + ".rel");
    WriteFile(path, data.data(), data.size());
    const RelPtr patched = std::make_shared<Rel>(path);
    patched->name = original->name + " (patched)";
    patched->base = m_next_base;
    m_next_base = NextBase(m_next_base, *patched);
    if (m_next_base > kLastAddress)
      Fail("the patched overlays don't fit the linked address range");
    overlays.push_back(patched);
    group.original = original;
    group.patched = patched;
    groups.push_back(std::move(group));
  }

  fs::path m_folder;
  std::uint32_t m_cursor = kInsertAddress, m_next_base;
};

// ---- Generated files ----

std::vector<std::uint32_t> ExpectedChunkStarts(std::uint32_t text_size,
                                               std::uint32_t chunk_instructions)
{
  const std::uint32_t step = chunk_instructions * 4u;
  std::vector<std::uint32_t> starts;
  for (std::uint32_t off = 0; off < text_size; off += step)
    starts.push_back(off);
  return starts;
}

std::vector<std::uint32_t> ReadGeneratedStarts(const Rel& rel, const fs::path& output)
{
  const Bytes bytes = ReadFile(output / "generated" / "generated.h");
  const std::string_view header(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  const std::uint32_t linked_text = rel.base + rel.text_offset;

  std::vector<std::uint32_t> starts;
  constexpr std::string_view kBefore = "void func_", kAfter = "(CPUState* ctx);";
  for (std::size_t at = 0; (at = header.find(kBefore, at)) != std::string_view::npos; ++at)
  {
    const std::string_view digits = header.substr(at + kBefore.size(), 8);
    if (digits.size() != 8 ||
        digits.find_first_not_of("0123456789ABCDEF") != std::string_view::npos ||
        header.substr(at + kBefore.size() + 8, kAfter.size()) != kAfter)
      continue;
    starts.push_back(ParseHex(std::string(digits)) - linked_text);
  }
  std::ranges::sort(starts);
  if (starts.empty() || starts[0] != 0 ||
      header.find(fmt::format("u32 dolrecomp_rel_{:08X}[];", rel.base)) == std::string_view::npos)
    Fail("{}: DolRecomp's output doesn't match the file", rel.name);
  return starts;
}

// Writes an inline StaticRecompOverlay table (with compiled function pointers and
// section_table) for real-mode code and patched main.dol / insert hooks in the index.
void WriteTable(const Rel& rel, const fs::path& output)
{
  const std::uint32_t linked_text = rel.base + rel.text_offset;
  const std::vector<std::uint32_t> starts = ReadGeneratedStarts(rel, output);

  const Bytes masked = rel.MaskedText();
  std::string chunks;
  std::size_t position = 0;
  for (std::size_t i = 0; i < starts.size(); ++i)
  {
    const std::uint32_t start = starts[i];
    const std::uint32_t end = i + 1 < starts.size() ? starts[i + 1] : rel.text_size;
    if (end < start || end > masked.size())
      Fail("{}: DolRecomp's output doesn't match the file", rel.name);
    const std::size_t first = position;
    while (position < rel.relocs.size() && rel.relocs[position].offset < end)
      ++position;
    chunks += fmt::format("    {{0x{:X}u, 0x{:X}u, {}u, {}u, 0x{:016X}ull, func_{:08X}}},\n",
                          start, end, first, position - first,
                          Fnv1a64(masked.data() + start, end - start), linked_text + start);
  }
  if (position != rel.relocs.size())
    Fail("{}: relocation outside the code", rel.name);

  std::string text = "// Generated by build_overlays.py. Do not edit.\n"
                     "#include \"generated/generated.h\"\n"
                     "#include \"StaticRecompOverlayABI.h\"\n"
                     "\n";
  text += fmt::format("u32 dolrecomp_rel_{:08X}[{}];\n", rel.base, rel.sections.size());
  text += "static const u32 s_sizes[] = {";
  for (std::size_t i = 0; i < rel.sections.size(); ++i)
    text += fmt::format("{}0x{:X}u", i == 0 ? "" : ", ", rel.sections[i].second);
  text += "};\nstatic const StaticRecompOverlayReloc s_relocs[] = {\n";
  for (const Reloc& reloc : rel.relocs)
    text += fmt::format("    {{0x{:X}u, {}, {}, 0x{:X}u}},\n", reloc.offset, reloc.type,
                        reloc.section, reloc.addend);
  if (rel.relocs.empty())
    text += "    {0x0u, 0, 0, 0x0u},\n";
  text += "};\nstatic const StaticRecompOverlayChunk s_chunks[] = {\n" + chunks + "};\n";
  text += fmt::format("const StaticRecompOverlay overlay_{:08X} = {{\n", rel.base);
  text += fmt::format("    \"{}\", s_sizes, {}u, {}u, 0x{:08X}u,\n", rel.name, rel.sections.size(),
                      rel.text, linked_text);
  text += fmt::format("    dolrecomp_rel_{:08X}, s_chunks, {}u, s_relocs}};\n", rel.base,
                      starts.size());
  WriteFile(output / "table.c", text.data(), text.size());
}

// Appends metadata-only StaticRecompOverlay definitions (section_table = 0,
// chunk.function = 0) for the index library without needing DolRecomp output.
void AppendIndexMetadata(const Rel& rel, std::uint32_t chunk_instructions, std::string& text)
{
  const std::uint32_t linked_text = rel.base + rel.text_offset;
  const std::vector<std::uint32_t> starts = ExpectedChunkStarts(rel.text_size, chunk_instructions);
  if (starts.empty())
    Fail("{}: empty code section", rel.name);

  const Bytes masked = rel.MaskedText();
  std::string chunks;
  std::size_t position = 0;
  for (std::size_t i = 0; i < starts.size(); ++i)
  {
    const std::uint32_t start = starts[i];
    const std::uint32_t end = i + 1 < starts.size() ? starts[i + 1] : rel.text_size;
    if (end < start || end > masked.size())
      Fail("{}: invalid chunk range", rel.name);
    const std::size_t first = position;
    while (position < rel.relocs.size() && rel.relocs[position].offset < end)
      ++position;
    chunks += fmt::format("    {{0x{:X}u, 0x{:X}u, {}u, {}u, 0x{:016X}ull, 0}},\n", start, end,
                          first, position - first, Fnv1a64(masked.data() + start, end - start));
  }
  if (position != rel.relocs.size())
    Fail("{}: relocation outside the code", rel.name);

  text += fmt::format("static const u32 s_sizes_{:08X}[] = {{", rel.base);
  for (std::size_t i = 0; i < rel.sections.size(); ++i)
    text += fmt::format("{}0x{:X}u", i == 0 ? "" : ", ", rel.sections[i].second);
  text += fmt::format("}};\nstatic const StaticRecompOverlayReloc s_relocs_{:08X}[] = {{\n",
                      rel.base);
  for (const Reloc& reloc : rel.relocs)
    text += fmt::format("    {{0x{:X}u, {}, {}, 0x{:X}u}},\n", reloc.offset, reloc.type,
                        reloc.section, reloc.addend);
  if (rel.relocs.empty())
    text += "    {0x0u, 0, 0, 0x0u},\n";
  text += fmt::format("}};\nstatic const StaticRecompOverlayChunk s_chunks_{:08X}[] = {{\n",
                      rel.base);
  text += chunks + "};\n";
  text += fmt::format("const StaticRecompOverlay overlay_{:08X} = {{\n", rel.base);
  text += fmt::format("    \"{}\", s_sizes_{:08X}, {}u, {}u, 0x{:08X}u,\n", rel.name, rel.base,
                      rel.sections.size(), rel.text, linked_text);
  text += fmt::format("    0, s_chunks_{:08X}, {}u, s_relocs_{:08X}}};\n\n", rel.base,
                      starts.size(), rel.base);
}

void WriteIndexMetadataFile(const std::vector<RelPtr>& rels, const std::vector<PatchSet>& sets,
                            std::uint32_t chunk_instructions, const fs::path& path)
{
  std::string text = "// Generated by build_overlays.py. Do not edit.\n"
                     "#include \"StaticRecompOverlayABI.h\"\n"
                     "\n";
  for (const RelPtr& rel : rels)
    AppendIndexMetadata(*rel, chunk_instructions, text);
  for (const PatchSet& set : sets)
  {
    for (const RelPtr& patched : set.overlays)
      AppendIndexMetadata(*patched, chunk_instructions, text);
  }
  WriteFile(path, text.data(), text.size());
}

std::string ExportedFunction(std::string_view type, std::string_view name, std::string_view value)
{
  return fmt::format("\n"
                     "#if defined(_WIN32)\n"
                     "__declspec(dllexport)\n"
                     "#else\n"
                     "__attribute__((visibility(\"default\")))\n"
                     "#endif\n"
                     "const {}* {}(void)\n"
                     "{{\n"
                     "  return &{};\n"
                     "}}\n",
                     type, name, value);
}

void WritePackFile(const std::vector<RelPtr>& pack_rels, const fs::path& generated_dir,
                   std::uint32_t chunk_instructions, const fs::path& path,
                   const mp7::Region& region)
{
  std::string text = "// Generated by build_overlays.py. Do not edit.\n"
                     "#include \"StaticRecompOverlayABI.h\"\n"
                     "\n";
  std::string entries;
  for (const RelPtr& rel : pack_rels)
  {
    const fs::path output = generated_dir / rel->Stem();
    const std::uint32_t linked_text = rel->base + rel->text_offset;
    const std::vector<std::uint32_t> starts = ReadGeneratedStarts(*rel, output);
    const std::vector<std::uint32_t> expected =
        ExpectedChunkStarts(rel->text_size, chunk_instructions);
    if (starts != expected)
      Fail("{}: DolRecomp chunk layout ({} chunks) differs from expected ({} chunks)", rel->name,
           starts.size(), expected.size());
    text += fmt::format("u32 dolrecomp_rel_{:08X}[{}];\n", rel->base, rel->sections.size());
    for (const std::uint32_t start : starts)
      text += fmt::format("extern void func_{:08X}(CPUState* ctx);\n", linked_text + start);
    text += fmt::format("static const StaticRecompChunkFn s_funcs_{:08X}[] = {{\n", rel->base);
    for (const std::uint32_t start : starts)
      text += fmt::format("    func_{:08X},\n", linked_text + start);
    text += "};\n";
    entries += fmt::format(
        "    {{\"{}\", 0x{:08X}u, {}u, dolrecomp_rel_{:08X}, s_funcs_{:08X}, {}u}},\n", rel->name,
        linked_text, rel->sections.size(), rel->base, rel->base, starts.size());
  }
  text += "static const StaticRecompOverlayPackEntry s_entries[] = {\n" + entries + "};\n";
  text += "static const StaticRecompOverlayPack s_pack = {\n"
          "    STATICRECOMP_OVERLAY_ABI_VERSION, GXRUNTIME_CPU_ABI_VERSION, "
          "(u32)sizeof(CPUState),\n";
  text += fmt::format("    \"{}\", s_entries, {}u}};\n", region.id, pack_rels.size());
  text +=
      ExportedFunction("StaticRecompOverlayPack", "staticrecomp_get_overlay_pack", "s_pack");
  WriteFile(path, text.data(), text.size());
}

std::string Ref(const RelPtr& rel)
{
  return rel ? fmt::format("&overlay_{:08X}", rel->base) : "0";
}

std::string PatchLines(const std::vector<PatchSet>& sets)
{
  std::string text;
  for (std::size_t i = 0; i < sets.size(); ++i)
  {
    const PatchSet& set = sets[i];
    for (const RelPtr& rel : set.All())
      text += fmt::format("extern const StaticRecompOverlay overlay_{:08X};\n", rel->base);
    text += fmt::format("static const StaticRecompOverlay* const s_main_{}[] = {{\n", i);
    for (const RelPtr& rel : set.main)
      text += fmt::format("    {},\n", Ref(rel));
    text += "    0};\n";
    std::string groups;
    for (std::size_t k = 0; k < set.groups.size(); ++k)
    {
      const PatchGroup& group = set.groups[k];
      const std::string name = fmt::format("{}_{}", i, k);
      text += fmt::format("static const StaticRecompPatchWrite s_writes_{}[] = {{\n", name);
      for (const PatchWrite& write : group.writes)
        text += fmt::format("    {{{}u, 0x{:X}u, 0x{:08X}u, 0x{:08X}u, {}u}},\n", write.section,
                            write.offset, write.original, write.value, write.is_branch);
      text += "};\n";
      for (const PatchInsert& insert : group.inserts)
      {
        text += fmt::format("static const u32 s_words_{:08X}[] = {{", insert.address);
        for (std::size_t w = 0; w < insert.words.size(); ++w)
          text += fmt::format("{}0x{:08X}u", w == 0 ? "" : ", ", insert.words[w]);
        text += "};\n";
      }
      text += fmt::format("static const StaticRecompPatchInsert s_inserts_{}[] = {{\n", name);
      for (const PatchInsert& insert : group.inserts)
        text += fmt::format("    {{{}, s_words_{:08X}, {}u, 0x{:08X}u, {}u, 0x{:X}u}},\n",
                            Ref(insert.rel), insert.address, insert.words.size(), insert.address,
                            insert.section, insert.offset);
      text += "    {0}};\n";
      groups += fmt::format("    {{{}, {}, s_writes_{}, {}u, s_inserts_{}, {}u}},\n",
                            Ref(group.original), Ref(group.patched), name, group.writes.size(),
                            name, group.inserts.size());
    }
    text += fmt::format("static const StaticRecompPatchGroup s_groups_{}[] = {{\n", i);
    text += groups + "    {0}};\n";
  }
  text += "static const StaticRecompPatchSet s_patch_sets[] = {\n";
  for (std::size_t i = 0; i < sets.size(); ++i)
    text += fmt::format("    {{\"{}\", s_main_{}, {}u, s_groups_{}, {}u}},\n", sets[i].name, i,
                        sets[i].main.size(), i, sets[i].groups.size());
  text += "    {0}};\n";
  text += fmt::format(
      "static const StaticRecompPatchSets s_patch_set_table = {{s_patch_sets, {}u}};\n",
      sets.size());
  return text;
}

void WriteLibrary(const std::vector<RelPtr>& rels, const std::vector<RelPtr>& real_mode,
                  const std::vector<PatchSet>& sets, const fs::path& path,
                  const mp7::Region& region)
{
  std::string text = "// Generated by build_overlays.py. Do not edit.\n"
                     "#include \"StaticRecompOverlayABI.h\"\n"
                     "\n";
  for (const std::vector<RelPtr>* list : {&rels, &real_mode})
  {
    for (const RelPtr& rel : *list)
      text += fmt::format("extern const StaticRecompOverlay overlay_{:08X};\n", rel->base);
  }
  text += "static const StaticRecompOverlay* const s_overlays[] = {\n";
  for (const RelPtr& rel : rels)
    text += fmt::format("    &overlay_{:08X},  // {}\n", rel->base, rel->name);
  text += "};\n"
          "static const StaticRecompOverlayLibrary s_library = {\n"
          "    STATICRECOMP_OVERLAY_ABI_VERSION, GXRUNTIME_CPU_ABI_VERSION, "
          "(u32)sizeof(CPUState),\n";
  text += fmt::format("    \"{}\", s_overlays, {}u}};\n", region.id, rels.size());
  text += "static const StaticRecompRealModeCode s_real_mode[] = {\n";
  std::size_t entries = 0;
  const std::vector<RealModeCode> table = RealModeTable(region);
  for (std::size_t i = 0; i < table.size(); ++i)
  {
    for (const auto& [address, value] : table[i].places)
    {
      text += fmt::format("    {{&overlay_{:08X}, 0x{:X}u, {}u}},  // {}\n", real_mode[i]->base,
                          address, value, table[i].name);
      ++entries;
    }
  }
  text += "};\n"
          "static const StaticRecompRealModeTable s_real_mode_table = {\n";
  text += fmt::format("    s_real_mode, {}u}};\n", entries);
  text += PatchLines(sets);
  text += ExportedFunction("StaticRecompOverlayLibrary", "staticrecomp_get_overlays", "s_library");
  text += ExportedFunction("StaticRecompRealModeTable", "staticrecomp_get_real_mode_code",
                           "s_real_mode_table");
  text += ExportedFunction("StaticRecompPatchSets", "staticrecomp_get_patch_sets",
                           "s_patch_set_table");
  WriteFile(path, text.data(), text.size());
}

std::vector<fs::path> RelFiles(const fs::path& game_dir)
{
  const auto lower = [](const fs::path& path) {
    std::string name = path.filename().string();
    for (char& c : name)
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return name;
  };
  std::vector<fs::path> files;
  for (const auto& entry : fs::directory_iterator(game_dir / "files" / "dll"))
  {
    if (entry.is_regular_file() && lower(entry.path()).ends_with(".rel"))
      files.push_back(entry.path());
  }
  std::ranges::sort(files, {}, lower);
  if (files.empty())
    Fail("the game has no .rel files in files/dll");
  return files;
}
}  // namespace

namespace mp7
{
RelKind ClassifyRel(std::string_view rel_name)
{
  const std::string stem = LowerStem(rel_name);
  if (stem.size() >= 4 && stem[0] == 'm' && stem[1] == '7' &&
      std::isdigit(static_cast<unsigned char>(stem[2])) &&
      std::isdigit(static_cast<unsigned char>(stem[3])))
    return RelKind::Minigame;
  if (stem.size() >= 3 && stem[0] == 'w' &&
      std::isdigit(static_cast<unsigned char>(stem[1])) &&
      std::isdigit(static_cast<unsigned char>(stem[2])))
    return RelKind::Board;
  return RelKind::Menu;
}

std::string LowerStem(std::string_view rel_name)
{
  std::string stem = fs::path(rel_name).stem().string();
  for (char& c : stem)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return stem;
}

bool ParallelFor(std::size_t count, std::size_t workers,
                 const std::function<bool(std::size_t)>& job)
{
  std::atomic<std::size_t> next{0};
  std::atomic<bool> failed{false};
  const auto work = [&] {
    while (!failed)
    {
      const std::size_t index = next.fetch_add(1);
      if (index >= count)
        return;
      if (!job(index))
        failed = true;
    }
  };
  std::vector<std::thread> threads;
  for (std::size_t i = 0; i < std::max<std::size_t>(1, std::min(workers, count)); ++i)
    threads.emplace_back(work);
  for (std::thread& thread : threads)
    thread.join();
  return !failed;
}

std::string Sha1OfFile(const fs::path& path)
{
  const Bytes data = ReadFile(path);
  return Sha1(data.data(), data.size());
}

std::string Sha1OfTextFile(const fs::path& path)
{
  Bytes data = ReadFile(path);
  data.erase(std::remove(data.begin(), data.end(), '\r'), data.end());
  return Sha1(data.data(), data.size());
}

std::string Sha1OfGameCode(const fs::path& game_dir)
{
  std::string list = "main.dol " + Sha1OfFile(game_dir / "sys" / "main.dol") + "\n";
  for (const fs::path& path : RelFiles(game_dir))
    list += path.filename().string() + " " + Sha1OfFile(path) + "\n";
  return Sha1(reinterpret_cast<const std::uint8_t*>(list.data()), list.size());
}

std::uint64_t DolCodeBytes(const fs::path& main_dol)
{
  const Bytes dol = ReadFile(main_dol);
  const std::vector<DolSection> sections = DolSections(dol);
  std::uint64_t total = 0;
  for (std::size_t i = 0; i < 7 && i < sections.size(); ++i)
    total += sections[i].size;
  return total;
}

std::string OverlayAbiTag()
{
  return fmt::format("overlay-abi={} cpu-abi={} cpu-state={}", STATICRECOMP_OVERLAY_ABI_VERSION,
                     GXRUNTIME_CPU_ABI_VERSION, sizeof(CPUState));
}

std::vector<RelInfo> InspectOverlays(const fs::path& game_dir, const fs::path& patch_table,
                                     std::uint32_t chunk_instructions)
{
  std::set<std::string> patched_names;
  if (!patch_table.empty() && fs::is_regular_file(patch_table))
  {
    for (const PatchCode& code : ReadPatchTable(patch_table))
    {
      for (const PatchedFile& file : code.files)
      {
        if (file.name != "main.dol")
          patched_names.insert(LowerStem(file.name));
      }
    }
  }
  std::vector<RelInfo> out;
  std::uint32_t base = kFirstBase;
  const std::uint32_t step = chunk_instructions * 4u;
  for (const fs::path& path : RelFiles(game_dir))
  {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in)
      Fail("can't read {}", path.string());
    const std::uint32_t file_size = static_cast<std::uint32_t>(in.tellg());
    in.seekg(0, std::ios::beg);
    Bytes hdr(0x40);
    if (file_size < 0x40 || !in.read(reinterpret_cast<char*>(hdr.data()), 0x40))
      Fail("{}: the file is cut off", path.filename().string());
    const std::uint32_t count = Read32(hdr, 0x0C);
    const std::uint32_t table = Read32(hdr, 0x10);
    const std::uint32_t bss_size = Read32(hdr, 0x20);
    Bytes sec_buf(static_cast<std::size_t>(count) * 8u);
    in.seekg(static_cast<std::streamoff>(table), std::ios::beg);
    if (!in.read(reinterpret_cast<char*>(sec_buf.data()),
                 static_cast<std::streamsize>(sec_buf.size())))
      Fail("{}: section table is cut off", path.filename().string());
    std::uint32_t text_size = 0;
    for (std::uint32_t i = 0; i < count; ++i)
    {
      const std::uint32_t offset = Read32(sec_buf, i * 8u);
      const std::uint32_t size = Read32(sec_buf, i * 8u + 4u);
      if ((offset & 1u) != 0 && size != 0)
      {
        text_size = size;
        break;
      }
    }
    RelInfo info;
    info.path = path;
    info.name = path.filename().string();
    info.stem_lower = LowerStem(info.name);
    info.kind = ClassifyRel(info.name);
    info.base = base;
    info.text_size = text_size;
    info.num_chunks = (text_size + step - 1u) / step;
    info.has_patched = patched_names.contains(info.stem_lower);
    info.patched_text_size = info.has_patched ? text_size : 0u;
    out.push_back(std::move(info));
    const std::uint32_t total_sz = file_size + bss_size;
    base += (total_sz + 0x100u + kBaseAlign - 1u) & ~(kBaseAlign - 1u);
    if (base > kLastAddress)
      Fail("the overlays don't fit the linked address range");
  }
  return out;
}

std::vector<fs::path> GenerateOverlayIndexCode(const fs::path& game_dir,
                                               const fs::path& patch_table,
                                               const fs::path& work_dir, std::size_t workers,
                                               const RecompileFn& recompile,
                                               const ProgressFn& progress,
                                               std::uint32_t chunk_instructions)
{
  const fs::path generated = work_dir / "generated", real_mode_dir = work_dir / "real_mode",
                 patched_dir = work_dir / "patched";
  for (const fs::path& folder : {generated, real_mode_dir, patched_dir})
    fs::create_directories(folder);

  const mp7::Region& region = RegionForGameDir(game_dir);
  const std::vector<PatchCode> codes = ReadPatchTable(patch_table);
  const Bytes main_dol = ReadFile(game_dir / "sys" / "main.dol");

  std::vector<RelPtr> real_mode;
  for (const RealModeCode& item : RealModeTable(region))
  {
    const Bytes code = ReadDol(main_dol, item.address, item.size);
    if (!SameHash(Sha1(code.data(), code.size()), item.sha1))
      Fail("main.dol isn't the supported version ({} Rev {}): {} differs", region.name,
           region.revision, item.name);
    std::vector<Reloc> relocs;
    if (item.patched >= 0)
      relocs.push_back({static_cast<std::uint32_t>(item.patched), kAddr16Lo, 2, 0});
    const RelPtr rel = WrapCode(real_mode_dir / (std::string(item.name) + ".rel"), code, relocs);
    rel->base = kRealModeBase + static_cast<std::uint32_t>(real_mode.size()) * kBaseAlign;
    real_mode.push_back(rel);
  }

  std::vector<RelPtr> rels;
  std::uint32_t base = kFirstBase;
  for (const fs::path& path : RelFiles(game_dir))
  {
    rels.push_back(std::make_shared<Rel>(path));
    rels.back()->base = base;
    base = NextBase(base, *rels.back());
    if (base > kLastAddress)
      Fail("the overlays don't fit the linked address range");
  }

  std::vector<PatchSet> sets;
  for (const PatchCode& code : codes)
    sets.emplace_back(code, main_dol, rels, patched_dir, base, region);

  // Only real_mode, main_code, and insert hooks are compiled into the index library.
  std::vector<RelPtr> inline_rels = real_mode;
  for (const PatchSet& set : sets)
  {
    inline_rels.insert(inline_rels.end(), set.main.begin(), set.main.end());
    inline_rels.insert(inline_rels.end(), set.inserts.begin(), set.inserts.end());
  }
  std::mutex mutex;
  std::string error;
  std::size_t done = 0;
  ParallelFor(inline_rels.size(), workers, [&](std::size_t index) {
    const Rel& rel = *inline_rels[index];
    std::string problem;
    try
    {
      const fs::path output = generated / rel.Stem();
      fs::create_directories(output);
      if (!recompile(rel.path, output, rel.base))
        Fail("{}: DolRecomp failed", rel.name);
      WriteTable(rel, output);
    }
    catch (const std::exception& exception)
    {
      problem = exception.what();
    }
    const std::lock_guard lock(mutex);
    if (!problem.empty())
    {
      if (error.empty())
        error = problem;
      return false;
    }
    if (progress)
      progress(++done, inline_rels.size());
    return true;
  });
  if (!error.empty())
    Fail("{}", error);

  WriteIndexMetadataFile(rels, sets, chunk_instructions, generated / "index_tables.c");
  WriteLibrary(rels, real_mode, sets, generated / "overlays.c", region);

  std::vector<fs::path> sources{generated / "overlays.c", generated / "index_tables.c"};
  for (const RelPtr& rel : inline_rels)
  {
    const fs::path output = generated / rel->Stem();
    sources.push_back(output / "table.c");
    for (const auto& entry : fs::directory_iterator(output / "generated" / "chunks"))
    {
      if (entry.path().extension() == ".c")
        sources.push_back(entry.path());
    }
  }
  return sources;
}

std::vector<fs::path> GenerateOverlayPackCode(const fs::path& game_dir,
                                              const fs::path& patch_table,
                                              std::string_view rel_name, const fs::path& work_dir,
                                              const RecompileFn& recompile,
                                              std::uint32_t chunk_instructions)
{
  const fs::path generated = work_dir / "generated", patched_dir = work_dir / "patched";
  for (const fs::path& folder : {generated, patched_dir})
    fs::create_directories(folder);

  const mp7::Region& region = RegionForGameDir(game_dir);
  const std::vector<PatchCode> codes = ReadPatchTable(patch_table);
  const Bytes main_dol = ReadFile(game_dir / "sys" / "main.dol");

  const std::string target_key = LowerStem(rel_name);
  std::vector<RelPtr> rels;
  RelPtr target;
  std::uint32_t base = kFirstBase;
  for (const fs::path& path : RelFiles(game_dir))
  {
    auto rel = std::make_shared<Rel>(path);
    rel->base = base;
    base = NextBase(base, *rel);
    if (base > kLastAddress)
      Fail("the overlays don't fit the linked address range");
    if (LowerStem(rel->name) == target_key)
      target = rel;
    rels.push_back(std::move(rel));
  }
  if (!target)
    Fail("unknown overlay: {}", rel_name);

  std::vector<RelPtr> pack_rels{target};
  for (const PatchCode& code : codes)
  {
    PatchSet set(code, main_dol, rels, patched_dir, base, region);
    for (const PatchGroup& group : set.groups)
    {
      if (group.original == target && group.patched)
        pack_rels.push_back(group.patched);
    }
  }

  for (const RelPtr& rel : pack_rels)
  {
    const fs::path output = generated / rel->Stem();
    fs::create_directories(output);
    if (!recompile(rel->path, output, rel->base))
      Fail("{}: DolRecomp failed", rel->name);
  }

  const fs::path pack_c = generated / ("pack_" + target_key + ".c");
  WritePackFile(pack_rels, generated, chunk_instructions, pack_c, region);

  std::vector<fs::path> sources{pack_c};
  for (const RelPtr& rel : pack_rels)
  {
    const fs::path output = generated / rel->Stem();
    for (const auto& entry : fs::directory_iterator(output / "generated" / "chunks"))
    {
      if (entry.path().extension() == ".c")
        sources.push_back(entry.path());
    }
  }
  return sources;
}

std::vector<fs::path> GenerateOverlayCode(const fs::path& game_dir, const fs::path& patch_table,
                                          const fs::path& work_dir, std::size_t workers,
                                          const RecompileFn& recompile, const ProgressFn& progress,
                                          std::uint32_t chunk_instructions)
{
  const fs::path generated = work_dir / "generated", real_mode_dir = work_dir / "real_mode",
                 patched_dir = work_dir / "patched";
  for (const fs::path& folder : {generated, real_mode_dir, patched_dir})
    fs::create_directories(folder);

  const mp7::Region& region = RegionForGameDir(game_dir);
  const std::vector<PatchCode> codes = ReadPatchTable(patch_table);
  const Bytes main_dol = ReadFile(game_dir / "sys" / "main.dol");

  std::vector<RelPtr> real_mode;
  for (const RealModeCode& item : RealModeTable(region))
  {
    const Bytes code = ReadDol(main_dol, item.address, item.size);
    if (!SameHash(Sha1(code.data(), code.size()), item.sha1))
      Fail("main.dol isn't the supported version ({} Rev {}): {} differs", region.name,
           region.revision, item.name);
    std::vector<Reloc> relocs;
    if (item.patched >= 0)
      relocs.push_back({static_cast<std::uint32_t>(item.patched), kAddr16Lo, 2, 0});
    const RelPtr rel = WrapCode(real_mode_dir / (std::string(item.name) + ".rel"), code, relocs);
    rel->base = kRealModeBase + static_cast<std::uint32_t>(real_mode.size()) * kBaseAlign;
    real_mode.push_back(rel);
  }

  std::vector<RelPtr> rels;
  std::uint32_t base = kFirstBase;
  for (const fs::path& path : RelFiles(game_dir))
  {
    rels.push_back(std::make_shared<Rel>(path));
    rels.back()->base = base;
    base = NextBase(base, *rels.back());
    if (base > kLastAddress)
      Fail("the overlays don't fit the linked address range");
  }

  std::vector<PatchSet> sets;
  for (const PatchCode& code : codes)
    sets.emplace_back(code, main_dol, rels, patched_dir, base, region);

  std::vector<RelPtr> inline_rels = real_mode;
  for (const PatchSet& set : sets)
  {
    inline_rels.insert(inline_rels.end(), set.main.begin(), set.main.end());
    inline_rels.insert(inline_rels.end(), set.inserts.begin(), set.inserts.end());
  }
  std::vector<RelPtr> all = rels;
  all.insert(all.end(), real_mode.begin(), real_mode.end());
  for (const PatchSet& set : sets)
  {
    const std::vector<RelPtr> more = set.All();
    all.insert(all.end(), more.begin(), more.end());
  }
  std::set<const Rel*> inline_set;
  for (const RelPtr& rel : inline_rels)
    inline_set.insert(rel.get());

  std::mutex mutex;
  std::string error;
  std::size_t done = 0;
  ParallelFor(all.size(), workers, [&](std::size_t index) {
    const Rel& rel = *all[index];
    std::string problem;
    try
    {
      const fs::path output = generated / rel.Stem();
      fs::create_directories(output);
      if (!recompile(rel.path, output, rel.base))
        Fail("{}: DolRecomp failed", rel.name);
      if (inline_set.contains(&rel))
        WriteTable(rel, output);
    }
    catch (const std::exception& exception)
    {
      problem = exception.what();
    }
    const std::lock_guard lock(mutex);
    if (!problem.empty())
    {
      if (error.empty())
        error = problem;
      return false;
    }
    if (progress)
      progress(++done, all.size());
    return true;
  });
  if (!error.empty())
    Fail("{}", error);

  WriteIndexMetadataFile(rels, sets, chunk_instructions, generated / "index_tables.c");
  WriteLibrary(rels, real_mode, sets, generated / "overlays.c", region);

  std::vector<fs::path> sources{generated / "overlays.c", generated / "index_tables.c"};
  for (const RelPtr& rel : rels)
  {
    std::vector<RelPtr> pack_rels{rel};
    for (const PatchSet& set : sets)
    {
      for (const PatchGroup& group : set.groups)
      {
        if (group.original == rel && group.patched)
          pack_rels.push_back(group.patched);
      }
    }
    const fs::path pack_c = generated / ("pack_" + LowerStem(rel->name) + ".c");
    WritePackFile(pack_rels, generated, chunk_instructions, pack_c, region);
    sources.push_back(pack_c);
  }
  for (const RelPtr& rel : all)
  {
    const fs::path output = generated / rel->Stem();
    if (inline_set.contains(rel.get()))
      sources.push_back(output / "table.c");
    for (const auto& entry : fs::directory_iterator(output / "generated" / "chunks"))
    {
      if (entry.path().extension() == ".c")
        sources.push_back(entry.path());
    }
  }
  return sources;
}

std::string CheckOverlayLibrary(const fs::path& library, const fs::path& game_dir)
{
  const mp7::Region& region = RegionForGameDir(game_dir);
  const std::size_t expected = RelFiles(game_dir).size();
#if defined(_WIN32)
  const HMODULE handle = LoadLibraryW(library.c_str());
  if (!handle)
    return fmt::format("it can't be loaded (error {})", GetLastError());
  const auto get = reinterpret_cast<StaticRecompGetOverlaysFn>(
      reinterpret_cast<void*>(GetProcAddress(handle, STATICRECOMP_GET_OVERLAYS_SYMBOL)));
  const auto close = [handle] { FreeLibrary(handle); };
#else
  void* const handle = dlopen(library.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (!handle)
    return fmt::format("it can't be loaded ({})", dlerror());
  const auto get =
      reinterpret_cast<StaticRecompGetOverlaysFn>(dlsym(handle, STATICRECOMP_GET_OVERLAYS_SYMBOL));
  const auto close = [handle] { dlclose(handle); };
#endif
  std::string problem;
  const StaticRecompOverlayLibrary* const info = get ? get() : nullptr;
  if (!info)
    problem = "it has no list of overlays";
  else if (info->abi_version != STATICRECOMP_OVERLAY_ABI_VERSION ||
           info->cpu_abi_version != GXRUNTIME_CPU_ABI_VERSION ||
           info->cpu_state_size != sizeof(CPUState))
    problem = "it was built for another version of the runner";
  else if (std::strncmp(info->game_id, region.id, sizeof(info->game_id)) != 0)
    problem = "it was built for another game";
  else if (info->num_overlays != expected)
    problem = fmt::format("it has {} of {} overlays", info->num_overlays, expected);
  close();
  return problem;
}

std::string CheckOverlayPack(const fs::path& library, const fs::path& game_dir,
                             std::string_view rel_name, bool expect_patched)
{
  const mp7::Region& region = RegionForGameDir(game_dir);
  const std::uint32_t expected_entries = expect_patched ? 2u : 1u;
#if defined(_WIN32)
  const HMODULE handle = LoadLibraryW(library.c_str());
  if (!handle)
    return fmt::format("it can't be loaded (error {})", GetLastError());
  const auto get = reinterpret_cast<StaticRecompGetOverlayPackFn>(
      reinterpret_cast<void*>(GetProcAddress(handle, STATICRECOMP_GET_OVERLAY_PACK_SYMBOL)));
  const auto close = [handle] { FreeLibrary(handle); };
#else
  void* const handle = dlopen(library.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (!handle)
    return fmt::format("it can't be loaded ({})", dlerror());
  const auto get = reinterpret_cast<StaticRecompGetOverlayPackFn>(
      dlsym(handle, STATICRECOMP_GET_OVERLAY_PACK_SYMBOL));
  const auto close = [handle] { dlclose(handle); };
#endif
  std::string problem;
  const StaticRecompOverlayPack* const pack = get ? get() : nullptr;
  if (!pack)
    problem = "it has no pack table";
  else if (pack->abi_version != STATICRECOMP_OVERLAY_ABI_VERSION ||
           pack->cpu_abi_version != GXRUNTIME_CPU_ABI_VERSION ||
           pack->cpu_state_size != sizeof(CPUState))
    problem = "it was built for another version of the runner";
  else if (std::strncmp(pack->game_id, region.id, sizeof(pack->game_id)) != 0)
    problem = "it was built for another game";
  else if (pack->num_entries != expected_entries || !pack->entries)
    problem = fmt::format("it has {} of {} entries", pack->num_entries, expected_entries);
  else
  {
    for (std::uint32_t i = 0; i < pack->num_entries; ++i)
    {
      const StaticRecompOverlayPackEntry& e = pack->entries[i];
      if (!e.name || !e.section_table || !e.functions || e.num_chunks == 0)
      {
        problem = fmt::format("entry {} for {} is malformed", i, rel_name);
        break;
      }
      for (std::uint32_t c = 0; c < e.num_chunks; ++c)
      {
        if (!e.functions[c])
        {
          problem = fmt::format("entry {} for {} has null chunk {}", i, rel_name, c);
          break;
        }
      }
      if (!problem.empty())
        break;
    }
  }
  close();
  return problem;
}
}  // namespace mp7
