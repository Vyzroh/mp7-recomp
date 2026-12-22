// Sound output through Cubeb (output only: no input or capture stream is ever opened,
// so the microphone is never touched). The samples go through a queue of overlapping
// windowed granules, as in Dolphin's AudioCommon::Mixer (MixerFifo, same licence):
// when the game falls behind (a slow scene) the last granules play again with a fade
// instead of silence, which is what made the sound crackle, and a queue that grew too
// long jumps back. A small rate correction (up to 0.5% faster or slower) keeps the
// queue near its target, because guest time follows the video pacing and the sound
// device runs on its own clock.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "audio_out.hpp"

#include <algorithm>
#include <array>
#include <cmath>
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
  CubebSink(u32 rate, float gain) : m_rate(rate), m_gain(std::clamp(gain, 0.0f, 1.0f)) {}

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
    for (u32 i = 0; i < frames; ++i) {
      m_next[m_next_index] = {static_cast<float>(left_right[2 * i]), static_cast<float>(left_right[2 * i + 1])};
      m_next_index = (m_next_index + 1) & kGranuleMask;
      // The granules overlap by half: one goes out every half granule of samples.
      if (m_next_index == 0 || m_next_index == kGranule / 2)
        Enqueue();
    }
    const std::size_t queued = (m_head.load(std::memory_order_relaxed) - m_tail.load(std::memory_order_relaxed)) & kQueueMask;
    m_level += (static_cast<float>(queued) - m_level) * 0.05f;
    const float error = std::clamp((m_level - kTargetGranules) / kTargetGranules, -1.0f, 1.0f);
    m_ratio.store(1.0f + error * kMaxCorrection, std::memory_order_relaxed);
  }

  // At shutdown (GP7AUDIO_LOG): stops the stream, so the count is final.
  void Report() override {
    if (m_stream)
      RunOnComThread([&] { cubeb_stream_stop(m_stream); });
    std::fprintf(stderr,
                 "[audio] cubeb: the device callback consumed %llu frames (%.2f s at %u Hz), "
                 "%llu of them repeated sound to fill a gap (underrun), %llu silence\n",
                 static_cast<unsigned long long>(m_callback_frames.load()),
                 static_cast<double>(m_callback_frames.load()) / m_rate, m_rate,
                 static_cast<unsigned long long>(m_filled_frames.load()),
                 static_cast<unsigned long long>(m_silent_frames.load()));
  }

