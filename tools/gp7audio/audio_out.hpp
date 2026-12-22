// Sound output for the native audio path.
#pragma once

#include <memory>

#include "audio_host.hpp"

namespace gp7audio {

// The default playback device through Cubeb at `rate` Hz, 16-bit stereo; output only,
// no capture stream. nullptr (with a line on stderr) when there is no device; the game
// then runs without sound. Prints one line with the backend and device that opened.
std::unique_ptr<AudioSink> MakeCubebSink(u32 rate, float gain);

} // namespace gp7audio
