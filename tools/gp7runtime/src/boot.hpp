#pragma once

#include <filesystem>

#include "core.hpp"

namespace gp7 {

// Loads the game from an extracted folder (sys/, files/) into `core`, with the
// time base at `time_base` ticks. False, with a line on stderr, if it can't.
bool Boot(Core &core, const std::filesystem::path &game, u64 time_base);

} // namespace gp7
