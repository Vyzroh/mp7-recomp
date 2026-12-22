// SPDX-License-Identifier: GPL-2.0-or-later
// Stand-in for Dolphin's input movies, which the native build doesn't have.
#pragma once

#include <string>

#include "Common/CommonTypes.h"

namespace Movie
{
class MovieManager
{
public:
  bool IsRecordingInput() const { return false; }
  bool IsPlayingInput() const { return false; }
  u64 GetCurrentFrame() const { return 0; }
  u64 GetTotalFrames() const { return 0; }
  u64 GetCurrentInputCount() const { return 0; }
  u64 GetTotalInputCount() const { return 0; }
  u64 GetCurrentLagCount() const { return 0; }
  std::string GetInputDisplay() { return {}; }
  std::string GetRTCDisplay() const { return {}; }
  std::string GetRerecords() const { return {}; }
};
}  // namespace Movie
