#pragma once

#include <memory>
#include <string>

#include "core.hpp"

namespace gp7 {

// The renderer of tools/gp7video behind a VideoPort; nullptr if it doesn't start.
// `backend`: "Null", "Vulkan", "D3D12" or "D3D".
// `window` (may be null: headless) is the surface to draw into.
class Window;
// `gpu_thread`: the GPU runs on its own thread, as the runner's dual-core mode
// (faster, not deterministic); otherwise on the guest thread.
std::unique_ptr<VideoPort> MakeGp7Video(Core &core, const std::string &backend, Window *window,
                                        bool gpu_thread);

} // namespace gp7
