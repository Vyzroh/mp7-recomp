// What a device of the native host (audio, video, the stubs here) gets from the
// machine: guest memory, the one guest clock, interrupts and register windows.
// No emulator types. Everything runs on the guest thread unless it says otherwise.
#pragma once

#include <cstdint>

namespace gp7 {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s64 = std::int64_t;

// PI interrupt cause bits (0xCC003000).
namespace irq {
inline constexpr u32 kPi = 0x1, kResetSwitch = 0x2, kDi = 0x4, kSi = 0x8, kExi = 0x10,
                     kAi = 0x20, kDsp = 0x40, kMemory = 0x80, kVi = 0x100, kPeToken = 0x200,
                     kPeFinish = 0x400, kCp = 0x800, kDebug = 0x1000, kHsp = 0x2000;
// Not an interrupt: the state of the reset button (1 = not pressed).
inline constexpr u32 kResetButtonState = 0x10000;
} // namespace irq

// Fixed save-state IDs for scheduled events (events hold C++ function/object
// pointers that cannot be written directly to a save state). Any scheduled
// event without a registered ID makes saving fail cleanly.
namespace event_id {
inline constexpr u32 kSkip = 0xFFFFFFFFu;  // host-only periodic event (not saved)
inline constexpr u32 kCoreDecrementer = 1;
inline constexpr u32 kViHalfLine = 2;
inline constexpr u32 kDiDone = 3;
inline constexpr u32 kDspAramDone = 4;
inline constexpr u32 kDspAiStart = 5;
inline constexpr u32 kDspAiEnd = 6;
inline constexpr u32 kAudioAiBufferEnd = 7;
inline constexpr u32 kAudioAramDone = 8;
inline constexpr u32 kAudioRaiseLater = 9;
inline constexpr u32 kHleDisc = 10;
inline constexpr u32 kHostResetRelease = 11;
inline constexpr u32 kNullVideoFinish = 12;
inline constexpr u32 kNullVideoToken = 13;
inline constexpr u32 kVideoCpInterrupt = 14;
inline constexpr u32 kVideoSyncGpu = 15;
inline constexpr u32 kVideoSetTokenFinish = 16;
} // namespace event_id

// A window of hardware registers, at its physical address (0x0C00xxxx).
class RegisterWindow {
public:
  virtual ~RegisterWindow() = default;
  // `size` is 1, 2, 4 or 8; values are in guest order (the high byte first).
  virtual u64 Read(u32 physical, u32 size) = 0;
  virtual void Write(u32 physical, u64 value, u32 size) = 0;
};

class Machine {
public:
  virtual ~Machine() = default;

  // Main memory (MEM1), big-endian, for the whole run.
  virtual u8 *Ram() = 0;
  virtual u32 RamSize() = 0;

  // Guest time in CPU cycles since boot. The time base is this / 12. It moves
  // with the cycles the guest code is charged, also while the guest spins.
  virtual u64 Cycles() = 0;
  static constexpr u32 kCyclesPerSecond = 486'000'000;

  // Runs `callback` on the guest thread `cycles` from now (0 = the next safe
  // point). Events at the same time run in the order they were added.
  using Callback = void (*)(void *context, u64 userdata, s64 cycles_late);
  virtual void Schedule(s64 cycles, Callback callback, void *context, u64 userdata) = 0;
  // The same from another thread (the GPU thread); runs at the next safe point
  // after `cycles` from the time it is taken.
  virtual void Post(s64 cycles, Callback callback, void *context, u64 userdata) = 0;
  // Removes the pending events with this callback and context.
  virtual void Cancel(Callback callback, void *context) = 0;
  // Registers a fixed save-state ID for a (callback, context) pair, or
  // event_id::kSkip for a host-only periodic event that should not be saved.
  virtual void RegisterEventId(u32 id, Callback callback, void *context) {
    (void)id;
    (void)callback;
    (void)context;
  }

  // Sets or clears PI cause bits. Delivery, masking and MSR.EE are the machine's.
  virtual void SetInterrupt(u32 cause, bool asserted) = 0;

  // Puts `window` at physical [base, base + size). Later maps win.
  virtual void Map(u32 base, u32 size, RegisterWindow *window) = 0;

  // No host clock anywhere: netplay, replays and tests.
  virtual bool Deterministic() = 0;

  // A device that knows the guest is waiting for it can report that once; the
  // watchdog prints it next to the stuck PC.
  virtual void Note(const char *text) = 0;
};

} // namespace gp7
