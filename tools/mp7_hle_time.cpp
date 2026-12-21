// The console's settings memory (sound mode, language, memory card serial
// numbers), which the library reads and writes through the EXI clock chip.
//
// Clock and alarms need nothing here. The library's code for them is recompiled
// and only uses the processor's time base and decrementer.
#include "mp7_hle.hpp"

namespace mp7::hle {
namespace {

constexpr u32 kSettings = 0x802B8820;  // the library's copy, then its variables
constexpr u32 kSize = 64;
constexpr u32 kFirstChanged = kSettings + 64;
constexpr u32 kInSync = kSettings + 76;

// In __OSInitSram, before it asks for the EXI bus.
constexpr u32 kBeforeRead = 0x800A3D00;
constexpr u32 kAfterRead = 0x800A3DDC;
// In the function that __OSUnlockSram and __OSUnlockSramEx share. The checksums
// are up to date there.
constexpr u32 kBeforeWrite = 0x800A40DC;
constexpr u32 kAfterWrite = 0x800A41CC;

bool ReadSettings(Host &host, CPUState *cpu) {
  u8 *guest = Pointer(cpu, kSettings, kSize);
  if (!guest)
    return false;
  std::memcpy(guest, host.SramSettings(), kSize);
  cpu->gpr[31] = 1; // success; stored at kInSync
  cpu->pc = kAfterRead;
  return true;
}

bool WriteSettings(Host &host, CPUState *cpu) {
  const u8 *guest = Pointer(cpu, kSettings, kSize);
  const u32 first = Read32(cpu, kFirstChanged);
  if (!guest || first > kSize)
    return false;
  std::memcpy(host.SramSettings() + first, guest + first, kSize - first);
  host.OnSramWritten();
  Write32(cpu, kInSync, 1);
  cpu->pc = kAfterWrite;
  return true;
}

} // namespace

void AddTime(Functions *functions) {
  functions->push_back({kBeforeRead, ReadSettings, "settings read"});
  functions->push_back({kBeforeWrite, WriteSettings, "settings write"});
}

} // namespace mp7::hle
