#pragma once

#include <filesystem>

#include "core.hpp"

namespace gp7 {

// Loads the game from an extracted folder (sys/, files/) into `core`, with the
// time base at `time_base` ticks. `tv_mode` overrides 0x800000CC (0=NTSC, 1=PAL,
// 5=EURGB60); ~0u uses mp7::ActiveRegion().boot.default_tv_mode.
bool Boot(Core &core, const std::filesystem::path &game, u64 time_base, u32 tv_mode = ~0u);

} // namespace gp7
