// SPDX-License-Identifier: GPL-2.0-or-later
// gp7video entry points: the work Dolphin's Core does around VideoCommon (Core.cpp's video
// thread, Memmap's MMIO setup, the gather-pipe store hook), done for the native host.

#include "gp7video/video_core.hpp"

#include <cctype>
#include <cstdio>
#include <vector>
#include <cmath>
#include <chrono>
#include <algorithm>
#include <cstdlib>

#include <atomic>
#include <future>
#include <memory>
#include <thread>

#include "Common/ChunkFile.h"
#include "Common/CommonTypes.h"
#include "Common/FileUtil.h"
#include "Common/Logging/LogManager.h"
#include "Common/Thread.h"
#include "Common/WindowSystemInfo.h"
#include "Common/Config/Config.h"
#include "Common/Config/Layer.h"
#include "Core/Config/GraphicsSettings.h"

#include "Core/HW/GPFifo.h"
#include "VideoCommon/Statistics.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/System.h"

#include "VideoCommon/AbstractGfx.h"
#include "VideoCommon/AsyncRequests.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/CPMemory.h"
#include "VideoCommon/CommandProcessor.h"
#include "VideoCommon/XFMemory.h"
#include "VideoCommon/Fifo.h"
#include "VideoCommon/FrameDumper.h"
#include "VideoCommon/OnScreenDisplay.h"
#include "VideoCommon/PerformanceMetrics.h"
#include "VideoCommon/PixelEngine.h"
#include "VideoCommon/Present.h"
#include "VideoCommon/VideoBackendBase.h"
#include "VideoCommon/VideoConfig.h"
#include "VideoCommon/VideoEvents.h"

#include <imgui.h>

#include "internal.hpp"

namespace VideoCommon
{
extern std::function<void(size_t, size_t)> g_gp7_shader_progress;  // ShaderCache.cpp
}

