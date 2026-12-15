// SPDX-License-Identifier: GPL-2.0-or-later
// Stand-in for Dolphin's Core/FifoPlayer/FifoDataFile.h: only the type VideoCommon names.
#pragma once

#include "Common/CommonTypes.h"
#include "VideoCommon/XFMemory.h"

struct MemoryUpdate
{
  enum class Type : u8
  {
    TextureMap = 0x01,
    XFData = 0x02,
    VertexStream = 0x04,
    TMEM = 0x08,
  };
};
