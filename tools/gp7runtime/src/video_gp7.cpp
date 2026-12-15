// Graphics through the renderer in tools/gp7video: the machine implements its
// gp7video::VideoHost, and the VideoPort forwards to gp7video's VideoCore calls.
// Built when GP7RUNTIME_WITH_GP7VIDEO is on.
#include "video_gp7.hpp"

#include <chrono>
#include <cstdio>
#include <thread>

#include "gp7video/video_core.hpp"
#include "gp7video/video_host.hpp"
#include "window_sdl.hpp"

namespace gp7 {
namespace {

class Gp7VideoHost final : public gp7video::VideoHost {
public:
  explicit Gp7VideoHost(Core &core) : m_core(core), m_start(std::chrono::steady_clock::now()) {}

  std::uint8_t *GuestRam() override { return m_core.Ram(); }
  std::uint32_t GuestRamSize() override { return m_core.RamSize(); }
  void SetInterrupt(std::uint32_t cause, bool asserted) override {
    m_core.SetInterrupt(cause, asserted);
  }
  void ScheduleEvent(std::int64_t cycles, EventCallback callback, void *context,
                     std::uint64_t userdata, bool from_other_thread) override {
    // Same shape of callback as the machine's.
    if (from_other_thread)
      m_core.Post(cycles, callback, context, userdata);
    else
      m_core.Schedule(cycles, callback, context, userdata);
  }
  void ForceSafePoint() override {}  // the machine checks events after every dispatch
  std::uint64_t GuestTicks() override { return m_core.Cycles(); }
  std::uint32_t TicksPerSecond() override { return Machine::kCyclesPerSecond; }
  TimePoint HostTimeForTicks(std::int64_t ticks) override {
    return m_start + std::chrono::nanoseconds(ticks * 1000 / (Machine::kCyclesPerSecond / 1'000'000));
  }
  void SleepUntil(TimePoint time) override {
    if (!m_core.Deterministic())
      std::this_thread::sleep_until(time);
  }
  float ViAspectRatio() override { return 4.0f / 3.0f; }
  std::uint32_t ViRefreshNumerator() override { return 60000; }
  std::uint32_t ViRefreshDenominator() override { return 1001; }

private:
  Core &m_core;
  TimePoint m_start;
};

class Gp7VideoPort final : public VideoPort {
public:
  explicit Gp7VideoPort(Core &core) : m_core(core), m_host(core) {}
  ~Gp7VideoPort() override {
    if (gp7video::IsInitialized())
      gp7video::Shutdown();
  }
  bool Init(const std::string &backend, Window *window, bool gpu_thread) {
    gp7video::InitOptions options;
    options.backend = backend;
    if (window) {
      const std::string kind = window->Kind();
      options.window = kind == "win32"   ? gp7video::WindowKind::Win32 :
                       kind == "x11"     ? gp7video::WindowKind::X11 :
                       kind == "wayland" ? gp7video::WindowKind::Wayland :
                                           gp7video::WindowKind::MacOS;
      options.display_connection = window->DisplayConnection();
      options.render_window = window->NativeHandle();
      options.render_surface = window->NativeHandle();
    }
    options.dual_core = gpu_thread;
    if (!gp7video::Init(m_host, options))
      return false;
    if (gpu_thread)  // lets the GPU thread sleep when idle, about 1000 times a second
      m_core.Schedule(Machine::kCyclesPerSecond / 1000, AllowSleep, &m_core, 0);
    return true;
  }

  void PipeWrite(u64 value, u32 size) override { gp7video::PipeWrite(value, size); }
  bool PipeHasData() override { return gp7video::PipeHasData(); }
  void PipeReset() override { gp7video::PipeReset(); }
  u64 Read(u32 physical, u32 size) override {
    return gp7video::IsVideoRegister(physical) ? gp7video::ReadRegister(physical, size) : 0;
  }
  void Write(u32 physical, u64 value, u32 size) override {
    if (gp7video::IsVideoRegister(physical))
      gp7video::WriteRegister(physical, static_cast<u32>(value), size);
  }
  void OutputXfb(u32 xfb, u32 width, u32 stride, u32 height) override {
    gp7video::OutputXfb(xfb, width, stride, height, m_host.GuestTicks());
  }
  void EndOfField() override { gp7video::EndOfField(); }

private:
  static void AllowSleep(void *context, u64, s64 late) {
    gp7video::GpuMaySleep();
    static_cast<Core *>(context)->Schedule(Machine::kCyclesPerSecond / 1000 - late, AllowSleep,
                                           context, 0);
  }
  Core &m_core;
  Gp7VideoHost m_host;
};

} // namespace

std::unique_ptr<VideoPort> MakeGp7Video(Core &core, const std::string &backend, Window *window,
                                        bool gpu_thread) {
  auto port = std::make_unique<Gp7VideoPort>(core);
  if (!port->Init(backend, window, gpu_thread)) {
    std::fprintf(stderr, "[native] the renderer (%s) didn't start\n", backend.c_str());
    return nullptr;
  }
  return port;
}

} // namespace gp7
