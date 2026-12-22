// The console's settings memory (sound mode, language, memory card serial
// numbers), which the library reads and writes through the EXI clock chip.
//
// Clock and alarms need nothing here. The library's code for them is recompiled
// and only uses the processor's time base and decrementer.
#include "mp7_hle.hpp"
#include "mp7_region.hpp"

namespace mp7::hle {
namespace {

Region::Time s_time = ActiveRegion().time;
constexpr u32 kSize = 64;
constexpr u32 kFirstChangedOffset = 64;
constexpr u32 kInSyncOffset = 76;

bool ReadSettings(Host &host, CPUState *cpu) {
  u8 *guest = Pointer(cpu, s_time.settings, kSize);
  if (!guest)
    return false;
  std::memcpy(guest, host.SramSettings(), kSize);
  cpu->gpr[31] = 1; // success; stored at s_time.settings + kInSyncOffset
  cpu->pc = s_time.after_read;
  return true;
}

bool WriteSettings(Host &host, CPUState *cpu) {
  const u8 *guest = Pointer(cpu, s_time.settings, kSize);
  const u32 first = Read32(cpu, s_time.settings + kFirstChangedOffset);
  if (!guest || first > kSize)
    return false;
  std::memcpy(host.SramSettings() + first, guest + first, kSize - first);
  host.OnSramWritten();
  Write32(cpu, s_time.settings + kInSyncOffset, 1);
  cpu->pc = s_time.after_write;
  return true;
}

} // namespace

void AddTime(Functions *functions) {
  s_time = ActiveRegion().time;
  functions->push_back({s_time.before_read, ReadSettings, "settings read"});
  functions->push_back({s_time.before_write, WriteSettings, "settings write"});
}

} // namespace mp7::hle
