// Sound output through Cubeb (output only: no input or capture stream is ever opened,
// so the microphone is never touched), with a small rate correction: guest time follows
// the video pacing and the sound device runs on its own clock, so the queue is kept near
// its target by playing up to 0.5% faster or slower (linear resampling in the device
// callback) instead of dropping or repeating samples. On underrun it plays silence.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "audio_out.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <cubeb/cubeb.h>

#ifdef _WIN32
#include <objbase.h>
#endif

namespace gp7audio {
namespace {

// Cubeb's WASAPI backend wants COM in the multithreaded model on the thread that
// calls it, and the window library may have set up the main thread differently.
// As Dolphin's CubebStream does, every call goes through a thread of its own.
void RunOnComThread(const std::function<void()> &work) {
  std::thread([&work] {
#ifdef _WIN32
    const HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED | COINIT_DISABLE_OLE1DDE);
#endif
    work();
#ifdef _WIN32
    if (result == S_OK || result == S_FALSE)
      CoUninitialize();
#endif
  }).join();
}

class CubebSink final : public AudioSink {
public:
  CubebSink(u32 rate, float gain) : m_rate(rate), m_gain(std::clamp(gain, 0.0f, 1.0f)) {
    m_target = static_cast<int>(rate * kTargetMs / 1000);
    m_ring.resize(static_cast<std::size_t>(rate) * 2);  // 1 s of stereo frames
  }

  bool Open() {
    bool ok = false;
    RunOnComThread([&] {
      if (cubeb_init(&m_context, "MP7 Recomp", nullptr) != CUBEB_OK) {
        std::fprintf(stderr, "[audio] no sound output: cubeb couldn't start\n");
        return;
      }
      cubeb_stream_params params{};
      params.rate = m_rate;
      params.channels = 2;
      params.format = CUBEB_SAMPLE_S16NE;
      params.layout = CUBEB_LAYOUT_STEREO;
      u32 latency = 0;
      if (cubeb_get_min_latency(m_context, &params, &latency) != CUBEB_OK)
        latency = 0;
      latency = std::max<u32>(kBufferFrames, latency);
      // Output only: no input parameters.
      if (cubeb_stream_init(m_context, &m_stream, "MP7 Recomp Audio Output", nullptr, nullptr,
                            nullptr, &params, latency, DataCallback, StateCallback, this) != CUBEB_OK) {
        std::fprintf(stderr, "[audio] no sound output: no playback device (backend %s)\n",
                     cubeb_get_backend_id(m_context));
        return;
      }
      if (cubeb_stream_start(m_stream) != CUBEB_OK) {
        std::fprintf(stderr, "[audio] no sound output: the stream didn't start\n");
        return;
      }
      ok = true;
      u32 stream_latency = 0;
      cubeb_stream_get_latency(m_stream, &stream_latency);
      std::string device = "default device";
      cubeb_device *current = nullptr;
      if (cubeb_stream_get_current_device(m_stream, &current) == CUBEB_OK && current) {
        if (current->output_name && *current->output_name)
          device = current->output_name;
        cubeb_stream_device_destroy(m_stream, current);
      }
      std::fprintf(stderr,
                   "[audio] cubeb: backend %s, device \"%s\", %u Hz 16-bit stereo, buffer %u frames "
                   "(latency %u)\n",
                   cubeb_get_backend_id(m_context), device.c_str(), m_rate, latency, stream_latency);
    });
    if (!ok)
      Close();
    return ok;
  }

  ~CubebSink() override { Close(); }

