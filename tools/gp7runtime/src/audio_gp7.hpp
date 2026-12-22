// The audio part (tools/gp7audio) on the native machine: --native-io audio.
#pragma once

#include <filesystem>

#include "core.hpp"
#include "devices.hpp"

namespace gp7 {

// Call before Install(). `output` false: the mixer runs, nothing is played (headless).
void SetAudioMachine(Core &core, Devices &devices, const std::filesystem::path &user,
                     const std::filesystem::path &program_folder, bool output,
                     float gain = 1.0f);  // 0..1, --volume

} // namespace gp7