private:
  struct Stereo {
    float l = 0, r = 0;
    Stereo operator+(const Stereo &o) const { return {l + o.l, r + o.r}; }
    Stereo operator*(float f) const { return {l * f, r * f}; }
  };
  static constexpr std::size_t kGranule = 256;  // as Dolphin's GRANULE_SIZE
  static constexpr std::size_t kGranuleMask = kGranule - 1;
  static constexpr int kFracBits = 32 - 8;      // 8 = log2(kGranule)
  static constexpr std::size_t kQueueSize = 256;
  static constexpr std::size_t kQueueMask = kQueueSize - 1;
  // Half granules (128 frames, 4 ms at 32 kHz): jump back above 80 ms (Dolphin's
  // default AudioBufferSize), aim for about 48 ms.
  static constexpr std::size_t kMaxGranules = 20;
  static constexpr float kTargetGranules = 12.0f;
  static constexpr float kMaxCorrection = 0.005f;
  static constexpr u32 kBufferFrames = 512;  // about 10 ms, as the emulator's stream
  using Granule = std::array<Stereo, kGranule>;

  // Dolphin's GRANULE_WINDOW (Mixer.cpp): a DPSS window convolved with a box, so
  // two granules half a granule apart add up to 1.
  static constexpr std::array<float, kGranule> kWindow = {
      0.0000016272f, 0.0000050749f, 0.0000113187f, 0.0000216492f, 0.0000377350f, 0.0000616906f, 0.0000961509f, 0.0001443499f, 0.0002102045f, 0.0002984010f, 0.0004144844f, 0.0005649486f, 0.0007573262f, 0.0010002765f, 0.0013036694f, 0.0016786636f, 0.0021377783f, 0.0026949534f, 0.0033656000f, 0.0041666352f, 0.0051165029f, 0.0062351752f, 0.0075441359f, 0.0090663409f, 0.0108261579f, 0.0128492811f, 0.0151626215f, 0.0177941726f, 0.0207728499f, 0.0241283062f, 0.0278907219f, 0.0320905724f, 0.0367583739f, 0.0419244083f, 0.0476184323f, 0.0538693708f, 0.0607049996f, 0.0681516192f, 0.0762337261f, 0.0849736833f, 0.0943913952f, 0.1045039915f, 0.1153255250f, 0.1268666867f, 0.1391345431f, 0.1521323012f, 0.1658591025f, 0.1803098534f, 0.1954750915f, 0.2113408944f, 0.2278888303f, 0.2450959552f, 0.2629348550f, 0.2813737361f, 0.3003765625f, 0.3199032396f, 0.3399098438f, 0.3603488941f, 0.3811696664f, 0.4023185434f, 0.4237393998f, 0.4453740162f, 0.4671625177f, 0.4890438330f, 0.5109561670f, 0.5328374823f, 0.5546259838f, 0.5762606002f, 0.5976814566f, 0.6188303336f, 0.6396511059f, 0.6600901562f, 0.6800967604f, 0.6996234375f, 0.7186262639f, 0.7370651450f, 0.7549040448f, 0.7721111697f, 0.7886591056f, 0.8045249085f, 0.8196901466f, 0.8341408975f, 0.8478676988f, 0.8608654569f, 0.8731333133f, 0.8846744750f, 0.8954960085f, 0.9056086048f, 0.9150263167f, 0.9237662739f, 0.9318483808f, 0.9392950004f, 0.9461306292f, 0.9523815677f, 0.9580755917f, 0.9632416261f, 0.9679094276f, 0.9721092781f, 0.9758716938f, 0.9792271501f, 0.9822058274f, 0.9848373785f, 0.9871507189f, 0.9891738421f, 0.9909336591f, 0.9924558641f, 0.9937648248f, 0.9948834971f, 0.9958333648f, 0.9966344000f, 0.9973050466f, 0.9978622217f, 0.9983213364f, 0.9986963306f, 0.9989997235f, 0.9992426738f, 0.9994350514f, 0.9995855156f, 0.9997015990f, 0.9997897955f, 0.9998556501f, 0.9999038491f, 0.9999383094f, 0.9999622650f, 0.9999783508f, 0.9999886813f, 0.9999949251f, 0.9999983728f, 0.9999983728f, 0.9999949251f, 0.9999886813f, 0.9999783508f, 0.9999622650f, 0.9999383094f, 0.9999038491f, 0.9998556501f, 0.9997897955f, 0.9997015990f, 0.9995855156f, 0.9994350514f, 0.9992426738f, 0.9989997235f, 0.9986963306f, 0.9983213364f, 0.9978622217f, 0.9973050466f, 0.9966344000f, 0.9958333648f, 0.9948834971f, 0.9937648248f, 0.9924558641f, 0.9909336591f, 0.9891738421f, 0.9871507189f, 0.9848373785f, 0.9822058274f, 0.9792271501f, 0.9758716938f, 0.9721092781f, 0.9679094276f, 0.9632416261f, 0.9580755917f, 0.9523815677f, 0.9461306292f, 0.9392950004f, 0.9318483808f, 0.9237662739f, 0.9150263167f, 0.9056086048f, 0.8954960085f, 0.8846744750f, 0.8731333133f, 0.8608654569f, 0.8478676988f, 0.8341408975f, 0.8196901466f, 0.8045249085f, 0.7886591056f, 0.7721111697f, 0.7549040448f, 0.7370651450f, 0.7186262639f, 0.6996234375f, 0.6800967604f, 0.6600901562f, 0.6396511059f, 0.6188303336f, 0.5976814566f, 0.5762606002f, 0.5546259838f, 0.5328374823f, 0.5109561670f, 0.4890438330f, 0.4671625177f, 0.4453740162f, 0.4237393998f, 0.4023185434f, 0.3811696664f, 0.3603488941f, 0.3399098438f, 0.3199032396f, 0.3003765625f, 0.2813737361f, 0.2629348550f, 0.2450959552f, 0.2278888303f, 0.2113408944f, 0.1954750915f, 0.1803098534f, 0.1658591025f, 0.1521323012f, 0.1391345431f, 0.1268666867f, 0.1153255250f, 0.1045039915f, 0.0943913952f, 0.0849736833f, 0.0762337261f, 0.0681516192f, 0.0607049996f, 0.0538693708f, 0.0476184323f, 0.0419244083f, 0.0367583739f, 0.0320905724f, 0.0278907219f, 0.0241283062f, 0.0207728499f, 0.0177941726f, 0.0151626215f, 0.0128492811f, 0.0108261579f, 0.0090663409f, 0.0075441359f, 0.0062351752f, 0.0051165029f, 0.0041666352f, 0.0033656000f, 0.0026949534f, 0.0021377783f, 0.0016786636f, 0.0013036694f, 0.0010002765f, 0.0007573262f, 0.0005649486f, 0.0004144844f, 0.0002984010f, 0.0002102045f, 0.0001443499f, 0.0000961509f, 0.0000616906f, 0.0000377350f, 0.0000216492f, 0.0000113187f, 0.0000050749f, 0.0000016272f};

  void Enqueue() {
    const std::size_t head = m_head.load(std::memory_order_acquire);
    const std::size_t next = (head + 1) & kQueueMask;
    if (next == m_tail.load(std::memory_order_acquire))
      return;  // the device stopped taking sound; drop
    const std::size_t start = m_next_index;
    for (std::size_t i = 0; i < kGranule; ++i)
      m_queue[head][i] = m_next[(i + start) & kGranuleMask] * kWindow[i];
    m_head.store(next, std::memory_order_release);
    m_fading.store(false, std::memory_order_relaxed);
    m_looping.store(false, std::memory_order_relaxed);
  }

  // The next granule for the device; true while it fades out (gap filled twice).
  bool Dequeue(Granule *granule) {
    const std::size_t head = m_head.load(std::memory_order_acquire);
    std::size_t tail = m_tail.load(std::memory_order_acquire);
    if (((head - tail) & kQueueMask) > kMaxGranules)
      tail = (head - (kMaxGranules / 2 + 1)) & kQueueMask;  // too far behind: jump
    std::size_t next = (tail + 1) & kQueueMask;
    if (next == head) {
      if (!m_started) {  // nothing played yet
        granule->fill({});
        return false;
      }
      // Empty: play the recent granules again, half the queue back. A second
      // gap in a row fades out.
      next = (head - (kMaxGranules / 2 - 1)) & kQueueMask;
      const bool looping = m_looping.load(std::memory_order_relaxed);
      m_fading.store(looping, std::memory_order_relaxed);
      m_looping.store(true, std::memory_order_relaxed);
    }
    m_started = true;
    *granule = m_queue[tail];
    m_tail.store(next, std::memory_order_release);
    return m_fading.load(std::memory_order_relaxed);
  }

  static long DataCallback(cubeb_stream *, void *user, const void *, void *output, long frames) {
    static_cast<CubebSink *>(user)->Fill(static_cast<s16 *>(output), frames);
    return frames;
  }
  static void StateCallback(cubeb_stream *, void *, cubeb_state) {}

  // Dolphin's MixerFifo::Mix: two granules half a granule apart, read with 6-point
  // Hermite interpolation at the corrected rate.
  void Fill(s16 *out, long frames) {
    constexpr u32 kHalfIndex = 0x80000000u;
    constexpr float kFadeIn = 0.008f, kFadeOut = 0.064f;  // seconds
    const float fade_in = -std::expm1(-1.0f / (m_rate * kFadeIn));
    const float fade_out = -std::expm1(-1.0f / (m_rate * kFadeOut));
    const u32 jump = static_cast<u32>(std::lround(static_cast<double>(1u << kFracBits) *
                                                  m_ratio.load(std::memory_order_relaxed)));
    bool fade = m_fading.load(std::memory_order_relaxed);
    u64 filled = 0, silent = 0;
    for (long n = 0; n < frames; ++n) {
      m_index += jump;
      const u32 front = m_index, back = m_index + kHalfIndex;
      if (front < jump)
        fade = Dequeue(&m_front);
      else if (back < jump)
        fade = Dequeue(&m_back);
      const std::size_t ft = front >> kFracBits, bt = back >> kFracBits;
      const auto at = [&](std::ptrdiff_t k) {
        return m_front[(ft + k) & kGranuleMask] + m_back[(bt + k) & kGranuleMask];
      };
      const float t1 = static_cast<float>(m_index & ((1u << kFracBits) - 1)) / static_cast<float>(1u << kFracBits);
      const float t2 = t1 * t1, t3 = t2 * t1;
      Stereo sample = at(-2) * ((+0.0f + 1.0f * t1 - 2.0f * t2 + 1.0f * t3) / 12.0f) +
                      at(-1) * ((+0.0f - 8.0f * t1 + 15.0f * t2 - 7.0f * t3) / 12.0f) +
                      at(0) * ((+3.0f + 0.0f * t1 - 7.0f * t2 + 4.0f * t3) / 3.0f) +
                      at(1) * ((+0.0f + 2.0f * t1 + 5.0f * t2 - 4.0f * t3) / 3.0f) +
                      at(2) * ((+0.0f - 1.0f * t1 - 6.0f * t2 + 7.0f * t3) / 12.0f) +
                      at(3) * ((+0.0f + 0.0f * t1 + 1.0f * t2 - 1.0f * t3) / 12.0f);
      m_fade += fade ? fade_out * (0.0f - m_fade) : fade_in * (1.0f - m_fade);
      sample = sample * (m_fade * m_gain);
      out[2 * n] = static_cast<s16>(std::clamp(std::lround(sample.l), -32768l, 32767l));
      out[2 * n + 1] = static_cast<s16>(std::clamp(std::lround(sample.r), -32768l, 32767l));
      if (!m_started)
        ++silent;
      else if (m_looping.load(std::memory_order_relaxed))
        ++filled;
    }
    m_callback_frames += static_cast<u64>(frames);
    m_filled_frames += filled;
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
  // Game thread.
  Granule m_next{};
  std::size_t m_next_index = 0;
  float m_level = 0;
  // Shared (one writer each).
  std::array<Granule, kQueueSize> m_queue{};
  std::atomic<std::size_t> m_head{0}, m_tail{0};
  std::atomic<bool> m_fading{false}, m_looping{false};
  std::atomic<float> m_ratio{1.0f};
  // Device callback.
  Granule m_front{}, m_back{};
  u32 m_index = 0;
  float m_fade = 1.0f;
  bool m_started = false;
  std::atomic<u64> m_callback_frames{0}, m_filled_frames{0}, m_silent_frames{0};
};

} // namespace

std::unique_ptr<AudioSink> MakeCubebSink(u32 rate, float gain) {
  auto sink = std::make_unique<CubebSink>(rate, gain);
  if (!sink->Open())
    return nullptr;
  return sink;
}

} // namespace gp7audio
