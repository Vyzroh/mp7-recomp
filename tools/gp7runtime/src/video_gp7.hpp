#pragma once

#include <filesystem>
#include <memory>
#include <string>

#include "core.hpp"
#include "video_options.hpp"

namespace gp7 {

// The renderer of tools/gp7video behind a VideoPort; nullptr if it doesn't start.
// `backend`: "Null", "Vulkan", "D3D12", "D3D" or "Metal".
// `window` (may be null: headless) is the surface to draw into.
class Window;
// `gpu_thread`: the GPU runs on its own thread, as the runner's dual-core mode
// (faster, not deterministic); otherwise on the guest thread. `user_dir`, when
// set, holds the renderer's shader caches (one per run instead of the working folder).
// `graphics`: config.ini's other [Video] options (video_options.hpp).
std::unique_ptr<VideoPort> MakeGp7Video(Core &core, const std::string &backend, Window *window,
                                        bool gpu_thread, const std::filesystem::path &user_dir = {},
                                        const std::string &aspect = "auto",
                                        bool fps_overlay = false,
                                        const VideoOptions &graphics = {});

// --precompile-shaders: starts the renderer without a window or game, compiles every pipeline
// the caches in <user_dir>/Cache know (after merging the shader seed, SetShaderSeed), writes the
// caches and stops. Prints `progress <0-1> <text>` lines as setup does. 0 on success.
int PrecompileShaders(const std::string &backend, const std::filesystem::path &user_dir,
                      const std::string &aspect, const VideoOptions &graphics);

} // namespace gp7
