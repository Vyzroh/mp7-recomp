// Sound output for the native audio path.
#pragma once

#include <memory>

#include "audio_host.hpp"

namespace gp7audio {

// The default playback device at `rate` Hz, 16-bit stereo. nullptr (with a line on
// stderr) when there is no device; the game then runs without sound.
std::unique_ptr<AudioSink> MakeSdlSink(u32 rate, float gain);

} // namespace gp7audio