namespace gp7video
{
namespace
{
constexpr u32 kCpBase = 0x0C000000;
constexpr u32 kPeBase = 0x0C001000;
constexpr u32 kPiBase = 0x0C003000;

struct State
{
  std::unique_ptr<MMIO::Mapping> mmio;
  std::thread gpu_thread;
  bool dual_core = false;
  bool initialized = false;
  int frame_rate_cap = 60;       // 60 or 30 (present only)
  bool last_presented = false;   // for frame_rate_cap 30: the previous field was presented
  Common::EventHook present_hook;  // feeds the FPS and frame-time stats
  Common::EventHook swap_hook;     // counts every VI swap, duplicates included
  std::atomic<std::uint64_t> swaps{0}, presented{0};
  int shaders_at_start = 0;  // loaded from the disk cache or precompiled before the game ran
  int shaders_at_end = 0;    // before the renderer closed (closing clears the counts)
  std::atomic<bool> waiting_present_pending{false};
};

// GP7VIDEO_PACING=1: at shutdown, how evenly frames were presented (intervals between
// presents of new frames, and how late each was against its intended time).
class PacingStats
{
public:
  static PacingStats& Get()
  {
    static PacingStats stats;
    return stats;
  }
  void Add(const PresentInfo& info)
  {
    if (!m_on)
      return;
    if (m_have_last)
      m_intervals.push_back(std::chrono::duration<double, std::milli>(info.actual_present_time -
                                                                      m_last).count());
    m_late.push_back(std::chrono::duration<double, std::milli>(info.actual_present_time -
                                                               info.intended_present_time).count());
    // A long wait for a new frame: when it was (a loading screen the game doesn't redraw).
    if (m_have_last && info.actual_present_time - m_last > std::chrono::milliseconds(500))
    {
      VideoHost* host = detail::Host();
      std::fprintf(stderr, "[video] pacing: no new frame for %.0f ms, until guest time %.2f s\n",
                   std::chrono::duration<double, std::milli>(info.actual_present_time - m_last).count(),
                   host ? static_cast<double>(info.emulated_timestamp) / host->TicksPerSecond() : 0.0);
    }
    m_last = info.actual_present_time;
    m_have_last = true;
  }
  void Print()
  {
    if (!m_on || m_intervals.size() < 10)
      return;
    auto summary = [](std::vector<double> v, const char* what) {
      std::sort(v.begin(), v.end());
      double sum = 0, sq = 0;
      for (double x : v)
        sum += x, sq += x * x;
      const double mean = sum / v.size();
      const auto at = [&v](double q) { return v[static_cast<size_t>(q * (v.size() - 1))]; };
      std::fprintf(stderr,
                   "[video] pacing %s: n=%zu mean %.2f ms, sd %.2f, p1 %.2f p50 %.2f p99 %.2f max %.2f\n",
                   what, v.size(), mean, std::sqrt(std::max(0.0, sq / v.size() - mean * mean)),
                   at(0.01), at(0.5), at(0.99), v.back());
    };
    summary(m_intervals, "interval");
    summary(m_late, "late");
    int buckets[6] = {};  // <12, 12-15, 15-18, 18-25, 25-40, >40 ms
    for (double x : m_intervals)
      ++buckets[x < 12 ? 0 : x < 15 ? 1 : x < 18 ? 2 : x < 25 ? 3 : x < 40 ? 4 : 5];
    std::fprintf(stderr, "[video] pacing intervals: <12 %d, 12-15 %d, 15-18 %d, 18-25 %d, 25-40 %d, >40 %d\n",
                 buckets[0], buckets[1], buckets[2], buckets[3], buckets[4], buckets[5]);
  }

private:
  bool m_on = std::getenv("GP7VIDEO_PACING") != nullptr;
  bool m_have_last = false;
  decltype(PresentInfo::actual_present_time) m_last{};
  std::vector<double> m_intervals, m_late;
};

State& GetState()
{
  static State state;
  return state;
}

WindowSystemType ToWindowSystemType(WindowKind kind)
{
  switch (kind)
  {
  case WindowKind::Win32:
    return WindowSystemType::Windows;
  case WindowKind::X11:
    return WindowSystemType::X11;
  case WindowKind::Wayland:
    return WindowSystemType::Wayland;
  case WindowKind::MacOS:
    return WindowSystemType::MacOS;
  case WindowKind::Headless:
  default:
    return WindowSystemType::Headless;
  }
}

// Same steps as VideoBackendBase::PopulateBackendInfo, which refuses to run once a host is set.
GpuSelection g_gpu_selection;

std::string Lower(std::string text)
{
  for (char& c : text)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return text;
}

// An index into the list, else the first adapter whose name contains `selector` (no case).
// -1 when nothing fits.
int FindAdapter(const std::vector<std::string>& adapters, const std::string& selector)
{
  if (selector.empty() || adapters.empty())
    return -1;
  if (std::all_of(selector.begin(), selector.end(),
                  [](char c) { return std::isdigit(static_cast<unsigned char>(c)); }) &&
      selector.size() < 6)
  {
    const unsigned long index = std::stoul(selector);
    return index < adapters.size() ? static_cast<int>(index) : -1;
  }
  const std::string wanted = Lower(selector);
  for (std::size_t i = 0; i < adapters.size(); ++i)
    if (Lower(adapters[i]).find(wanted) != std::string::npos)
      return static_cast<int>(i);
  return -1;
}

AspectMode ParseAspectMode(const std::string& aspect)
{
  if (aspect == "4:3")
    return AspectMode::ForceStandard;
  if (aspect == "16:9")
    return AspectMode::ForceWide;
  if (aspect == "stretch")
    return AspectMode::Stretch;
  return AspectMode::Auto;
}

void SelectBackend(const InitOptions& options, const WindowSystemInfo& wsi)
{
  g_gpu_selection = {};
  g_Config.Refresh();
  g_backend_info = {};
  VideoBackendBase::ActivateBackend(options.backend);
  g_backend_info.DisplayName = g_video_backend->GetDisplayName();
  g_video_backend->InitBackendInfo(wsi);  // lists the adapters (and fills features for adapter 0)

  g_gpu_selection.adapters = g_backend_info.Adapters;
  int chosen = Config::Get(Config::GFX_ADAPTER);
  if (!options.gpu.empty())
  {
    const int found = FindAdapter(g_backend_info.Adapters, options.gpu);
    if (found < 0)
    {
      std::fprintf(stderr, "[native] gpu: no adapter matches \"%s\" (%s); using the default\n",
                   options.gpu.c_str(), options.gpu_source.c_str());
    }
    else
    {
      g_gpu_selection.selector_matched = true;
      chosen = found;
      if (found != Config::Get(Config::GFX_ADAPTER))
      {
        // The backend's features (and the shader host config) depend on the adapter: list again.
        Config::SetBase(Config::GFX_ADAPTER, found);
        g_Config.Refresh();
        g_backend_info = {};
        g_backend_info.DisplayName = g_video_backend->GetDisplayName();
        g_video_backend->InitBackendInfo(wsi);
      }
    }
  }
  g_Config.VerifyValidity();
  if (!g_gpu_selection.adapters.empty())
  {
    if (chosen < 0 || chosen >= static_cast<int>(g_gpu_selection.adapters.size()))
      chosen = 0;  // as the backends do for an index out of range
    g_gpu_selection.chosen = chosen;
    std::string line;
    for (std::size_t i = 0; i < g_gpu_selection.adapters.size(); ++i)
      line += (i ? " | " : "") + std::to_string(i) + " " + g_gpu_selection.adapters[i];
    const std::string how = g_gpu_selection.selector_matched
                                ? " (" + options.gpu_source + "=" + options.gpu + ")"
                                : std::string();
    std::printf("[native] gpu: %s; using %d%s\n", line.c_str(), chosen, how.c_str());
  }
}
}  // namespace

bool Init(VideoHost& host, const InitOptions& options)
{
  State& state = GetState();
  if (state.initialized)
    return false;
  // A precompile run never shows a field, so it ignores the cap.
  state.frame_rate_cap = !options.precompile_shaders && options.frame_rate_cap == 30 ? 30 : 60;
  state.last_presented = false;

  auto& system = Core::System::GetInstance();
  if (!options.user_dir.empty())
    File::SetUserPath(D_USER_IDX, options.user_dir);

  // Dolphin's UI creates the log manager; every log macro in VideoCommon needs it. It stays
  // until the process ends: LogManager::Shutdown saves into a config layer we don't load.
  if (Common::Log::LogManager::GetInstance() == nullptr)
    Common::Log::LogManager::Init();

  WindowSystemInfo wsi(ToWindowSystemType(options.window), options.display_connection,
                       options.render_window, options.render_surface);
  wsi.render_surface_scale = options.render_surface_scale;

  {
    // Nothing loads Dolphin's ini files here, so there is no base layer to set values in yet.
    class EmptyBaseLayer final : public Config::ConfigLayerLoader
    {
    public:
      EmptyBaseLayer() : ConfigLayerLoader(Config::LayerType::Base) {}
      void Load(Config::Layer*) override {}
      void Save(Config::Layer*) override {}
    };
    if (!Config::GetLayer(Config::LayerType::Base))
      Config::AddLayer(std::make_unique<EmptyBaseLayer>());
    Config::SetBase(Config::GFX_ASPECT_RATIO, ParseAspectMode(options.aspect));
    Config::SetBase(Config::GFX_WIDESCREEN_HACK, false);  // real 16:9 comes from the patch set
    // The runner's GameSettings/GP7E01.ini: the UI transitions and minigame effects change
    // the EFB format, and the safe texture cache / GPU decoding match what it rendered with.
    Config::SetBase(Config::GFX_HACK_EFB_EMULATE_FORMAT_CHANGES, true);
    Config::SetBase(Config::GFX_SAFE_TEXTURE_CACHE_COLOR_SAMPLES, 512);
    Config::SetBase(Config::GFX_ENABLE_GPU_TEXTURE_DECODING, true);
    // Point-sampled indirect texture lookups sample the centre of the fixed-point cell. Plain
    // Dolphin can round an integer coordinate on a texel boundary of a non-power-of-2 indirect
    // map down to the previous texel (the hardware does not). The dialogue and HUD frames are
    // tilemaps drawn that way (a 36x6 map for the board dialogue) and lost single columns or
    // rows, e.g. the line through the portrait. Video only, no RAM effect.
    Config::SetBase(Config::GFX_HACK_INDIRECT_TEXEL_CENTER, true);
    // Nothing the GPU computes may reach guest RAM, so netplay players can use different
    // GPUs and backends (the RAM check compares MEM1): EFB and XFB copies stay in VRAM (their
    // RAM is zeroed / filled with a fixed pattern, TextureCacheBase::Uninitialize*Memory),
    // CPU EFB peeks, bounding box and perf queries are off. These are Dolphin's defaults
    // (and the runner's GP7E01.ini); pinned here so no layer changes them. Dolphin's Null
    // backend has no copy to VRAM, so it writes copies to RAM and differs (tests only).
    Config::SetBase(Config::GFX_HACK_SKIP_EFB_COPY_TO_RAM, true);
    Config::SetBase(Config::GFX_HACK_SKIP_XFB_COPY_TO_RAM, true);
    Config::SetBase(Config::GFX_HACK_DISABLE_COPY_TO_VRAM, false);
    Config::SetBase(Config::GFX_HACK_EFB_ACCESS_ENABLE, false);
    Config::SetBase(Config::GFX_HACK_BBOX_ENABLE, false);
    Config::SetBase(Config::GFX_PERF_QUERIES_ENABLE, false);
    SetPerformanceOverlay(options.performance_overlay);
    // As the runner (dolphin_runtime.cpp): Dolphin's default compiles each new shader
    // while the frame waits, which stalls every scene change. Ubershaders draw until the
    // specialised shader is ready; with a window the cache is built before the game
    // starts (the progress screen needs a window).
    // "async_skip" (the launcher's handheld choice) skips drawing instead and doesn't wait.
    const bool skip = options.shader_mode == "async_skip";
    Config::SetBase(Config::GFX_SHADER_CACHE, true);
    Config::SetBase(Config::GFX_SHADER_COMPILATION_MODE,
                    skip ? ShaderCompilationMode::AsynchronousSkipRendering :
                           ShaderCompilationMode::AsynchronousUberShaders);
    // A precompile run waits without a window too (it reports progress through
    // options.shader_progress, see VideoCommon::g_gp7_shader_progress), also in async_skip.
    Config::SetBase(Config::GFX_WAIT_FOR_SHADERS_BEFORE_STARTING,
                    options.precompile_shaders || (!skip && options.window != WindowKind::Headless));
    Config::SetBase(Config::GFX_SHADER_COMPILER_THREADS, -1);
    Config::SetBase(Config::GFX_SHADER_PRECOMPILER_THREADS, -1);

    // The rest of config.ini's [Video] section, mapped as dolphin_runtime.cpp does.
    Config::SetBase(Config::GFX_EFB_SCALE, std::clamp(options.efb_scale, 0, 12));
    Config::SetBase(Config::GFX_MSAA, std::clamp(options.msaa, 1u, 8u));
    Config::SetBase(Config::GFX_SSAA, options.ssaa && options.msaa > 1);
    Config::SetBase(Config::GFX_ENHANCE_MAX_ANISOTROPY,
                    options.anisotropy_log2 < 0 ?
                        AnisotropicFilteringMode::Default :
                        static_cast<AnisotropicFilteringMode>(std::min(options.anisotropy_log2, 4)));
    OutputResamplingMode resampling = OutputResamplingMode::Default;
    if (options.scaling_filter == "bilinear")
      resampling = OutputResamplingMode::Bilinear;
    else if (options.scaling_filter == "bicubic")
      resampling = OutputResamplingMode::CatmullRom;
    else if (options.scaling_filter == "sharp_bilinear")
      resampling = OutputResamplingMode::SharpBilinear;
    else if (options.scaling_filter == "area")
      resampling = OutputResamplingMode::AreaSampling;
    Config::SetBase(Config::GFX_ENHANCE_OUTPUT_RESAMPLING, resampling);
    Config::SetBase(Config::GFX_VSYNC, options.vsync);
  }
  // Dolphin's core counts presented frames for the stats; there is no core here.
  system.GetPerfMetrics().Reset();
  GetState().present_hook = system.GetVideoEvents().after_present_event.Register(
      [](const PresentInfo& info) {
        auto& metrics = Core::System::GetInstance().GetPerfMetrics();
        GetState().presented.fetch_add(1, std::memory_order_relaxed);
        metrics.CountFrame();
        PacingStats::Get().Add(info);
        metrics.SetLatestFramePresentationOffset(info.actual_present_time -
                                                 info.intended_present_time);
      });

  GetState().swap_hook = system.GetVideoEvents().before_present_event.Register(
      [](const PresentInfo&) { GetState().swaps.fetch_add(1, std::memory_order_relaxed); });

  SelectBackend(options, wsi);
  if (g_video_backend == nullptr)
    return false;

  detail::SetStopping(false);
  detail::SetHost(&host);
  detail::DeclareCpuThread();
  system.SetDualCoreMode(options.dual_core);
  state.dual_core = options.dual_core;

  system.GetMemory().SetRam(host.GuestRam(), host.GuestRamSize());
  system.GetProcessorInterface().Init();
  system.GetGPFifo().Init();

  state.mmio = std::make_unique<MMIO::Mapping>();
  system.GetCommandProcessor().RegisterMMIO(state.mmio.get(), kCpBase);
  system.GetPixelEngine().RegisterMMIO(state.mmio.get(), kPeBase);
  system.GetProcessorInterface().RegisterMMIO(state.mmio.get(), kPiBase);

  AsyncRequests::GetInstance()->SetPassthrough(!options.dual_core);

  // The backend's Initialize compiles the known pipelines (InitializeShaderCache).
  VideoCommon::g_gp7_shader_progress = nullptr;
  if (options.precompile_shaders && options.window == WindowKind::Headless)
    VideoCommon::g_gp7_shader_progress =
        options.shader_progress ? options.shader_progress : [](std::size_t, std::size_t) {};
  struct ClearProgress
  {
    ~ClearProgress() { VideoCommon::g_gp7_shader_progress = nullptr; }
  } clear_progress;

  bool ok = false;
  if (options.dual_core)
  {
    std::promise<bool> started;
    std::future<bool> started_future = started.get_future();
    state.gpu_thread = std::thread([&system, wsi, &started, start = options.on_gpu_thread_start] {
      Common::SetCurrentThreadName("Video thread");
      if (start)
        start();
      detail::DeclareGpuThread();
      const bool is_init = g_video_backend->Initialize(wsi);
      started.set_value(is_init);
      if (!is_init)
        return;
      system.GetFifo().RunGpuLoop();
      std::fprintf(stderr, "[video] shutdown: GPU loop left, closing the renderer\n");
      GetState().shaders_at_end = g_stats.num_vertex_shaders_created + g_stats.num_pixel_shaders_created;
      OSD::ClearMessages();
      g_video_backend->Shutdown();
    });
    ok = started_future.get();
    if (!ok)
      state.gpu_thread.join();
  }
  else
  {
    detail::DeclareGpuThread();
    ok = g_video_backend->Initialize(wsi);
  }

  if (!ok)
  {
    state.mmio.reset();
    detail::SetHost(nullptr);
    return false;
  }

  // Core.cpp does this after boot: adds the SyncGPU event.
  system.GetFifo().Prepare();
  system.GetFifo().EmulatorState(true);
  state.initialized = true;
  state.shaders_at_start = g_stats.num_vertex_shaders_created + g_stats.num_pixel_shaders_created;
  // What the renderer took, after VerifyValidity (a sample count the backend lacks is back at 1).
  std::printf("[video] settings: backend=%s efb_scale=%d msaa=%u ssaa=%d anisotropy=%d "
              "resampling=%d vsync=%d shader_compilation=%d wait_for_shaders=%d\n",
              g_video_backend->GetConfigName().c_str(), g_Config.iEFBScale, g_Config.iMultisamples,
              g_Config.bSSAA, static_cast<int>(g_Config.iMaxAnisotropy),
              static_cast<int>(g_Config.output_resampling_mode), g_Config.bVSync,
              static_cast<int>(g_Config.iShaderCompilationMode),
              g_Config.bWaitForShadersBeforeStarting);
  std::fflush(stdout);
  return true;
}

GpuSelection GetGpuSelection()
{
  return g_gpu_selection;
}

void Shutdown()
{
  State& state = GetState();
  if (!state.initialized)
    return;
  auto& system = Core::System::GetInstance();

  // Each step is printed, so a run that hangs on the way out shows where.
  std::fprintf(stderr, "[video] shutdown: stopping\n");
  detail::SetStopping(true);
  system.GetFifo().EmulatorState(false);
  if (state.dual_core)
  {
    system.GetFifo().ExitGpuLoop();
    std::fprintf(stderr, "[video] shutdown: GPU loop told to exit\n");
    if (state.gpu_thread.joinable())
      state.gpu_thread.join();
    std::fprintf(stderr, "[video] shutdown: GPU thread joined\n");
  }
  else
  {
    state.shaders_at_end = g_stats.num_vertex_shaders_created + g_stats.num_pixel_shaders_created;
    OSD::ClearMessages();
    g_video_backend->Shutdown();
  }

  state.mmio.reset();
  state.present_hook.reset();
  state.swap_hook.reset();
  if (std::getenv("GP7_PROFILE") || std::getenv("GP7VIDEO_PACING"))
  {
    const int shaders = state.shaders_at_end;
    std::fprintf(stderr,
                 "[video] shaders: %d before the game started (disk cache and precompiling), "
                 "%d more while it ran\n",
                 state.shaders_at_start, shaders - state.shaders_at_start);
  }
  PacingStats::Get().Print();
  state.initialized = false;
  detail::SetHost(nullptr);
  detail::SetStopping(false);
}

bool IsInitialized()
{
  return GetState().initialized;
}

void PipeWrite(std::uint64_t value, std::uint32_t size)
{
  auto& gpfifo = Core::System::GetInstance().GetGPFifo();
  switch (size)
  {
  case 1:
    gpfifo.Write8(static_cast<u8>(value));
    return;
  case 2:
    gpfifo.Write16(static_cast<u16>(value));
    return;
  case 4:
    gpfifo.Write32(static_cast<u32>(value));
    return;
  case 8:
    gpfifo.Write64(value);
    return;
  default:
    for (u32 shift = size * 8u; shift > 0;)
    {
      shift -= 8;
      gpfifo.Write8(static_cast<u8>(value >> shift));
    }
    return;
  }
}

static void PipeBurst()
{
  Core::System::GetInstance().GetGPFifo().CheckGatherPipe();
}

GatherPipeAccess GetGatherPipe()
{
  auto& gpfifo = Core::System::GetInstance().GetGPFifo();
  return {gpfifo.GatherPipeBuffer(), gpfifo.GatherPipeCount(), &PipeBurst};
}

bool PipeHasData()
{
  return Core::System::GetInstance().GetGPFifo().IsBNE();
}

void PipeReset()
{
  Core::System::GetInstance().GetGPFifo().ResetGatherPipe();
}

bool IsVideoRegister(std::uint32_t physical_address)
{
  const u32 page = physical_address & 0xFFFFF000u;
  if (page == kCpBase || page == kPeBase)
    return true;
  return physical_address >= (kPiBase | ProcessorInterface::PI_FIFO_BASE) &&
         physical_address < (kPiBase | ProcessorInterface::PI_FIFO_RESET) + 4;
}

std::uint32_t ReadRegister(std::uint32_t physical_address, std::uint32_t size)
{
  State& state = GetState();
  if (!state.mmio)
    return 0;
  auto& system = Core::System::GetInstance();
  switch (size)
  {
  case 1:
    return state.mmio->Read<u8>(system, physical_address);
  case 2:
    return state.mmio->Read<u16>(system, physical_address);
  default:
    return state.mmio->Read<u32>(system, physical_address);
  }
}

void WriteRegister(std::uint32_t physical_address, std::uint32_t value, std::uint32_t size)
{
  State& state = GetState();
  if (!state.mmio)
    return;
  auto& system = Core::System::GetInstance();
  switch (size)
  {
  case 1:
    state.mmio->Write<u8>(system, physical_address, static_cast<u8>(value));
    return;
  case 2:
    state.mmio->Write<u16>(system, physical_address, static_cast<u16>(value));
    return;
  default:
    state.mmio->Write<u32>(system, physical_address, value);
    return;
  }
}

void OutputXfb(std::uint32_t xfb_address, std::uint32_t width, std::uint32_t stride,
               std::uint32_t height, std::uint64_t ticks)
{
  // GP7VIDEO_STATS=1: the draw counts of the frame before each of the first fields.
  static const bool stats = std::getenv("GP7VIDEO_STATS") != nullptr;
  static int logged = 0;
  if (stats && (logged++ % 300) == 0)
    std::fprintf(stderr, "[gp7video] field %d: xfb %08X %ux%u stride %u; prims %d draws %d bp %d tri %d\n",
                 logged, xfb_address, width, height, stride, g_stats.this_frame.num_prims,
                 g_stats.this_frame.num_draw_calls, g_stats.this_frame.num_bp_loads,
                 g_stats.this_frame.num_triangles_drawn);
  if (g_video_backend != nullptr && xfb_address != 0)
  {
    if (GetState().dual_core)
    {
      // Keep at most one VI field in AsyncRequests so an unthrottled CPU can't flood
      // PullEvents() faster than the GPU drains it (which starves PE_DONE and stalls shutdown).
      Core::System::GetInstance().GetFifo().RunGpu();
      AsyncRequests::GetInstance()->WaitForEmptyQueue();
    }
    // frame_rate_cap 30: present at most every second field by skipping Video_OutputXFB on a
    // field whose previous field was presented. Only the present changes: the GPU still runs
    // and AsyncRequests still drains for every field, and the VI retrace and guest timing
    // stay the same at 59.94 fields a second. Nothing here reaches guest RAM, so netplay's
    // RAM checks and --deterministic see the same machine.
    State& state = GetState();
    const bool present = state.frame_rate_cap != 30 || !state.last_presented;
    if (state.frame_rate_cap == 30)
      state.last_presented = present;
    if (present)
      g_video_backend->Video_OutputXFB(xfb_address, width, stride, height, ticks);
  }
}

void EndOfField()
{
  Core::System::GetInstance().GetPerfMetrics().CountVBlank();
  Core::System::GetInstance().GetVideoEvents().vi_end_field_event.Trigger();
}

void SetEmulatorRunning(bool running)
{
  Core::System::GetInstance().GetFifo().EmulatorState(running);
}

void FlushGpu()
{
  Core::System::GetInstance().GetFifo().FlushGpu();
}

void GpuMaySleep()
{
  Core::System::GetInstance().GetFifo().GpuMaySleep();
}

void SurfaceResized()
{
  if (g_presenter)
    g_presenter->ResizeSurface();
}

VideoCounts GetVideoCounts()
{
  VideoCounts counts;
  counts.swaps = GetState().swaps.load(std::memory_order_relaxed);
  counts.presented = GetState().presented.load(std::memory_order_relaxed);
  counts.shaders = g_stats.num_vertex_shaders_created + g_stats.num_pixel_shaders_created;
  return counts;
}

void SetPerformanceOverlay(bool on)
{
  Config::SetBase(Config::GFX_SHOW_FPS, on);
  Config::SetBase(Config::GFX_SHOW_FTIMES, on);
  Config::SetBase(Config::GFX_SHOW_VPS, on);
  Config::SetBase(Config::GFX_SHOW_GRAPHS, on);
  Config::SetBase(Config::GFX_SHOW_SPEED, on);
}

bool PerformanceOverlay()
{
  return Config::Get(Config::GFX_SHOW_FPS);
}

void SetAspectRatio(const std::string& aspect)
{
  Config::SetBase(Config::GFX_ASPECT_RATIO, ParseAspectMode(aspect));
  State& state = GetState();
  if (state.initialized)
  {
    g_Config.Refresh();
    g_Config.VerifyValidity();
    if (state.dual_core)
      AsyncRequests::GetInstance()->PushEvent([] { CheckForConfigChanges(); });
    else
      CheckForConfigChanges();
  }
}

void SaveScreenshot(const std::string& path)
{
  if (g_frame_dumper)
    g_frame_dumper->SaveScreenshot(path);
}

void ShowOsdMessage(const std::string& message, int duration_ms)
{
  if (GetState().initialized)
    OSD::AddMessage(message, static_cast<u32>(duration_ms > 0 ? duration_ms : 3000));
}

void PresentWaitingOverlay(const std::string& title, const std::string& subtitle,
                           const std::string& hint)
{
  State& state = GetState();
  if (!state.initialized)
    return;
  if (state.waiting_present_pending.exchange(true, std::memory_order_acq_rel))
    return;
  AsyncRequests::GetInstance()->PushEvent([title, subtitle, hint] {
    struct ClearPending
    {
      ~ClearPending()
      {
        GetState().waiting_present_pending.store(false, std::memory_order_release);
      }
    } clear_pending;
    if (!g_presenter || !g_gfx || g_gfx->IsHeadless())
      return;
    if (ImGui::GetCurrentContext())
    {
      const ImGuiIO& io = ImGui::GetIO();
      const ImVec2 disp = io.DisplaySize;
      if (disp.x > 0.0f && disp.y > 0.0f)
      {
        const float scale =
            std::max(1.0f, io.DisplayFramebufferScale.x > 0.0f ? io.DisplayFramebufferScale.x : 1.0f);
        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        // Dim the last game picture (or black background).
        dl->AddRectFilled(ImVec2(0.0f, 0.0f), disp, IM_COL32(10, 11, 14, 190));

        ImFont* font = ImGui::GetFont();
        const float base_fs = ImGui::GetFontSize();
        const float title_fs = base_fs * 1.35f;
        const float sub_fs = base_fs * 1.05f;
        const float hint_fs = base_fs * 0.90f;
        const float pad_x = 32.0f * scale;
        const float pad_y = 24.0f * scale;
        const float max_card_w = std::min(560.0f * scale, disp.x - 48.0f * scale);
        const float max_text_w = std::max(160.0f * scale, max_card_w - pad_x * 2.0f);

        const ImVec2 title_sz = font->CalcTextSizeA(title_fs, max_text_w, max_text_w, title.c_str());
        const ImVec2 sub_sz = subtitle.empty()
                                  ? ImVec2(0.0f, 0.0f)
                                  : font->CalcTextSizeA(sub_fs, max_text_w, max_text_w, subtitle.c_str());
        const ImVec2 hint_sz = hint.empty()
                                   ? ImVec2(0.0f, 0.0f)
                                   : font->CalcTextSizeA(hint_fs, max_text_w, max_text_w, hint.c_str());

        const float text_w = std::max({title_sz.x, sub_sz.x, hint_sz.x});
        const float card_w = std::min(max_card_w, std::max(340.0f * scale, text_w + pad_x * 2.0f));
        float card_h = pad_y * 2.0f + title_sz.y;
        if (!subtitle.empty())
          card_h += 10.0f * scale + sub_sz.y;
        if (!hint.empty())
          card_h += 14.0f * scale + hint_sz.y;

        const ImVec2 p0(std::floor((disp.x - card_w) * 0.5f), std::floor((disp.y - card_h) * 0.5f));
        const ImVec2 p1(p0.x + card_w, p0.y + card_h);
        const float rounding = 12.0f * scale;
        dl->AddRectFilled(p0, p1, IM_COL32(26, 28, 33, 245), rounding);
        dl->AddRect(p0, p1, IM_COL32(56, 60, 70, 255), rounding, 0, 1.5f * scale);

        float y = p0.y + pad_y;
        dl->AddText(font, title_fs, ImVec2(p0.x + (card_w - title_sz.x) * 0.5f, y),
                    IM_COL32(243, 244, 246, 255), title.c_str(), nullptr, max_text_w);
        y += title_sz.y;
        if (!subtitle.empty())
        {
          y += 10.0f * scale;
          dl->AddText(font, sub_fs, ImVec2(p0.x + (card_w - sub_sz.x) * 0.5f, y),
                      IM_COL32(165, 172, 184, 255), subtitle.c_str(), nullptr, max_text_w);
          y += sub_sz.y;
        }
        if (!hint.empty())
        {
          y += 14.0f * scale;
          dl->AddText(font, hint_fs, ImVec2(p0.x + (card_w - hint_sz.x) * 0.5f, y),
                      IM_COL32(118, 123, 134, 255), hint.c_str(), nullptr, max_text_w);
        }
      }
    }
    g_presenter->Present();
  });
}

void ClearWaitingOverlay()
{
  if (!GetState().initialized)
    return;
  AsyncRequests::GetInstance()->PushEvent([] {
    if (g_presenter && g_gfx && !g_gfx->IsHeadless())
      g_presenter->Present();
  });
}

namespace
{
void WriteLe32(std::vector<std::uint8_t>& out, std::uint32_t v)
{
  for (int i = 0; i < 4; ++i)
    out.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu));
}

