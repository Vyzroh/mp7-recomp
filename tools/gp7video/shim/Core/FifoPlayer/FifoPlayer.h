// SPDX-License-Identifier: GPL-2.0-or-later
// Stand-in for Dolphin's FIFO player, which the native build doesn't have.
#pragma once

#include "Core/FifoPlayer/FifoDataFile.h"

// Always false: no FIFO log playback.
extern bool IsPlayingBackFifologWithBrokenEFBCopies;

class FifoPlayer
{
public:
  bool IsPlaying() const { return false; }
  bool IsRunningWithFakeVideoInterfaceUpdates() const { return false; }
};
