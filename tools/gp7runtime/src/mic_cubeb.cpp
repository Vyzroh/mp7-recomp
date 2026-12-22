#include "mic_cubeb.hpp"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <thread>

#include <cubeb/cubeb.h>

#ifdef _WIN32
#include <objbase.h>
#endif

namespace gp7 {
namespace {

// Cubeb's WASAPI backend wants COM in the multithreaded model on the calling
// thread; as in gp7audio's output, every call runs on a thread of its own.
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

class CubebMic final : public MicInput {
public:
  CubebMic(MicData sink, void *user) : m_sink(sink), m_user(user) {}

  bool Open(std::uint32_t rate, std::uint32_t frames) {
    bool ok = false;
    RunOnComThread([&] {
      if (cubeb_init(&m_context, "MP7 Recomp Microphone", nullptr) != CUBEB_OK) {
        m_context = nullptr;
        std::fprintf(stderr, "[mic] no microphone: cubeb couldn't start\n");
        return;
      }
      cubeb_stream_params params{};
      params.format = CUBEB_SAMPLE_S16LE;
      params.rate = rate;
      params.channels = 1;
      params.layout = CUBEB_LAYOUT_MONO;
      std::uint32_t latency = 0;
      if (cubeb_get_min_latency(m_context, &params, &latency) != CUBEB_OK)
        latency = 0;
      // Input only: no output parameters.
      if (cubeb_stream_init(m_context, &m_stream, "MP7 Recomp Microphone", nullptr, &params, nullptr,
                            nullptr, std::max(frames, latency), DataCallback, StateCallback,
                            this) != CUBEB_OK) {
        m_stream = nullptr;
        std::fprintf(stderr, "[mic] no microphone: no recording device (backend %s)\n",
                     cubeb_get_backend_id(m_context));
        return;
      }
      if (cubeb_stream_start(m_stream) != CUBEB_OK) {
        std::fprintf(stderr, "[mic] no microphone: the recording stream didn't start\n");
        return;
      }
      std::fprintf(stderr, "[mic] cubeb: backend %s, default recording device, %u Hz mono\n",
                   cubeb_get_backend_id(m_context), rate);
      ok = true;
    });
    return ok;
  }

  ~CubebMic() override {
    if (!m_stream && !m_context)
      return;
    RunOnComThread([&] {
      if (m_stream) {
        cubeb_stream_stop(m_stream);
        cubeb_stream_destroy(m_stream);
      }
      if (m_context)
        cubeb_destroy(m_context);
    });
  }

private:
  static long DataCallback(cubeb_stream *, void *user, const void *input, void *, long count) {
    auto *self = static_cast<CubebMic *>(user);
    if (input && count > 0)
      self->m_sink(self->m_user, static_cast<const std::int16_t *>(input), count);
    return count;
  }
  static void StateCallback(cubeb_stream *, void *, cubeb_state) {}

  MicData m_sink;
  void *m_user;
  cubeb *m_context = nullptr;
  cubeb_stream *m_stream = nullptr;
};

} // namespace

std::unique_ptr<MicInput> OpenCubebMic(std::uint32_t rate, std::uint32_t frames, MicData sink, void *user) {
  auto mic = std::make_unique<CubebMic>(sink, user);
  if (!mic->Open(rate, frames))
    return nullptr;
  return mic;
}

} // namespace gp7
