// Graphics through the renderer in tools/gp7video: the machine implements its
// gp7video::VideoHost, and the VideoPort forwards to gp7video's VideoCore calls.
// Built when GP7RUNTIME_WITH_GP7VIDEO is on.
#include "video_gp7.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <filesystem>
#include <thread>

#include "gp7video/video_core.hpp"
#include "gp7video/video_host.hpp"
#include "mp7_region.hpp"
#include "precise_sleep.hpp"
#include "save_paths.hpp"
#include "shader_cache.hpp"
#include "thread_placement.hpp"
#include "window_sdl.hpp"

namespace gp7 {
namespace {

class Gp7VideoHost final : public gp7video::VideoHost {
public:
  explicit Gp7VideoHost(Core &core) : m_core(core) {}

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
  void RegisterEventName(const char *name, EventCallback callback, void *context) override {
    if (!name)
      return;
    const std::string_view sv(name);
    if (sv == "CPInterrupt")
      m_core.RegisterEventId(event_id::kVideoCpInterrupt, callback, context);
    else if (sv == "SyncGPUCallback")
      m_core.RegisterEventId(event_id::kVideoSyncGpu, callback, context);
    else if (sv == "SetTokenFinish")
      m_core.RegisterEventId(event_id::kVideoSetTokenFinish, callback, context);
  }
  void ForceSafePoint() override {}  // the machine checks events after every dispatch
  std::uint64_t GuestTicks() override { return m_core.Cycles(); }
  std::uint32_t TicksPerSecond() override { return Machine::kCyclesPerSecond; }
  TimePoint HostTimeForTicks(std::int64_t ticks) override {
    if (!m_core.Pacing())
      return std::chrono::steady_clock::now();
    // The present waits on the GPU thread, and the FIFO work queued after the swap
    // (the guest's next field) waits behind it. `ticks` is the VI field the frame goes
    // out at; the guest reaches it early in its slot and its pacing then sleeps until
    // the same host time, so presenting at that time costs the GPU no time the guest
    // could use. One field later (GP7_PRESENT_DELAY_FIELDS=1, the old default) kept
    // the GPU asleep through the guest's next field: MP7 waits for draw done in every
    // frame (Hu3DExec), so guest code and GPU work then ran one after the other.
    static const u64 delay = [] {
      const char *s = std::getenv("GP7_PRESENT_DELAY_FIELDS");
      const long fields = s && *s ? std::strtol(s, nullptr, 10) : 0;
      return static_cast<u64>(fields > 0 && fields <= 4 ? fields : 0) *
             (mp7::ActiveRegion().pal ? Machine::kCyclesPerSecond / 50
                                      : Machine::kCyclesPerSecond * 1001ull / 60000ull);
    }();
    return m_core.HostTimeForCycles(static_cast<u64>(ticks) + delay);
  }
  void SetVsync(bool vsync) { m_vsync = vsync; }
  void SleepUntil(TimePoint time) override {
    // With VSync on, PresentBackbuffer() synchronises to vblank; sleeping the GPU thread
    // to guest time right before PresentBackbuffer() double-waits and can push presents
    // past vblank, halving 60 Hz to 30 Hz and stalling MP7's per-frame GPU sync.
    if (!m_core.Pacing() || m_vsync)
      return;
    const auto now = std::chrono::steady_clock::now();
    if (time > now && time <= now + std::chrono::milliseconds(100))
      PreciseSleepUntil(time);
  }
  float ViAspectRatio() override { return 4.0f / 3.0f; }
  // The European game runs at 50 fields a second, the others at 59.94.
  std::uint32_t ViRefreshNumerator() override { return mp7::ActiveRegion().pal ? 50 : 60000; }
  std::uint32_t ViRefreshDenominator() override { return mp7::ActiveRegion().pal ? 1 : 1001; }

private:
  Core &m_core;
  bool m_vsync = false;
};

class Gp7VideoPort final : public VideoPort {
public:
  explicit Gp7VideoPort(Core &core) : m_core(core), m_host(core) {}
  ~Gp7VideoPort() override {
    m_core.SetIdleHook(nullptr, nullptr);
    m_core.Cancel(AllowSleep, &m_core);
    if (gp7video::IsInitialized())
      gp7video::Shutdown();
  }
  bool Init(const std::string &backend, Window *window, bool gpu_thread,
            const std::filesystem::path &user_dir, const std::string &aspect, bool fps_overlay,
            const VideoOptions &graphics) {
    gp7video::InitOptions options;
    options.performance_overlay = fps_overlay;
    options.backend = backend;
    options.aspect = aspect;
    options.efb_scale = graphics.efb_scale;
    options.msaa = graphics.msaa;
    options.ssaa = graphics.ssaa;
    options.anisotropy_log2 = graphics.anisotropy_log2;
    options.scaling_filter = graphics.scaling_filter;
    options.vsync = graphics.vsync;
    options.frame_rate_cap = graphics.frame_rate_cap;
    options.shader_mode = graphics.shader_mode;
    options.gpu = graphics.gpu;
    options.gpu_source = graphics.gpu_source;
    if (!user_dir.empty()) {
      // The renderer's user folder is the host's, so its shader caches land in
      // <user>/Cache/Shaders, where the launcher's "Clear Shader Cache" looks.
      const std::filesystem::path user = std::filesystem::absolute(user_dir);
      std::error_code ec;  // the renderer creates only the last folder of its cache path
      std::filesystem::create_directories(user / "Cache" / "Shaders", ec);
      options.user_dir = PathToUtf8(user) + "/";
      // The seed's pipelines are compiled with the known ones before the game starts.
      MergeShaderSeed(ShaderSeed(), user);
    }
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
    options.on_gpu_thread_start = [] { PlaceThisThread(ThreadRole::Gpu); };
    m_host.SetVsync(graphics.vsync);
    if (!gp7video::Init(m_host, options))
      return false;
    {
      const gp7video::ShaderCacheInfo info = gp7video::GetShaderCacheInfo();
      std::printf("[diag] gpu in use: %s | %s\n", info.device.empty() ? "unknown" : info.device.c_str(),
                  info.backend.c_str());
    }
    if (!user_dir.empty())
      UpdateShaderStamp(std::filesystem::absolute(user_dir), gp7video::GetShaderCacheInfo());
    m_core.SetVideoCounter([] {
      const gp7video::VideoCounts counts = gp7video::GetVideoCounts();
      return Core::VideoCounts{counts.swaps, counts.presented, static_cast<std::uint64_t>(counts.shaders)};
    });
    if (gpu_thread) {  // lets the GPU thread sleep when idle, and syncs on idle skip
      m_core.RegisterEventId(event_id::kSkip, AllowSleep, &m_core);
      m_core.Schedule(Machine::kCyclesPerSecond / 1000, AllowSleep, &m_core, 0);
      m_core.SetIdleHook(SyncOnIdle, nullptr);
    }
    m_is_null_backend = (backend == "Null");
    return true;
  }

