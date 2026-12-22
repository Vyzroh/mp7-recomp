// SPDX-License-Identifier: GPL-2.0-or-later
// Stand-in for Dolphin's Core/Config/SYSCONFSettings.h: only the widescreen flag, which the
// widescreen heuristic reads. Same section and key as Dolphin's.
#pragma once

#include "Common/Config/Config.h"

namespace Config
{
extern const Info<bool> SYSCONF_WIDESCREEN;
}
