// SPDX-License-Identifier: GPL-2.0-or-later
// Stand-in for Dolphin's FIFO recorder. The native build doesn't record FIFO logs, and
// OpcodeDecoder::g_record_fifo_data stays false, so these are never reached.
#pragma once

#include "Common/CommonTypes.h"
#include "Core/FifoPlayer/FifoDataFile.h"

class FifoRecorder
{
public:
  bool IsRecording() const { return false; }
  void WriteGPCommand(const u8*, u32) {}
  void UseMemory(u32, u32, MemoryUpdate::Type, bool = false) {}
};