bool ReadLe32(const std::uint8_t* data, std::size_t size, std::size_t& pos, std::uint32_t& out)
{
  if (pos > size || 4 > size - pos)
    return false;
  out = static_cast<std::uint32_t>(data[pos]) | (static_cast<std::uint32_t>(data[pos + 1]) << 8) |
        (static_cast<std::uint32_t>(data[pos + 2]) << 16) |
        (static_cast<std::uint32_t>(data[pos + 3]) << 24);
  pos += 4;
  return true;
}
}  // namespace

std::uint32_t StateAbiTag()
{
  std::uint32_t h = 2166136261u;
  const auto mix = [&h](std::size_t v) {
    h ^= static_cast<std::uint32_t>(v);
    h *= 16777619u;
  };
  mix(sizeof(BPMemory));
  mix(sizeof(CPState));
  mix(sizeof(XFMemory));
  mix(GPFifo::GATHER_PIPE_EXTRA_SIZE);
  return h;
}

bool SaveVideoState(std::vector<std::uint8_t>& out, std::string* error)
{
  if (!GetState().initialized || g_video_backend == nullptr)
  {
    if (error)
      *error = "video backend is not initialized";
    return false;
  }
  auto& system = Core::System::GetInstance();
  auto& pi = system.GetProcessorInterface();
  auto& gp = system.GetGPFifo();
  const std::size_t gp_count = *gp.GatherPipeCount();
  if (gp_count > GPFifo::GATHER_PIPE_EXTRA_SIZE)
  {
    if (error)
      *error = "gather pipe count out of range";
    return false;
  }

  u8* measure_ptr = nullptr;
  PointerWrap measure(&measure_ptr, 0, PointerWrap::Mode::Measure);
  g_video_backend->DoState(measure);
  const std::size_t vc_size = static_cast<std::size_t>(measure_ptr - static_cast<u8*>(nullptr));
  if (vc_size > 256u * 1024u * 1024u)
  {
    if (error)
      *error = "video state size is unexpectedly large";
    return false;
  }

  out.clear();
  out.reserve(20 + gp_count + vc_size);
  WriteLe32(out, pi.m_fifo_cpu_base);
  WriteLe32(out, pi.m_fifo_cpu_end);
  WriteLe32(out, pi.m_fifo_cpu_write_pointer);
  WriteLe32(out, static_cast<std::uint32_t>(gp_count));
  if (gp_count > 0)
    out.insert(out.end(), gp.GatherPipeBuffer(), gp.GatherPipeBuffer() + gp_count);
  WriteLe32(out, static_cast<std::uint32_t>(vc_size));
  const std::size_t vc_offset = out.size();
  out.resize(vc_offset + vc_size);
  u8* write_ptr = out.data() + vc_offset;
  PointerWrap writer(&write_ptr, vc_size, PointerWrap::Mode::Write);
  g_video_backend->DoState(writer);
  if (!writer.IsWriteMode() || static_cast<std::size_t>(write_ptr - (out.data() + vc_offset)) != vc_size)
  {
    if (error)
      *error = "internal video state write error";
    return false;
  }
  return true;
}

