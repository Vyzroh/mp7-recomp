// Sound output through SDL3, with a small rate correction: guest time follows the
// video pacing and the sound device runs on its own clock, so the queue is kept
// near its target by playing up to 0.5% faster or slower instead of dropping or
// repeating samples. On underrun SDL plays silence.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "audio_out.hpp"

#include <algorithm>
#include <cstdio>

#include <SDL3/SDL.h>

namespace gp7audio {
namespace {

class SdlSink final : public AudioSink {
public:
  SdlSink(SDL_AudioStream *stream, u32 rate) : m_stream(stream), m_rate(rate) {
    m_target = static_cast<int>(rate * 4 * kTargetMs / 1000);
  }
  ~SdlSink() override { SDL_DestroyAudioStream(m_stream); }

  void Push(const s16 *left_right, u32 frames) override {
    const int queued = SDL_GetAudioStreamQueued(m_stream);
    if (queued > m_target * 8) {
      // A long stall (loading, a debugger): start over instead of lagging behind.
      SDL_ClearAudioStream(m_stream);
      m_level = static_cast<float>(m_target);
    }
    SDL_PutAudioStreamData(m_stream, left_right, static_cast<int>(frames * 4));
    m_level += (static_cast<float>(SDL_GetAudioStreamQueued(m_stream)) - m_level) * 0.05f;
    const float error = std::clamp((m_level - m_target) / m_target, -1.0f, 1.0f);
    SDL_SetAudioStreamFrequencyRatio(m_stream, 1.0f + error * kMaxCorrection);
  }

private:
  static constexpr int kTargetMs = 60;
  static constexpr float kMaxCorrection = 0.005f;
  SDL_AudioStream *m_stream;
  u32 m_rate;
  int m_target;
  float m_level = 0;
};

} // namespace

std::unique_ptr<AudioSink> MakeSdlSink(u32 rate, float gain) {
  if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
    std::fprintf(stderr, "[audio] no sound output: %s\n", SDL_GetError());
    return nullptr;
  }
  const SDL_AudioSpec spec{SDL_AUDIO_S16, 2, static_cast<int>(rate)};
  SDL_AudioStream *stream =
      SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
  if (!stream) {
    std::fprintf(stderr, "[audio] no sound output: %s\n", SDL_GetError());
    return nullptr;
  }
  SDL_SetAudioStreamGain(stream, std::clamp(gain, 0.0f, 1.0f));
  SDL_ResumeAudioStreamDevice(stream);
  return std::make_unique<SdlSink>(stream, rate);
}

} // namespace gp7audio
