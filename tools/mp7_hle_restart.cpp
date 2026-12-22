// B + X + Start. The library restarts the game by loading the disc's loader
// program and running it, which isn't recompiled code. This loads the game's
// main program itself instead.
#include "mp7_hle.hpp"
#include "mp7_region.hpp"


#include <fstream>
#include <iostream>

namespace mp7::hle {
namespace {

Region::Restart s_restart = ActiveRegion().restart;
constexpr u32 kExecParamsAddress = 31;  // registers there
constexpr u32 kEntryPoint = 28;
constexpr u32 kExecParamsCopy = 27;

// Only known after the first start, and the program can't have changed since.
std::vector<u8> ReadMainProgram() {
  std::ifstream file(GetOptions().game_root / "sys" / "main.dol", std::ios::binary);
  return {std::istreambuf_iterator<char>(file), {}};
}

bool LoadMainProgram(Host &host, CPUState *cpu) {
  const std::vector<u8> dol = ReadMainProgram();
  if (dol.size() < 0x100) {
    std::cerr << "restart: can't read main.dol\n";
    return false;
  }
  const auto word = [&](u32 offset) { return Load32(dol.data() + offset); };
  for (u32 i = 0; i < 18; ++i) {
    const u32 size = word(0x90 + 4 * i), offset = word(4 * i);
    if (size && (size > dol.size() || offset > dol.size() - size ||
                 !Pointer(cpu, word(0x48 + 4 * i), size))) {
      std::cerr << "restart: main.dol is damaged\n";
      return false;
    }
  }
  if (u8 *bss = Pointer(cpu, word(0xD8), word(0xDC)))
    std::memset(bss, 0, word(0xDC));
  for (u32 i = 0; i < 18; ++i) {
    if (const u32 size = word(0x90 + 4 * i))
      std::memcpy(Pointer(cpu, word(0x48 + 4 * i), size), dol.data() + word(4 * i), size);
  }
  cpu->gpr[kEntryPoint] = word(0xE0);
  cpu->gpr[kExecParamsCopy] = cpu->gpr[kExecParamsAddress];
  cpu->pc = s_restart.after_loader;
  host.ExecutableReloaded();
  std::cout << "restart: main.dol loaded again\n";
  return true;
}

} // namespace

void AddRestart(Functions *functions) {
  s_restart = ActiveRegion().restart;
  functions->push_back({s_restart.after_drive_ready, LoadMainProgram, "restart"});
}

} // namespace mp7::hle