bool ValidateVideoState(const std::uint8_t* data, std::size_t size, std::string* error)
{
  std::size_t pos = 0;
  std::uint32_t pi_base = 0, pi_end = 0, pi_wptr = 0, gp_count = 0, vc_size = 0;
  if (!ReadLe32(data, size, pos, pi_base) || !ReadLe32(data, size, pos, pi_end) ||
      !ReadLe32(data, size, pos, pi_wptr) || !ReadLe32(data, size, pos, gp_count))
  {
    if (error)
      *error = "truncated video state header";
    return false;
  }
  if (gp_count > GPFifo::GATHER_PIPE_EXTRA_SIZE || gp_count > size - pos)
  {
    if (error)
      *error = "corrupt gather pipe length in video state";
    return false;
  }
  pos += gp_count;
  if (!ReadLe32(data, size, pos, vc_size) || vc_size != size - pos)
  {
    if (error)
      *error = "corrupt VideoCommon length in video state";
    return false;
  }
  return true;
}

bool LoadVideoState(const std::uint8_t* data, std::size_t size, std::string* error)
{
  if (!GetState().initialized || g_video_backend == nullptr)
  {
    if (error)
      *error = "video backend is not initialized";
    return false;
  }
  if (!ValidateVideoState(data, size, error))
    return false;

  std::size_t pos = 0;
  std::uint32_t pi_base = 0, pi_end = 0, pi_wptr = 0, gp_count = 0, vc_size = 0;
  ReadLe32(data, size, pos, pi_base);
  ReadLe32(data, size, pos, pi_end);
  ReadLe32(data, size, pos, pi_wptr);
  ReadLe32(data, size, pos, gp_count);

  auto& system = Core::System::GetInstance();
  auto& pi = system.GetProcessorInterface();
  auto& gp = system.GetGPFifo();
  pi.m_fifo_cpu_base = pi_base;
  pi.m_fifo_cpu_end = pi_end;
  pi.m_fifo_cpu_write_pointer = pi_wptr;
  gp.ResetGatherPipe();
  if (gp_count > 0)
    std::memcpy(gp.GatherPipeBuffer(), data + pos, gp_count);
  *gp.GatherPipeCount() = gp_count;
  pos += gp_count;
  ReadLe32(data, size, pos, vc_size);

  // PointerWrap::Read takes a non-const u8** even though it only reads in Read mode.
  std::vector<u8> copy(data + pos, data + pos + vc_size);
  u8* read_ptr = copy.data();
  PointerWrap reader(&read_ptr, vc_size, PointerWrap::Mode::Read);
  g_video_backend->DoState(reader);
  if (!reader.IsReadMode())
  {
    if (error)
      *error = "VideoCommon rejected save state";
    return false;
  }
  return true;
}
}  // namespace gp7video
