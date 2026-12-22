// SPDX-License-Identifier: GPL-2.0-or-later
// Stand-in for Dolphin's Core/HW/SystemTimers.h.
#pragma once

#include "Common/CommonTypes.h"

namespace Core
{
class System;
}

namespace SystemTimers
{
class SystemTimersManager
{
public:
  explicit SystemTimersManager(Core::System& system) : m_system(system) {}
  SystemTimersManager(const SystemTimersManager&) = delete;
  SystemTimersManager& operator=(const SystemTimersManager&) = delete;

  u32 GetTicksPerSecond() const;
  double GetEstimatedEmulationPerformance() const;

private:
  Core::System& m_system;
};
}  // namespace SystemTimers
