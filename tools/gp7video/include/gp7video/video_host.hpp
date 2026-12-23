// SPDX-License-Identifier: GPL-2.0-or-later
// What the native host must give the video library. No Dolphin types here, so the
// host (tools/gp7runtime) can implement it without including VideoCommon.
#pragma once

#include <chrono>
#include <cstdint>
#include <string_view>

namespace gp7video
{
// Bits of the PI interrupt cause register that the video library raises.
inline constexpr std::uint32_t kIntPeToken = 0x200;
inline constexpr std::uint32_t kIntPeFinish = 0x400;
inline constexpr std::uint32_t kIntCp = 0x800;

class VideoHost
{
public:
  using TimePoint = std::chrono::steady_clock::time_point;
  // Runs on the guest (CPU) thread. `cycles_late` is how far past the requested time it ran.
  using EventCallback = void (*)(void* context, std::uint64_t userdata, std::int64_t cycles_late);

  virtual ~VideoHost() = default;

  // Guest MEM1 in guest (big-endian) byte order. Valid for the whole run.
  virtual std::uint8_t* GuestRam() = 0;
  virtual std::uint32_t GuestRamSize() = 0;

  // Sets or clears bits in the PI interrupt cause register. May be called on the guest thread
  // only (the library defers GPU-thread work through ScheduleEvent first).
  virtual void SetInterrupt(std::uint32_t cause_mask, bool asserted) = 0;

  // Calls `callback` on the guest thread at a safe point `cycles` CPU cycles from now (0 = next
  // safe point). `from_other_thread` is true when called from the GPU thread; the host must then
  // queue the event thread-safely. Events with the same time run in the order they were added.
  virtual void ScheduleEvent(std::int64_t cycles, EventCallback callback, void* context,
                             std::uint64_t userdata, bool from_other_thread) = 0;
  // Notifies the host of a named CoreTiming event (used to assign fixed save-state IDs).
  virtual void RegisterEventName(const char* /*name*/, EventCallback /*callback*/,
                                 void* /*context*/)
  {
  }
  // Asks the guest thread to reach a safe point soon (a new event may be due).
  virtual void ForceSafePoint() = 0;

  // Guest time base in CPU cycles (486 MHz on GameCube).
  virtual std::uint64_t GuestTicks() = 0;
  virtual std::uint32_t TicksPerSecond() = 0;
  // Host time at which guest tick `ticks` should be shown, for frame pacing.
  virtual TimePoint HostTimeForTicks(std::int64_t ticks) = 0;
  virtual void SleepUntil(TimePoint time) = 0;
  // Ratio of real to target speed, for statistics only.
  virtual double EstimatedSpeed() { return 1.0; }
  // True when idle skipping should first let the GPU finish (SyncOnSkipIdle).
  virtual bool SyncOnSkipIdle() { return true; }

  // Video interface values for the presenter.
  virtual float ViAspectRatio() = 0;
  virtual std::uint32_t ViRefreshNumerator() = 0;
  virtual std::uint32_t ViRefreshDenominator() = 0;

  // Called on the guest thread when a PE finish interrupt was raised (end of a frame).
  virtual void FrameDone() {}
  // The renderer asks for a window size (auto-size option).
  virtual void RequestWindowSize(int /*width*/, int /*height*/) {}
  // An on-screen or log message from the renderer.
  virtual void ShowMessage(std::string_view /*text*/, int /*duration_ms*/) {}
  // Lets the UI thread breathe while the GPU thread waits for a pause.
  virtual void YieldToUi() {}
  // False while the host is starting or stopping.
  virtual bool IsRunning() { return true; }
};
}  // namespace gp7video