  void Push(const s16 *left_right, u32 frames) override {
    const std::lock_guard lock(m_mutex);
    if (Queued() > static_cast<u64>(m_target) * 8) {
      // A long stall (loading, a debugger): start over instead of lagging behind.
      m_read = m_write;
      m_frac = 0;
      m_level = static_cast<float>(m_target);
    }
    const std::size_t capacity = m_ring.size() / 2;
    for (u32 i = 0; i < frames; ++i) {
      const std::size_t at = static_cast<std::size_t>(m_write % capacity) * 2;
      m_ring[at] = left_right[2 * i];
      m_ring[at + 1] = left_right[2 * i + 1];
      ++m_write;
    }
    m_level += (static_cast<float>(Queued()) - m_level) * 0.05f;
    const float error = std::clamp((m_level - m_target) / m_target, -1.0f, 1.0f);
    m_ratio = 1.0f + error * kMaxCorrection;
  }

  // At shutdown (GP7AUDIO_LOG): stops the stream, so the count is final.
  void Report() override {
    if (m_stream)
      RunOnComThread([&] { cubeb_stream_stop(m_stream); });
    std::fprintf(stderr,
                 "[audio] cubeb: the device callback consumed %llu frames (%.2f s at %u Hz), "
                 "%llu of them silence (underrun)\n",
                 static_cast<unsigned long long>(m_callback_frames.load()),
                 static_cast<double>(m_callback_frames.load()) / m_rate, m_rate,
                 static_cast<unsigned long long>(m_silent_frames.load()));
  }

private:
  static constexpr int kTargetMs = 60;
  static constexpr float kMaxCorrection = 0.005f;
  static constexpr u32 kBufferFrames = 512;  // about 10 ms, as the emulator's stream

  u64 Queued() const { return m_write - m_read; }

  static long DataCallback(cubeb_stream *, void *user, const void *, void *output, long frames) {
    static_cast<CubebSink *>(user)->Fill(static_cast<s16 *>(output), frames);
    return frames;
  }
  static void StateCallback(cubeb_stream *, void *, cubeb_state) {}

  void Fill(s16 *out, long frames) {
    const std::lock_guard lock(m_mutex);
    const std::size_t capacity = m_ring.size() / 2;
    const auto sample = [&](u64 frame, int channel) {
      return static_cast<float>(m_ring[static_cast<std::size_t>(frame % capacity) * 2 + channel]);
    };
    u64 silent = 0;
    for (long i = 0; i < frames; ++i) {
      if (Queued() < 2) {  // no frame to interpolate towards
        out[2 * i] = out[2 * i + 1] = 0;
        ++silent;
        continue;
      }
      for (int channel = 0; channel < 2; ++channel) {
        const float value = (sample(m_read, channel) +
                             (sample(m_read + 1, channel) - sample(m_read, channel)) * m_frac) *
                            m_gain;
        out[2 * i + channel] = static_cast<s16>(std::clamp(value, -32768.0f, 32767.0f));
      }
      m_frac += m_ratio;
      const u64 whole = static_cast<u64>(m_frac);
      m_read += std::min<u64>(whole, Queued());
      m_frac -= static_cast<float>(whole);
    }
    m_callback_frames += static_cast<u64>(frames);
    m_silent_frames += silent;
  }

  void Close() {
    if (!m_stream && !m_context)
      return;
    RunOnComThread([&] {
      if (m_stream) {
        cubeb_stream_stop(m_stream);
        cubeb_stream_destroy(m_stream);
        m_stream = nullptr;
      }
      if (m_context) {
        cubeb_destroy(m_context);
        m_context = nullptr;
      }
    });
  }

  cubeb *m_context = nullptr;
  cubeb_stream *m_stream = nullptr;
  u32 m_rate;
  float m_gain;
  int m_target;
  std::mutex m_mutex;
  std::vector<s16> m_ring;  // stereo frames; the read and write positions only grow
  u64 m_read = 0, m_write = 0;
  float m_frac = 0;  // position between frame m_read and the next
  float m_ratio = 1.0f;
  float m_level = 0;
  std::atomic<u64> m_callback_frames{0}, m_silent_frames{0};
};

} // namespace

std::unique_ptr<AudioSink> MakeCubebSink(u32 rate, float gain) {
  auto sink = std::make_unique<CubebSink>(rate, gain);
  if (!sink->Open())
    return nullptr;
  return sink;
}

} // namespace gp7audio
