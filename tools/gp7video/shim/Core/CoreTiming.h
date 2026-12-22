// SPDX-License-Identifier: GPL-2.0-or-later
// Stand-in for Dolphin's Core/CoreTiming.h. Events go to gp7video::VideoHost::ScheduleEvent.
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "Common/CommonTypes.h"
#include "Common/Functional.h"

namespace Core
{
class System;
}

namespace CoreTiming
{
using TimedCallback =
    Common::MoveOnlyFunction<void(Core::System& system, u64 userdata, s64 cyclesLate)>;

struct EventType
{
  TimedCallback callback;
  const std::string* name;
};

enum class FromThread
{
  CPU,
  NON_CPU,
  ANY
};

class CoreTimingManager
{
public:
  explicit CoreTimingManager(Core::System& system);
  ~CoreTimingManager();
  CoreTimingManager(const CoreTimingManager&) = delete;
  CoreTimingManager& operator=(const CoreTimingManager&) = delete;

  u64 GetTicks() const;
  TimePoint GetTargetHostTime(s64 target_cycle);

  EventType* RegisterEvent(const std::string& name, TimedCallback callback);
  void ScheduleEvent(s64 cycles_into_future, EventType* event_type, u64 userdata = 0,
                     FromThread from = FromThread::CPU);
  void ForceExceptionCheck(s64 cycles);
  void SleepUntil(TimePoint time_point);
  bool UseSyncOnSkipIdle() const;

private:
  struct Registered
  {
    std::string name;
    EventType type;
  };

  Core::System& m_system;
  std::vector<std::unique_ptr<Registered>> m_events;
};
}  // namespace CoreTiming
