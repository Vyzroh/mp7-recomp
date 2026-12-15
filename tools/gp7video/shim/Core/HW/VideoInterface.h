// SPDX-License-Identifier: GPL-2.0-or-later
// Stand-in for Dolphin's Core/HW/VideoInterface.h: the values the presenter reads, from the host.
#pragma once

#include "Common/CommonTypes.h"

namespace Core
{
class System;
}

namespace VideoInterface
{
class VideoInterfaceManager
{
public:
  explicit VideoInterfaceManager(Core::System& system) : m_system(system) {}
  VideoInterfaceManager(const VideoInterfaceManager&) = delete;
  VideoInterfaceManager& operator=(const VideoInterfaceManager&) = delete;

  double GetTargetRefreshRate() const;
  u32 GetTargetRefreshRateNumerator() const;
  u32 GetTargetRefreshRateDenominator() const;
  float GetAspectRatio() const;
  // Only used by Dolphin's FIFO player; does nothing here.
  void FakeVIUpdate(u32 xfb_address, u32 fb_width, u32 fb_stride, u32 fb_height);

private:
  Core::System& m_system;
};
}  // namespace VideoInterface
