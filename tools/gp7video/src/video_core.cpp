// SPDX-License-Identifier: GPL-2.0-or-later
// gp7video entry points: the work Dolphin's Core does around VideoCommon (Core.cpp's video
// thread, Memmap's MMIO setup, the gather-pipe store hook), done for the native host.

#include "gp7video/video_core.hpp"

#include <cstdio>
#include <cstdlib>

#include <future>
#include <memory>
#include <thread>

#include "Common/CommonTypes.h"
#include "Common/FileUtil.h"
#include "Common/Logging/LogManager.h"
#include "Common/Thread.h"
#include "Common/WindowSystemInfo.h"

#include "Core/HW/GPFifo.h"
#include "VideoCommon/Statistics.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/System.h"

#include "VideoCommon/AsyncRequests.h"
#include "VideoCommon/CommandProcessor.h"
#include "VideoCommon/Fifo.h"
#include "VideoCommon/FrameDumper.h"
#include "VideoCommon/OnScreenDisplay.h"
#include "VideoCommon/PixelEngine.h"
#include "VideoCommon/VideoBackendBase.h"
#include "VideoCommon/VideoConfig.h"
#include "VideoCommon/VideoEvents.h"

#include "internal.hpp"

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
void SelectBackend(const std::string& name, const WindowSystemInfo& wsi)
{
  g_Config.Refresh();
  g_backend_info = {};
  VideoBackendBase::ActivateBackend(name);
  g_backend_info.DisplayName = g_video_backend->GetDisplayName();
  g_video_backend->InitBackendInfo(wsi);
  g_Config.VerifyValidity();
}
}  // namespace

bool Init(VideoHost& host, const InitOptions& options)
{
  State& state = GetState();
  if (state.initialized)
    return false;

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

  SelectBackend(options.backend, wsi);
  if (g_video_backend == nullptr)
    return false;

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

  bool ok = false;
  if (options.dual_core)
  {
    std::promise<bool> started;
    std::future<bool> started_future = started.get_future();
    state.gpu_thread = std::thread([&system, wsi, &started] {
      Common::SetCurrentThreadName("Video thread");
      detail::DeclareGpuThread();
      const bool is_init = g_video_backend->Initialize(wsi);
      started.set_value(is_init);
      if (!is_init)
        return;
      system.GetFifo().RunGpuLoop();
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
  return true;
}

void Shutdown()
{
  State& state = GetState();
  if (!state.initialized)
    return;
  auto& system = Core::System::GetInstance();

  system.GetFifo().EmulatorState(false);
  if (state.dual_core)
  {
    system.GetFifo().ExitGpuLoop();
    if (state.gpu_thread.joinable())
      state.gpu_thread.join();
  }
  else
  {
    OSD::ClearMessages();
    g_video_backend->Shutdown();
  }

  state.mmio.reset();
  state.initialized = false;
  detail::SetHost(nullptr);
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
    g_video_backend->Video_OutputXFB(xfb_address, width, stride, height, ticks);
}

void EndOfField()
{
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

void SaveScreenshot(const std::string& path)
{
  if (g_frame_dumper)
    g_frame_dumper->SaveScreenshot(path);
}
}  // namespace gp7video
