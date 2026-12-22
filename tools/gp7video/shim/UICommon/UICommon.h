// SPDX-License-Identifier: GPL-2.0-or-later
// Stand-in for the one UICommon helper VideoCommon's asset code uses.
#pragma once

#include <string>

#include "Common/CommonTypes.h"

namespace UICommon
{
std::string FormatSize(u64 bytes, int decimals = 2);
}
