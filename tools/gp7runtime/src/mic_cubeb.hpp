// The GameCube microphone's sound from the PC's default recording device, through
// Cubeb (16-bit mono at the game's rate). Only the native host's --window mode opens
// it; batches and tests never do (they use MP7_MIC_TEST_WAV, see mp7_hle_mic.cpp).
#pragma once

#include <cstdint>
#include <memory>

namespace gp7 {

class MicInput {
public:
  virtual ~MicInput() = default;  // stops and closes the device
};

using MicData = void (*)(void *user, const std::int16_t *samples, long count);

// nullptr (with a line on stderr) when there is no recording device.
std::unique_ptr<MicInput> OpenCubebMic(std::uint32_t rate, std::uint32_t frames, MicData sink, void *user);

} // namespace gp7
