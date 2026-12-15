// SPDX-License-Identifier: GPL-2.0-or-later
// Stand-in for Dolphin's Core/Host.h: the two calls VideoCommon makes.
#pragma once

void Host_RequestRenderWindowSize(int width, int height);
void Host_YieldToUI();
