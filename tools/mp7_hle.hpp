// Native replacements for parts of the console library in Mario Party 7.
//
// Each subsystem replaces the library functions that talk to the hardware with
// host code. They are opt-in (--native-io) and independent of each other. The
// addresses are for GP7E01 revision 1 and have to be in config/hle_functions.txt
// when the module is built. The handlers reach the program that runs the game
// only through mp7::host::Host (mp7_host.hpp).
#pragma once

#include "mp7_hle_options.hpp"
#include "mp7_host.hpp"

#include <cstring>
#include <functional>
#include <vector>

namespace mp7::hle {

using host::Host;
using Functions = std::vector<host::Function>;
void AddRestart(Functions *functions);  // mp7_hle_restart.cpp
void AddDisc(Functions *functions);     // mp7_hle_disc.cpp
// Non-blocking callback invoked when the guest reads a .rel file from disc, so a
// background pack builder can prioritize it before OSLink.
void SetRelPrefetchCallback(std::function<void(const char *rel_name)> callback);
void AddCard(Functions *functions);     // mp7_hle_card.cpp (needs the emulator's card classes)
void AddPad(Functions *functions);      // mp7_hle_pad.cpp
void AddMic(Functions *functions);      // mp7_hle_mic.cpp
void AddTime(Functions *functions);     // mp7_hle_time.cpp

// Save-state hooks for HLE subsystems with host-side state.
void SaveDiscState(std::vector<u8> &out);
bool ValidateDiscState(const u8 *data, std::size_t size, std::string *error);
bool LoadDiscState(Host &host, const u8 *data, std::size_t size, std::string *error);
void CardOnStateLoad(Host &host, CPUState *cpu);
void SavePadState(std::vector<u8> &out);
bool ValidatePadState(const u8 *data, std::size_t size, std::string *error);
bool LoadPadState(Host &host, const u8 *data, std::size_t size, std::string *error);
void MicOnStateLoad(Host &host);

// Big-endian values in host memory.
inline u16 Load16(const u8 *p) { return static_cast<u16>(p[0] << 8 | p[1]); }
inline u32 Load32(const u8 *p) {
  return static_cast<u32>(p[0]) << 24 | static_cast<u32>(p[1]) << 16 |
         static_cast<u32>(p[2]) << 8 | p[3];
}
inline void Store16(u8 *p, u16 value) {
  p[0] = static_cast<u8>(value >> 8);
  p[1] = static_cast<u8>(value);
}
inline void Store32(u8 *p, u32 value) {
  p[0] = static_cast<u8>(value >> 24);
  p[1] = static_cast<u8>(value >> 16);
  p[2] = static_cast<u8>(value >> 8);
  p[3] = static_cast<u8>(value);
}

// Guest memory. `address` is virtual (0x80000000...) or physical. Pointer returns
// nullptr if the range isn't completely in main memory; the others then read 0
// and write nothing.
inline u8 *Pointer(CPUState *cpu, u32 address, u32 size) {
  const u32 offset = address & 0x3FFFFFFFu;
  return offset <= cpu->ram_size && size <= cpu->ram_size - offset ? cpu->ram + offset : nullptr;
}
inline u32 Read32(CPUState *cpu, u32 address) {
  const u8 *p = Pointer(cpu, address, 4);
  return p ? Load32(p) : 0;
}
inline u16 Read16(CPUState *cpu, u32 address) {
  const u8 *p = Pointer(cpu, address, 2);
  return p ? Load16(p) : 0;
}
inline u8 Read8(CPUState *cpu, u32 address) {
  const u8 *p = Pointer(cpu, address, 1);
  return p ? *p : 0;
}
inline void Write32(CPUState *cpu, u32 address, u32 value) {
  if (u8 *p = Pointer(cpu, address, 4))
    Store32(p, value);
}
inline void Write16(CPUState *cpu, u32 address, u16 value) {
  if (u8 *p = Pointer(cpu, address, 2))
    Store16(p, value);
}
inline void Write8(CPUState *cpu, u32 address, u8 value) {
  if (u8 *p = Pointer(cpu, address, 1))
    *p = value;
}
// The library's static variables, relative to r13.
inline u32 Small(CPUState *cpu, s32 offset) { return cpu->gpr[13] + static_cast<u32>(offset); }

} // namespace mp7::hle
