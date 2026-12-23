// Controllers: the game gets its PADStatus straight from the input library.
//
// This replaces the part of the PAD library that talks to the serial interface.
// PADInit, PADSetSpec and PADClampCircle only work in memory and stay recompiled
// code. The emulator's netplay session keeps the serial interface, because its
// input delay is counted in polls of it (Host::PadsThroughSerialInterface; the
// native host's netplay feeds the pads here instead).
#include "mp7_hle.hpp"
#include "mp7_region.hpp"

#include <algorithm>
#include <array>

namespace mp7::hle {
namespace {

constexpr u32 kPorts = 4;
constexpr u32 kAllPorts = 0xF0000000;

// The library's variables, from r13 and PADStatus[4].
Region::Pad s_pad = ActiveRegion().pad;
constexpr u32 kDisabledRumble = 0x800030E3;
constexpr u8 kDisabledRumbleBit = 0x20;

constexpr u32 kStatusSize = 12;
constexpr u32 kErrorOffset = 10;
constexpr s8 kNoController = -1, kTransferError = -3;

constexpr u32 kTypeController = 0x09000000;
constexpr u32 kTypeNoResponse = 8;

constexpr u16 kComboMask = 0xFF00;
constexpr u16 kComboReset = PAD_BUTTON_B | PAD_BUTTON_X | PAD_BUTTON_START;
constexpr u16 kComboOrigin = PAD_BUTTON_Y | PAD_BUTTON_X | PAD_BUTTON_START;
constexpr u32 kComboSeconds = 3;

// What is kept in the controller itself.
struct Controller {
  GCPadStatus origin;
  u16 combo = 0;
  u64 combo_start = 0;
};
std::array<Controller, kPorts> s_controllers;

u32 PortBit(u32 port) { return 0x80000000u >> port; }

bool UseSerialInterface() { return host::Current().PadsThroughSerialInterface(); }

// Waits until it's really time for this moment of the game, so that the input
// is as new as possible.
void UpdateHostInput(Host &host) {
  host.Throttle();
  host.UpdateInput();
}

GCPadStatus GetStatus(Host &host, u32 port) {
  GCPadStatus status = host.PadStatus(port, true);
  if (status.button & PAD_GET_ORIGIN)
    s_controllers[port].origin = status;
  return status;
}

// Two combinations work in the controller, after three seconds: B + X + Start
// presses the console's reset button, X + Y + Start takes the current position
// of the sticks and triggers as the new center.
void CheckCombo(Host &host, u32 port, GCPadStatus *status) {
  Controller &controller = s_controllers[port];
  const u16 buttons = status->button & kComboMask;
  const u16 combo = buttons == kComboReset || buttons == kComboOrigin ? buttons : 0;
  const u64 now = host.Ticks();
  if (combo != controller.combo) {
    controller.combo = combo;
    controller.combo_start = now;
  }
  const u64 needed = u64{host.TicksPerSecond()} * kComboSeconds;
  if (!combo || now - controller.combo_start <= needed)
    return;
  controller.combo = 0;
  if (combo == kComboReset) {
    host.TapResetButton();
  } else {
    controller.origin = *status;
    status->button |= PAD_GET_ORIGIN;
  }
}

s8 Centered(u8 value) { return static_cast<s8>(value - 128); }

void WriteOrigin(CPUState *cpu, u32 port) {
  const GCPadStatus &origin = s_controllers[port].origin;
  const u32 address = s_pad.origins + port * kStatusSize;
  // The library doesn't believe a center this far to the right.
  const s8 stick_x = Centered(origin.stickX);
  Write8(cpu, address + 2, stick_x > 64 ? 0 : stick_x);
  Write8(cpu, address + 3, Centered(origin.stickY));
  Write8(cpu, address + 4, Centered(origin.substickX));
  Write8(cpu, address + 5, Centered(origin.substickY));
  Write8(cpu, address + 6, origin.triggerLeft);
  Write8(cpu, address + 7, origin.triggerRight);
}

// A position that the moved center would push out of range is cut off first.
u8 StickFromOrigin(u8 value, u8 origin_byte) {
  const int origin = static_cast<s8>(origin_byte);
  const int position =
      std::clamp<int>(Centered(value), -128 + std::max(origin, 0), 127 + std::min(origin, 0));
  return static_cast<u8>(position - origin);
}

u8 TriggerFromOrigin(u8 value, u8 origin) {
  return static_cast<u8>(std::max(value, origin) - origin);
}

void WriteError(CPUState *cpu, u32 address, s8 error) {
  if (u8 *status = Pointer(cpu, address, kErrorOffset))
    std::memset(status, 0, kErrorOffset);
  Write8(cpu, address + kErrorOffset, static_cast<u8>(error));
}

void WriteStatus(CPUState *cpu, u32 address, u32 port, const GCPadStatus &status) {
  const u32 origin = s_pad.origins + port * kStatusSize;
  Write16(cpu, address, status.button & 0x1F7F);
  Write8(cpu, address + 2, StickFromOrigin(status.stickX, Read8(cpu, origin + 2)));
  Write8(cpu, address + 3, StickFromOrigin(status.stickY, Read8(cpu, origin + 3)));
  Write8(cpu, address + 4, StickFromOrigin(status.substickX, Read8(cpu, origin + 4)));
  Write8(cpu, address + 5, StickFromOrigin(status.substickY, Read8(cpu, origin + 5)));
  Write8(cpu, address + 6, TriggerFromOrigin(status.triggerLeft, Read8(cpu, origin + 6)));
  Write8(cpu, address + 7, TriggerFromOrigin(status.triggerRight, Read8(cpu, origin + 7)));
  // The analog values of A and B aren't sent in this game's mode.
  Write16(cpu, address + 8, 0);
  Write8(cpu, address + kErrorOffset, 0);
}

// Returns the ports with a motor.
bool PadRead(Host &host, CPUState *cpu) {
  if (UseSerialInterface())
    return false;
  UpdateHostInput(host);
  const u32 statuses = cpu->gpr[3];
  u32 enabled = Read32(cpu, Small(cpu, s_pad.enabled_ports));
  u32 motors = 0;
  for (u32 port = 0; port < kPorts; ++port) {
    const u32 address = statuses + port * kStatusSize;
    GCPadStatus status = GetStatus(host, port);
    // A new controller only counts after the game's next PADReset.
    if (!status.isConnected || !(enabled & PortBit(port))) {
      enabled &= ~PortBit(port);
      WriteError(cpu, address, kNoController);
      continue;
    }
    motors |= PortBit(port);
    CheckCombo(host, port, &status);
    if (status.button & PAD_GET_ORIGIN) {
      WriteOrigin(cpu, port);
      WriteError(cpu, address, kTransferError);
    } else {
      WriteStatus(cpu, address, port, status);
    }
  }
  Write32(cpu, Small(cpu, s_pad.enabled_ports), enabled);
  cpu->gpr[3] = motors;
  return true;
}

// PADReset and PADRecalibrate look for controllers at the given ports.
bool PadReset(Host &host, CPUState *cpu) {
  if (UseSerialInterface())
    return false;
  const u32 ports = cpu->gpr[3] & kAllPorts;
  u32 enabled = Read32(cpu, Small(cpu, s_pad.enabled_ports)) & ~ports;
  for (u32 port = 0; port < kPorts; ++port) {
    if ((ports & PortBit(port)) && GetStatus(host, port).isConnected) {
      WriteOrigin(cpu, port);
      enabled |= PortBit(port);
    }
  }
  Write32(cpu, Small(cpu, s_pad.enabled_ports), enabled);
  Write32(cpu, Small(cpu, s_pad.pending_ports), 0);
  cpu->gpr[3] = 1;
  return true;
}

bool PadControlMotor(Host &host, CPUState *cpu) {
  if (UseSerialInterface())
    return false;
  const u32 port = cpu->gpr[3];
  if (port < kPorts && (Read32(cpu, Small(cpu, s_pad.enabled_ports)) & PortBit(port))) {
    const bool on =
        (cpu->gpr[4] & 3) == 1 && !(Read8(cpu, kDisabledRumble) & kDisabledRumbleBit);
    host.Rumble(port, on);
  }
  return true;
}

// Part of OSInit. Without its interrupt and its controllers the serial interface
// does nothing.
bool SiInit(Host &host, CPUState *cpu) {
  if (UseSerialInterface())
    return false;
  for (u32 port = 0; port < kPorts; ++port) {
    host.DetachSerialDevice(port);
    s_controllers[port].combo = 0;
  }
  Write32(cpu, Small(cpu, s_pad.sampling_rate), 0);
  return true;
}

// There is nothing to poll, so the rate doesn't matter.
bool SiSetSamplingRate(Host &, CPUState *cpu) {
  if (UseSerialInterface())
    return false;
  Write32(cpu, Small(cpu, s_pad.sampling_rate), std::min<u32>(cpu->gpr[3], 11));
  return true;
}

bool SiRefreshSamplingRate(Host &, CPUState *) { return !UseSerialInterface(); }

bool SiGetType(Host &host, CPUState *cpu) {
  if (UseSerialInterface())
    return false;
  const u32 port = cpu->gpr[3];
  cpu->gpr[3] = port < kPorts && host.PadStatus(port, false).isConnected ? kTypeController
                                                                        : kTypeNoResponse;
  return true;
}

} // namespace

void AddPad(Functions *functions) {
  s_pad = ActiveRegion().pad;
  s_controllers = {};
  functions->insert(functions->end(),
                    {{s_pad.pad_reset, PadReset, "PADReset"},
                     {s_pad.pad_recalibrate, PadReset, "PADRecalibrate"},
                     {s_pad.pad_read, PadRead, "PADRead"},
                     {s_pad.pad_control_motor, PadControlMotor, "PADControlMotor"},
                     {s_pad.si_init, SiInit, "SIInit"},
                     {s_pad.si_get_type, SiGetType, "SIGetType"},
                     {s_pad.si_set_sampling_rate, SiSetSamplingRate, "SISetSamplingRate"},
                     {s_pad.si_refresh_sampling_rate, SiRefreshSamplingRate, "SIRefreshSamplingRate"}});
}

namespace {
constexpr std::size_t kPadRecordSize = 2 + 8 + 1 + 2 + 8;  // 21 bytes per port
void PadPushU16(std::vector<u8> &out, u16 v) {
  out.push_back(static_cast<u8>(v & 0xFFu));
  out.push_back(static_cast<u8>((v >> 8) & 0xFFu));
}
void PadPushU64(std::vector<u8> &out, u64 v) {
  for (int i = 0; i < 8; ++i)
    out.push_back(static_cast<u8>((v >> (8 * i)) & 0xFFu));
}
u16 PadPopU16(const u8 *d, std::size_t &p) {
  const u16 v = static_cast<u16>(d[p]) | static_cast<u16>(static_cast<u16>(d[p + 1]) << 8);
  p += 2;
  return v;
}
u64 PadPopU64(const u8 *d, std::size_t &p) {
  u64 v = 0;
  for (int i = 0; i < 8; ++i)
    v |= static_cast<u64>(d[p + i]) << (8 * i);
  p += 8;
  return v;
}
} // namespace

void SavePadState(std::vector<u8> &out) {
  out.clear();
  out.reserve(kPorts * kPadRecordSize);
  for (const Controller &c : s_controllers) {
    PadPushU16(out, c.origin.button);
    out.push_back(c.origin.stickX);
    out.push_back(c.origin.stickY);
    out.push_back(c.origin.substickX);
    out.push_back(c.origin.substickY);
    out.push_back(c.origin.triggerLeft);
    out.push_back(c.origin.triggerRight);
    out.push_back(c.origin.analogA);
    out.push_back(c.origin.analogB);
    out.push_back(c.origin.isConnected ? 1u : 0u);
    PadPushU16(out, c.combo);
    PadPushU64(out, c.combo_start);
  }
}

bool ValidatePadState(const u8 *data, std::size_t size, std::string *error) {
  if (size != kPorts * kPadRecordSize) {
    if (error) *error = "corrupt pad state length";
    return false;
  }
  for (u32 i = 0; i < kPorts; ++i) {
    if (data[i * kPadRecordSize + 10] > 1u) {
      if (error) *error = "corrupt pad state";
      return false;
    }
  }
  return true;
}

bool LoadPadState(Host &host, const u8 *data, std::size_t size, std::string *error) {
  if (!ValidatePadState(data, size, error))
    return false;
  std::size_t p = 0;
  for (u32 i = 0; i < kPorts; ++i) {
    Controller c{};
    c.origin.button = PadPopU16(data, p);
    c.origin.stickX = data[p++];
    c.origin.stickY = data[p++];
    c.origin.substickX = data[p++];
    c.origin.substickY = data[p++];
    c.origin.triggerLeft = data[p++];
    c.origin.triggerRight = data[p++];
    c.origin.analogA = data[p++];
    c.origin.analogB = data[p++];
    c.origin.isConnected = data[p++] != 0;
    c.combo = PadPopU16(data, p);
    c.combo_start = PadPopU64(data, p);
    s_controllers[i] = c;
    host.Rumble(i, false);
  }
  return true;
}

} // namespace mp7::hle
