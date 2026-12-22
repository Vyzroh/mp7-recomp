// Starts the game the way the console's boot code and the disc's loader leave
// it: main.dol in memory, the file table at the top of memory, the low-memory
// globals and the registers. Values are the emulator's BS2 setup
// (Core/Boot/Boot_BS2Emu.cpp); the loader's part is marked where assumed.
#include "boot.hpp"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

#include "devices.hpp"
#include "mp7_region.hpp"
#include "save_paths.hpp"

namespace gp7 {
namespace {

std::vector<u8> ReadFile(const std::filesystem::path &path) {
  std::ifstream file(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(file), {}};
}

u32 Be32(const std::vector<u8> &data, u32 offset) {
  return offset + 4 <= data.size() ? static_cast<u32>(LoadBig(data.data() + offset, 4)) : 0;
}

void Put32(Core &core, u32 address, u32 value) {
  StoreBig(core.Ram() + (address & 0x01FFFFFF), value, 4);
}

bool Copy(Core &core, u32 address, const u8 *data, u32 size) {
  const u32 physical = address & 0x3FFFFFFF;
  if (physical > core.RamSize() || size > core.RamSize() - physical)
    return false;
  std::memcpy(core.Ram() + physical, data, size);
  return true;
}

} // namespace

bool Boot(Core &core, const std::filesystem::path &game, u64 time_base, u32 tv_mode) {
  const auto sys = game / "sys";
  const std::vector<u8> header = ReadFile(sys / "boot.bin");
  const std::vector<u8> bi2 = ReadFile(sys / "bi2.bin");
  const std::vector<u8> fst = ReadFile(sys / "fst.bin");
  const std::vector<u8> dol = ReadFile(sys / "main.dol");
  if (header.size() < 0x440 || dol.size() < 0x100 || fst.empty()) {
    std::fprintf(stderr, "[boot] %s has no sys/boot.bin, sys/fst.bin or sys/main.dol\n",
                 PathToUtf8(game).c_str());
    return false;
  }

  // main.dol: the BSS range first, because the small data sections lie inside
  // it; then 7 text and 11 data sections.
  const u32 bss = Be32(dol, 0xD8), bss_size = Be32(dol, 0xDC);
  if ((bss & 0x3FFFFFFF) + bss_size <= core.RamSize())
    std::memset(core.Ram() + (bss & 0x3FFFFFFF), 0, bss_size);
  for (u32 i = 0; i < 18; ++i) {
    const u32 offset = Be32(dol, i * 4), address = Be32(dol, 0x48 + i * 4),
              size = Be32(dol, 0x90 + i * 4);
    if (!size)
      continue;
    if (offset + size > dol.size() || !Copy(core, address, dol.data() + offset, size)) {
      std::fprintf(stderr, "[boot] main.dol section %u doesn't fit\n", i);
      return false;
    }
  }
  const u32 entry = Be32(dol, 0xE0);

  // The disc header's first 32 bytes (the game ID and so on).
  std::memcpy(core.Ram(), header.data(), 0x20);

  // BS2: boot magic, memory size, console type, video mode, ARAM size, clocks,
  // and the default handlers (rfi) for DSI, FP unavailable and system call.
  const mp7::Region &region = mp7::ActiveRegion();
  const u32 resolved_tv_mode = tv_mode == ~0u ? region.boot.default_tv_mode : tv_mode;
  Put32(core, 0x80000020, 0x0D15EA5E);
  Put32(core, 0x80000028, core.RamSize());
  Put32(core, 0x8000002C, 0x10000006);  // the newest devkit, as the emulator does
  Put32(core, 0x800000CC, resolved_tv_mode);
  Put32(core, 0x800000D0, 0x01000000);
  Put32(core, 0x800000F8, 0x09A7EC80);  // bus 162 MHz
  Put32(core, 0x800000FC, 0x1CF7C580);  // CPU 486 MHz
  Put32(core, 0x80000300, 0x4C000064);
  Put32(core, 0x80000800, 0x4C000064);
  Put32(core, 0x80000C00, 0x4C000064);
  StoreBig(core.Ram() + 0x30D8, time_base, 8);

  // The loader: the file table at the top of memory, the second header below
  // it, and the arena ends at them [assumed: the loader's exact placement].
  const u32 fst_max = std::max<u32>(Be32(header, 0x42C), static_cast<u32>(fst.size()));
  const u32 fst_at = (0x80000000u + core.RamSize() - fst_max) & ~31u;
  const u32 bi2_at = (fst_at - static_cast<u32>(bi2.size())) & ~31u;
  Copy(core, fst_at, fst.data(), static_cast<u32>(fst.size()));
  if (!bi2.empty())
    Copy(core, bi2_at, bi2.data(), static_cast<u32>(bi2.size()));
  Put32(core, 0x80000034, bi2.empty() ? fst_at : bi2_at);  // arena high
  Put32(core, 0x80000038, fst_at);
  Put32(core, 0x8000003C, fst_max);
  Put32(core, 0x800000F0, core.RamSize());  // simulated memory size
  Put32(core, 0x800000F4, bi2.empty() ? 0 : bi2_at);

  CPUState &cpu = core.Cpu();
  cpu.pc = entry;
  cpu.gpr[1] = region.boot.gpr1;
  cpu.gpr[2] = region.boot.gpr2;
  cpu.gpr[13] = region.boot.gpr13;
  core.SetTimeBase(time_base);
  std::fprintf(stderr, "[boot] %s main.dol entry 0x%08X, file table at 0x%08X, tv_mode=%u\n",
               region.id, entry, fst_at, resolved_tv_mode);
  return true;
}

} // namespace gp7
