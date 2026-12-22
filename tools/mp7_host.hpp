// What the native replacements for the console library need from the program
// that runs the game.
//
// Two programs implement it: the runner on the emulator core (mp7_hle.cpp) and
// the native host (tools/gp7runtime). The handlers in mp7_hle_*.cpp see only this
// interface, so they work the same on both. Nothing here may include the
// emulator's core headers.
#pragma once

#include "core/cpu.h"  // CPUState and the integer types of the generated code
#include "InputCommon/GCPadStatus.h"  // a plain struct, no code
#include "mp7_hle_options.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>
#include <vector>

namespace mp7::host {

// Interrupt causes of the processor interface, as the console numbers them.
enum class Interrupt : u32 {
  DI = 0x00000004,
};

class Host {
public:
  using EventCallback = void (*)(Host &host);
  // Microphone samples, 16-bit mono at the requested rate. Called on a thread of
  // the host's sound input.
  using MicSink = void (*)(void *user, const s16 *samples, long count);
  using FlashId = std::array<u8, 12>;

  virtual ~Host() = default;

  // Guest memory outside a handler call (events have no CPUState).
  virtual u8 *Ram() = 0;
  virtual u32 RamSize() = 0;

  // Guest time, in processor cycles.
  virtual u64 Ticks() = 0;
  virtual u32 TicksPerSecond() = 0;
  // Waits until the wall clock has reached the guest time, so input is fresh.
  virtual void Throttle() = 0;

  // One registration per name. Schedule adds an occurrence; Remove takes away
  // every pending one. Callbacks run on the CPU thread between guest code.
  virtual int RegisterEvent(const char *name, EventCallback callback) = 0;
  virtual void ScheduleEvent(int event, s64 cycles_from_now) = 0;
  virtual void RemoveEvent(int event) = 0;

  virtual void SetInterrupt(Interrupt cause, bool pending) = 0;
  // The console's reset button, pressed and released.
  virtual void TapResetButton() = 0;
  // The main executable was written to guest memory again.
  virtual void ExecutableReloaded() = 0;

  // Controllers.
  virtual bool NetplayActive() = 0;
  // Whether the pad library must keep its serial-interface code (the emulator's
  // netplay counts its input delay in polls of it). A host whose netplay feeds
  // the pads itself (the native host) answers false.
  virtual bool PadsThroughSerialInterface() { return NetplayActive(); }
  virtual void UpdateInput() = 0;
  // With_replay applies a recorded input movie, if one plays.
  virtual GCPadStatus PadStatus(u32 port, bool with_replay) = 0;
  virtual void Rumble(u32 port, bool on) = 0;
  // Takes the emulated device off a serial port. Nothing to do without one.
  virtual void DetachSerialDevice(u32 port) = 0;

  // Microphone in slot B.
  virtual bool MicrophoneInSlotB() = 0;
  virtual bool MicButton(u32 slot) = 0;
  // False if the host has no sound input at all.
  virtual bool OpenMic(u32 rate, u32 frames, MicSink sink, void *user) = 0;
  virtual void CloseMic() = 0;

  // Memory card in slot A.
  virtual bool SlotAIsGciFolder() = 0;
  // True if the host emulates the card hardware (EXI, DSP card ucode), so the
  // library's own unlock works for a card that is not a folder.
  virtual bool EmulatesCardHardware() { return false; }
  virtual std::string GciFolder() = 0;  // ends with a slash
  virtual int MemoryCardSizeSetting() = 0;  // 0..4, anything else is the largest
  virtual bool SaveDataWritable() = 0;
  virtual bool GciFolderCurrentGameOnly() = 0;
  virtual FlashId CardFlashId() = 0;
  // Called once per run before the first card write/delete/format.
  virtual void BackupSavesBeforeWrite() {}

  // The 64 bytes of settings memory after the clock's 4 bytes.
  virtual u8 *SramSettings() = 0;
  // Called after guest code writes settings memory (for atomic write-back).
  virtual void OnSramWritten() {}
};

inline Host *&CurrentPointer() {
  static Host *host = nullptr;
  return host;
}
inline Host &Current() { return *CurrentPointer(); }
inline void SetCurrent(Host *host) { CurrentPointer() = host; }

// The guest functions that a host function can replace.
using Handler = bool (*)(Host &host, CPUState *cpu);
struct Function {
  u32 address;
  Handler handler;
  const char *name;
};

// A part outside tools/ adds its handlers here, before the options are parsed
// (for example from a static PartRegistrar). It is on when --native-io names it.
using AddFunctions = void (*)(std::vector<Function> *functions);
struct Part {
  std::string name;
  AddFunctions add;
};
inline std::vector<Part> &ExtraParts() {
  static std::vector<Part> parts;
  return parts;
}
inline void RegisterPart(const char *name, AddFunctions add) {
  ExtraParts().push_back({name, add});
  hle::ExtraPartNames().emplace_back(name);
}
struct PartRegistrar {
  PartRegistrar(const char *name, AddFunctions add) { RegisterPart(name, add); }
};
// Adds the functions of the extra parts that `names` turns on.
inline void AddExtraParts(const std::vector<std::string> &names,
                          std::vector<Function> *functions) {
  for (const std::string &name : names) {
    for (const Part &part : ExtraParts()) {
      if (part.name == name)
        part.add(functions);
    }
  }
}

class Registry {
public:
  // Each replaced call costs this much guest time, so that guest loops waiting
  // for something make progress.
  static constexpr s64 kCyclesPerCall = 100;

  static void Configure(std::vector<Function> functions) {
    auto &entries = Entries();
    entries.clear();
    for (const Function &function : functions)
      entries.push_back({function, 0, 0});
    std::sort(entries.begin(), entries.end(), [](const Entry &left, const Entry &right) {
      return left.function.address < right.function.address;
    });
  }
  static bool IsConfigured() { return !Entries().empty(); }

  // Asked by the generated code at every listed address. Either changes nothing
  // and returns 0, and the guest's own code runs, or does the work, sets cpu->pc
  // and returns 1. cpu->pc is already cpu->lr when the handler starts.
  static int Call(CPUState *cpu, u32 address) {
    auto &entries = Entries();
    const auto entry = std::lower_bound(
        entries.begin(), entries.end(), address,
        [](const Entry &left, u32 right) { return left.function.address < right; });
    if (entry == entries.end() || entry->function.address != address)
      return 0;
    ++entry->calls;
    cpu->pc = cpu->lr;
    if (!entry->function.handler(Current(), cpu)) {
      cpu->pc = address;
      return 0;
    }
    ++entry->handled;
    cpu->downcount -= kCyclesPerCall;
    return 1;
  }

  static void PrintStats() {
    for (const Entry &entry : Entries()) {
      if (entry.calls) {
        std::fprintf(stderr, "[hle] %s: %llu of %llu calls replaced\n", entry.function.name,
                     static_cast<unsigned long long>(entry.handled),
                     static_cast<unsigned long long>(entry.calls));
      }
    }
  }

private:
  struct Entry {
    Function function;
    u64 calls;
    u64 handled;
  };
  static std::vector<Entry> &Entries() {
    static std::vector<Entry> entries;
    return entries;
  }
};

} // namespace mp7::host
