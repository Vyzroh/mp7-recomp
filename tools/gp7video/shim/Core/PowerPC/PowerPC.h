// SPDX-License-Identifier: GPL-2.0-or-later
// Stand-in for Dolphin's Core/PowerPC/PowerPC.h. VideoCommon only prints PC and LR in a log
// message about unknown FIFO opcodes; the native host has no such state, so they are zero.
#pragma once

#include "Common/CommonTypes.h"

namespace PowerPC
{
struct PowerPCState
{
  u32 pc = 0;
  u32 lr = 0;
};
}  // namespace PowerPC

#define LR(ppc_state) (ppc_state).lr
