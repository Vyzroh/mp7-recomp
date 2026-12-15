// SPDX-License-Identifier: GPL-2.0-or-later
// Stand-in for Dolphin's Core/Core.h: only the calls VideoCommon makes.
#pragma once

#include <functional>
#include <string>

#include "Common/HookableEvent.h"

namespace Core
{
class System;

enum class State
{
  Uninitialized,
  Paused,
  Running,
  Stopping,
  Starting,
};

bool GetIsThrottlerTempDisabled();
bool IsRunning(Core::System& system);
bool IsRunningOrStarting(Core::System& system);
bool IsUninitialized(Core::System& system);
State GetState(Core::System& system);
bool IsCPUThread();
bool IsGPUThread();
void DisplayMessage(std::string message, int time_in_ms);
void FrameUpdateOnCPUThread();

using StateChangedCallbackFunc = std::function<void(Core::State)>;
[[nodiscard]] Common::EventHook AddOnStateChangedCallback(StateChangedCallbackFunc callback);
}  // namespace Core
