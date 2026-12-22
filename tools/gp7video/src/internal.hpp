// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "gp7video/video_host.hpp"

namespace gp7video::detail
{
// The host given to Init, or null before Init and after Shutdown.
VideoHost* Host();
void SetHost(VideoHost* host);
void SetStopping(bool stopping);
bool IsStopping();
// Marks the calling thread as the guest (CPU) or GPU thread, for Core::IsCPUThread/IsGPUThread.
void DeclareCpuThread();
void DeclareGpuThread();
bool OnCpuThread();
bool OnGpuThread();
}  // namespace gp7video::detail