  void PipeWrite(u64 value, u32 size) override { gp7video::PipeWrite(value, size); }
  bool PipeHasData() override { return gp7video::PipeHasData(); }
  void PipeReset() override { gp7video::PipeReset(); }
  GatherPipeFast GatherPipe() override {
    const gp7video::GatherPipeAccess pipe = gp7video::GetGatherPipe();
    return {pipe.base, pipe.count, pipe.burst};
  }
  u64 Read(u32 physical, u32 size) override {
    return gp7video::IsVideoRegister(physical) ? gp7video::ReadRegister(physical, size) : 0;
  }
  void Write(u32 physical, u64 value, u32 size) override {
    if (gp7video::IsVideoRegister(physical))
      gp7video::WriteRegister(physical, static_cast<u32>(value), size);
  }
  void OutputXfb(u32 xfb, u32 width, u32 stride, u32 height) override {
    const auto t0 = std::chrono::steady_clock::now();
    gp7video::OutputXfb(xfb, width, stride, height, m_host.GuestTicks());
    if (m_core.Prof().on) {
      const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      m_core.Prof().xfb_wait += seconds;
      m_core.FieldProf().xfb_wait += seconds;
    }
  }
  void EndOfField() override { gp7video::EndOfField(); }
  void FlushGpu() override { gp7video::FlushGpu(); }
  void SetAspectRatio(const std::string &aspect) override { gp7video::SetAspectRatio(aspect); }
  u8 StateVideoKind() const override { return m_is_null_backend ? 1 : 2; }
  u32 StateAbiTag() const override { return gp7video::StateAbiTag(); }
  bool SaveState(std::vector<u8> &out, std::string *error) override {
    return gp7video::SaveVideoState(out, error);
  }
  bool ValidateState(const u8 *data, std::size_t size, std::string *error) const override {
    return gp7video::ValidateVideoState(data, size, error);
  }
  bool LoadState(const u8 *data, std::size_t size, std::string *error) override {
    return gp7video::LoadVideoState(data, size, error);
  }

private:
  static void SyncOnIdle(void *) { gp7video::FlushGpu(); }
  static void AllowSleep(void *context, u64, s64 late) {
    gp7video::GpuMaySleep();
    static_cast<Core *>(context)->Schedule(Machine::kCyclesPerSecond / 1000 - late, AllowSleep,
                                           context, 0);
  }
  Core &m_core;
  Gp7VideoHost m_host;
  bool m_is_null_backend = false;
};

// The renderer's host for a precompile run: no guest runs, so nothing is scheduled or drawn.
class PrecompileHost final : public gp7video::VideoHost {
public:
  std::uint8_t *GuestRam() override { return m_ram.data(); }
  std::uint32_t GuestRamSize() override { return static_cast<std::uint32_t>(m_ram.size()); }
  void SetInterrupt(std::uint32_t, bool) override {}
  void ScheduleEvent(std::int64_t, EventCallback, void *, std::uint64_t, bool) override {}
  void ForceSafePoint() override {}
  std::uint64_t GuestTicks() override { return 0; }
  std::uint32_t TicksPerSecond() override { return Machine::kCyclesPerSecond; }
  TimePoint HostTimeForTicks(std::int64_t) override { return std::chrono::steady_clock::now(); }
  void SleepUntil(TimePoint) override {}
  float ViAspectRatio() override { return 4.0f / 3.0f; }
  std::uint32_t ViRefreshNumerator() override { return 60000; }
  std::uint32_t ViRefreshDenominator() override { return 1001; }

private:
  std::vector<std::uint8_t> m_ram = std::vector<std::uint8_t>(24u << 20);
};

} // namespace

int PrecompileShaders(const std::string &backend, const std::filesystem::path &user_dir,
                      const std::string &aspect, const VideoOptions &graphics) {
  if (user_dir.empty()) {
    std::fprintf(stderr, "--precompile-shaders needs --user-dir\n");
    return 1;
  }
  const auto t0 = std::chrono::steady_clock::now();
  std::printf("progress 0.000 Preparing shaders (%s)\n", backend.c_str());
  const std::filesystem::path user = std::filesystem::absolute(user_dir);
  std::error_code ec;
  std::filesystem::create_directories(user / "Cache" / "Shaders", ec);
  MergeShaderSeed(ShaderSeed(), user);

  gp7video::InitOptions options;
  options.backend = backend;
  options.aspect = aspect;
  options.efb_scale = graphics.efb_scale;
  options.msaa = graphics.msaa;
  options.ssaa = graphics.ssaa;
  options.anisotropy_log2 = graphics.anisotropy_log2;
  options.scaling_filter = graphics.scaling_filter;
  options.vsync = graphics.vsync;
  options.shader_mode = graphics.shader_mode;
  options.gpu = graphics.gpu;
  options.gpu_source = graphics.gpu_source;
  options.user_dir = PathToUtf8(user) + "/";
  options.dual_core = false;
  options.precompile_shaders = true;
  std::size_t last = static_cast<std::size_t>(-1);
  options.shader_progress = [&last](std::size_t done, std::size_t total) {
    if (done == last || total == 0)
      return;
    last = done;
    // The bar's last 2% are for saving the caches.
    std::printf("progress %.3f Preparing shaders: %zu of %zu\n",
                0.98 * static_cast<double>(done) / static_cast<double>(total), done, total);
  };
  PrecompileHost host;
  if (!gp7video::Init(host, options)) {
    std::fprintf(stderr, "[shaders] the renderer (%s) didn't start; shaders are compiled at the first launch\n",
                 backend.c_str());
    return 1;
  }
  const double compile_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  UpdateShaderStamp(user, gp7video::GetShaderCacheInfo());
  const int shaders = gp7video::GetVideoCounts().shaders;
  gp7video::Shutdown();  // writes the driver's pipeline cache
  std::uintmax_t bytes = 0;
  for (const auto &entry : std::filesystem::recursive_directory_iterator(user / "Cache", ec))
    if (entry.is_regular_file(ec))
      bytes += entry.file_size(ec);
  const double total_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  std::printf("[shaders] precompiled for %s: %d shaders, %.1f s compiling, %.1f s total, cache %.1f MB\n",
              backend.c_str(), shaders, compile_s, total_s, static_cast<double>(bytes) / (1024.0 * 1024.0));
  const gp7video::UidCacheFormat format = gp7video::GetUidCacheFormat();
  std::printf("[shaders] pipeline lists: version %u, records %zu and %zu bytes (uidcache, uberuidcache)\n",
              format.version, format.record_size, format.uber_record_size);
  std::printf("progress 1.000 Shaders ready\n");
  return 0;
}

std::unique_ptr<VideoPort> MakeGp7Video(Core &core, const std::string &backend, Window *window,
                                        bool gpu_thread, const std::filesystem::path &user_dir,
                                        const std::string &aspect,
                                        bool fps_overlay, const VideoOptions &graphics) {
  auto port = std::make_unique<Gp7VideoPort>(core);
  if (!port->Init(backend, window, gpu_thread, user_dir, aspect, fps_overlay, graphics)) {
    std::fprintf(stderr, "[native] the renderer (%s) didn't start\n", backend.c_str());
    return nullptr;
  }
  return port;
}

} // namespace gp7
