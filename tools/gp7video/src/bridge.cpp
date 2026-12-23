// SPDX-License-Identifier: GPL-2.0-or-later
// Implementations of the Core stand-ins (shim/Core/...). Everything that needs the outside world
// goes through gp7video::VideoHost.

#include <atomic>
#include <cstring>
#include <memory>
#include <string>

#include <fmt/format.h>

#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/HookableEvent.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"

#include "Core/CPUThreadConfigCallback.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SYSCONFSettings.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/FifoPlayer/FifoPlayer.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SystemTimers.h"
#include "Core/HW/VideoInterface.h"
#include "Core/Host.h"
#include "Core/System.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"
#include "UICommon/UICommon.h"

#include "VideoCommon/NetPlayGolfUI.h"
#include "VideoCommon/OnScreenDisplay.h"
#include "VideoCommon/VideoBackendBase.h"

#include "internal.hpp"

// ---------------------------------------------------------------------------------------------
// Host pointer and thread roles

namespace gp7video::detail
{
namespace
{
std::atomic<VideoHost*> s_host{nullptr};
std::atomic<bool> s_stopping{false};
thread_local bool t_is_cpu_thread = false;
thread_local bool t_is_gpu_thread = false;
}  // namespace

VideoHost* Host()
{
  return s_host.load(std::memory_order_acquire);
}
void SetHost(VideoHost* host)
{
  s_host.store(host, std::memory_order_release);
}
void SetStopping(bool stopping)
{
  s_stopping.store(stopping, std::memory_order_release);
}
bool IsStopping()
{
  return s_stopping.load(std::memory_order_acquire);
}
void DeclareCpuThread()
{
  t_is_cpu_thread = true;
}
void DeclareGpuThread()
{
  t_is_gpu_thread = true;
}
bool OnCpuThread()
{
  return t_is_cpu_thread;
}
bool OnGpuThread()
{
  return t_is_gpu_thread;
}
}  // namespace gp7video::detail

using gp7video::detail::Host;

// ---------------------------------------------------------------------------------------------
// Core/Core.h

namespace Core
{
namespace
{
Common::HookableEvent<Core::State>& StateChangedEvent()
{
  static Common::HookableEvent<Core::State> event;
  return event;
}
}  // namespace

bool GetIsThrottlerTempDisabled()
{
  return false;
}
bool IsRunning(Core::System&)
{
  if (gp7video::detail::IsStopping())
    return false;
  auto* host = Host();
  return host != nullptr && host->IsRunning();
}
bool IsRunningOrStarting(Core::System& system)
{
  return IsRunning(system);
}
bool IsUninitialized(Core::System&)
{
  return Host() == nullptr;
}
State GetState(Core::System& system)
{
  if (Host() == nullptr)
    return State::Uninitialized;
  if (gp7video::detail::IsStopping())
    return State::Stopping;
  return IsRunning(system) ? State::Running : State::Paused;
}
bool IsCPUThread()
{
  return gp7video::detail::OnCpuThread();
}
bool IsGPUThread()
{
  return gp7video::detail::OnGpuThread();
}
void DisplayMessage(std::string message, int time_in_ms)
{
  if (auto* host = Host())
    host->ShowMessage(message, time_in_ms);
  OSD::AddMessage(std::move(message), time_in_ms);
}
void FrameUpdateOnCPUThread()
{
  if (auto* host = Host())
    host->FrameDone();
}
Common::EventHook AddOnStateChangedCallback(StateChangedCallbackFunc callback)
{
  return StateChangedEvent().Register(std::move(callback));
}
}  // namespace Core

// ---------------------------------------------------------------------------------------------
// Core/Host.h

void Host_RequestRenderWindowSize(int width, int height)
{
  if (auto* host = Host())
    host->RequestWindowSize(width, height);
}

void Host_YieldToUI()
{
  if (auto* host = Host())
    host->YieldToUi();
}

// ---------------------------------------------------------------------------------------------
// Core/CPUThreadConfigCallback.h (Dolphin's real header). The callbacks run on whichever thread
// changed the config; VideoConfig's callback pauses the GPU thread itself.

namespace CPUThreadConfigCallback
{
ConfigChangedCallbackID AddConfigChangedCallback(Config::ConfigChangedCallback func)
{
  const Config::ConfigChangedCallbackID id = Config::AddConfigChangedCallback(std::move(func));
  return ConfigChangedCallbackID{id.id};
}

void RemoveConfigChangedCallback(ConfigChangedCallbackID callback_id)
{
  Config::RemoveConfigChangedCallback(Config::ConfigChangedCallbackID{callback_id.id});
}

void CheckForConfigChanges()
{
}
}  // namespace CPUThreadConfigCallback

// ---------------------------------------------------------------------------------------------
// Core/CoreTiming.h

namespace CoreTiming
{
namespace
{
void RunEvent(void* context, u64 userdata, s64 cycles_late)
{
  auto* type = static_cast<EventType*>(context);
  type->callback(Core::System::GetInstance(), userdata, cycles_late);
}
}  // namespace

CoreTimingManager::CoreTimingManager(Core::System& system) : m_system(system)
{
}

CoreTimingManager::~CoreTimingManager() = default;

u64 CoreTimingManager::GetTicks() const
{
  auto* host = Host();
  return host ? host->GuestTicks() : 0;
}

TimePoint CoreTimingManager::GetTargetHostTime(s64 target_cycle)
{
  auto* host = Host();
  return host ? host->HostTimeForTicks(target_cycle) : Clock::now();
}

EventType* CoreTimingManager::RegisterEvent(const std::string& name, TimedCallback callback)
{
  for (auto& entry : m_events)
  {
    if (entry->name == name)
    {
      entry->type.callback = std::move(callback);
      if (auto* host = Host())
        host->RegisterEventName(name.c_str(), &RunEvent, &entry->type);
      return &entry->type;
    }
  }
  auto entry = std::make_unique<Registered>();
  entry->name = name;
  entry->type.callback = std::move(callback);
  entry->type.name = &entry->name;
  EventType* type = &entry->type;
  m_events.push_back(std::move(entry));
  if (auto* host = Host())
    host->RegisterEventName(name.c_str(), &RunEvent, type);
  return type;
}

void CoreTimingManager::ScheduleEvent(s64 cycles_into_future, EventType* event_type, u64 userdata,
                                      FromThread from)
{
  auto* host = Host();
  if (host == nullptr || event_type == nullptr)
    return;
  bool other_thread = from == FromThread::NON_CPU;
  if (from == FromThread::ANY)
    other_thread = !gp7video::detail::OnCpuThread();
  host->ScheduleEvent(cycles_into_future, &RunEvent, event_type, userdata, other_thread);
}

void CoreTimingManager::ForceExceptionCheck(s64)
{
  if (auto* host = Host())
    host->ForceSafePoint();
}

void CoreTimingManager::SleepUntil(TimePoint time_point)
{
  if (auto* host = Host())
    host->SleepUntil(time_point);
}

bool CoreTimingManager::UseSyncOnSkipIdle() const
{
  auto* host = Host();
  return host ? host->SyncOnSkipIdle() : false;
}
}  // namespace CoreTiming

// ---------------------------------------------------------------------------------------------
// Core/HW/Memmap.h

namespace Memory
{
MemoryManager::MemoryManager(Core::System&)
{
}

std::span<u8> MemoryManager::GetSpanForAddress(u32 address) const
{
  address &= 0x3FFFFFFF;
  if (m_ram != nullptr && address < m_ram_size)
    return std::span(m_ram + address, m_ram_size - address);
  ERROR_LOG_FMT(VIDEO, "gp7video: GPU access outside MEM1 at {:#010x}", address);
  return {};
}

u8* MemoryManager::GetPointerForRange(u32 address, size_t size) const
{
  const std::span<u8> span = GetSpanForAddress(address);
  if (span.data() == nullptr || span.size() < size)
    return nullptr;
  return span.data();
}

void MemoryManager::CopyFromEmu(void* data, u32 address, size_t size) const
{
  if (size == 0)
    return;
  if (const u8* source = GetPointerForRange(address, size))
    std::memcpy(data, source, size);
  else
    std::memset(data, 0, size);
}

void MemoryManager::CopyToEmu(u32 address, const void* data, size_t size)
{
  if (size == 0)
    return;
  if (u8* destination = GetPointerForRange(address, size))
    std::memcpy(destination, data, size);
}
}  // namespace Memory

// ---------------------------------------------------------------------------------------------
// Core/HW/VideoInterface.h and Core/HW/SystemTimers.h

namespace VideoInterface
{
double VideoInterfaceManager::GetTargetRefreshRate() const
{
  const u32 den = GetTargetRefreshRateDenominator();
  return den ? static_cast<double>(GetTargetRefreshRateNumerator()) / den : 60.0;
}
u32 VideoInterfaceManager::GetTargetRefreshRateNumerator() const
{
  auto* host = Host();
  return host ? host->ViRefreshNumerator() : 60000;
}
u32 VideoInterfaceManager::GetTargetRefreshRateDenominator() const
{
  auto* host = Host();
  return host ? host->ViRefreshDenominator() : 1001;
}
float VideoInterfaceManager::GetAspectRatio() const
{
  auto* host = Host();
  return host ? host->ViAspectRatio() : 4.0f / 3.0f;
}
void VideoInterfaceManager::FakeVIUpdate(u32, u32, u32, u32)
{
}
}  // namespace VideoInterface

namespace SystemTimers
{
u32 SystemTimersManager::GetTicksPerSecond() const
{
  auto* host = Host();
  return host ? host->TicksPerSecond() : 486000000u;
}
double SystemTimersManager::GetEstimatedEmulationPerformance() const
{
  auto* host = Host();
  return host ? host->EstimatedSpeed() : 1.0;
}
}  // namespace SystemTimers

// ---------------------------------------------------------------------------------------------
// Config entries (copied keys and defaults from Dolphin's MainSettings.cpp and
// SYSCONFSettings.cpp)

namespace Config
{
const Info<float> MAIN_EMULATION_SPEED{{System::Main, "Core", "EmulationSpeed"}, 1.0f};
const Info<std::string> MAIN_GFX_BACKEND{{System::Main, "Core", "GFXBackend"},
                                         VideoBackendBase::GetDefaultBackendConfigName()};
const Info<std::string> MAIN_GPU_DETERMINISM_MODE{{System::Main, "Core", "GPUDeterminismMode"},
                                                  "auto"};
const Info<bool> MAIN_SYNC_GPU{{System::Main, "Core", "SyncGPU"}, false};
const Info<int> MAIN_SYNC_GPU_MAX_DISTANCE{{System::Main, "Core", "SyncGpuMaxDistance"}, 200000};
const Info<int> MAIN_SYNC_GPU_MIN_DISTANCE{{System::Main, "Core", "SyncGpuMinDistance"}, -200000};
const Info<float> MAIN_SYNC_GPU_OVERCLOCK{{System::Main, "Core", "SyncGpuOverclock"}, 1.0f};
const Info<bool> MAIN_RUSH_FRAME_PRESENTATION{{System::Main, "Core", "RushFramePresentation"},
                                              false};
const Info<bool> MAIN_SMOOTH_EARLY_PRESENTATION{{System::Main, "Core", "SmoothEarlyPresentation"},
                                                false};
const Info<int> MAIN_RENDER_WINDOW_WIDTH{{System::Main, "Display", "RenderWindowWidth"}, 1556};
const Info<int> MAIN_RENDER_WINDOW_HEIGHT{{System::Main, "Display", "RenderWindowHeight"}, 934};
const Info<bool> MAIN_RENDER_WINDOW_AUTOSIZE{{System::Main, "Display", "RenderWindowAutoSize"},
                                             false};
const Info<bool> MAIN_SHOW_FRAME_COUNT{{System::Main, "General", "ShowFrameCount"}, false};
const Info<bool> MAIN_SHOW_LAG{{System::Main, "General", "ShowLag"}, false};
const Info<bool> MAIN_OSD_MESSAGES{{System::Main, "Interface", "OnScreenDisplayMessages"}, true};
const Info<int> MAIN_OSD_FONT_SIZE{{System::Main, "Settings", "OSDFontSize"}, 13};
const Info<bool> MAIN_MOVIE_DUMP_FRAMES{{System::Main, "Movie", "DumpFrames"}, false};
const Info<bool> MAIN_MOVIE_DUMP_FRAMES_SILENT{{System::Main, "Movie", "DumpFramesSilent"}, false};
const Info<bool> MAIN_MOVIE_SHOW_INPUT_DISPLAY{{System::Main, "Movie", "ShowInputDisplay"}, false};
const Info<bool> MAIN_MOVIE_SHOW_RTC{{System::Main, "Movie", "ShowRTC"}, false};
const Info<bool> MAIN_MOVIE_SHOW_RERECORD{{System::Main, "Movie", "ShowRerecord"}, false};
const Info<bool> MAIN_MOVIE_SHOW_OSD{{System::Main, "Movie", "ShowMovieWindow"}, false};

const Info<bool> SYSCONF_WIDESCREEN{{System::SYSCONF, "IPL", "AR"}, true};

GPUDeterminismMode GetGPUDeterminismMode()
{
  const std::string mode = Config::Get(Config::MAIN_GPU_DETERMINISM_MODE);
  if (mode == "none")
    return GPUDeterminismMode::Disabled;
  if (mode == "fake-completion")
    return GPUDeterminismMode::FakeCompletion;
  return GPUDeterminismMode::Auto;
}
}  // namespace Config

// ---------------------------------------------------------------------------------------------
// Small stand-ins

ControllerInterface g_controller_interface;
bool IsPlayingBackFifologWithBrokenEFBCopies = false;

namespace UICommon
{
std::string FormatSize(u64 bytes, int decimals)
{
  static constexpr const char* units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
  double value = static_cast<double>(bytes);
  int unit = 0;
  while (value >= 1024.0 && unit < 4)
  {
    value /= 1024.0;
    ++unit;
  }
  return fmt::format("{:.{}f} {}", value, unit == 0 ? 0 : decimals, units[unit]);
}
}  // namespace UICommon

// Netplay golf mode isn't part of the native build; the overlay pointer stays empty.
std::unique_ptr<NetPlayGolfUI> g_netplay_golf_ui;
NetPlayGolfUI::~NetPlayGolfUI() = default;
void NetPlayGolfUI::Display()
{
}

// ---------------------------------------------------------------------------------------------
// Core/HW/ProcessorInterface.h

#include "Core/HW/GPFifo.h"
#include "Core/HW/MMIO.h"
#include "VideoCommon/AsyncRequests.h"
#include "VideoCommon/CommandProcessor.h"
#include "VideoCommon/Fifo.h"

namespace ProcessorInterface
{
ProcessorInterfaceManager::ProcessorInterfaceManager(Core::System& system) : m_system(system)
{
}

void ProcessorInterfaceManager::Init()
{
  m_fifo_cpu_base = 0;
  m_fifo_cpu_end = 0;
  m_fifo_cpu_write_pointer = 0;
}

void ProcessorInterfaceManager::RegisterMMIO(MMIO::Mapping* mmio, u32 base)
{
  mmio->Register(base | PI_FIFO_BASE, MMIO::DirectRead<u32>(&m_fifo_cpu_base),
                 MMIO::DirectWrite<u32>(&m_fifo_cpu_base, 0xFFFFFFE0));
  mmio->Register(base | PI_FIFO_END, MMIO::DirectRead<u32>(&m_fifo_cpu_end),
                 MMIO::DirectWrite<u32>(&m_fifo_cpu_end, 0xFFFFFFE0));
  mmio->Register(base | PI_FIFO_WPTR, MMIO::DirectRead<u32>(&m_fifo_cpu_write_pointer),
                 MMIO::DirectWrite<u32>(&m_fifo_cpu_write_pointer, 0xFFFFFFE0));
  // Same as Dolphin's ProcessorInterface: used by GXAbortFrame.
  mmio->Register(base | PI_FIFO_RESET, MMIO::InvalidRead<u32>(),
                 MMIO::ComplexWrite<u32>([](Core::System& system, u32, u32 val) {
                   if ((val & 1) != 0)
                   {
                     system.GetGPFifo().ResetGatherPipe();
                     system.GetCommandProcessor().ResetFifo();
                     AsyncRequests::GetInstance()->PushEvent(
                         [] { Core::System::GetInstance().GetFifo().ResetVideoBuffer(); });
                   }
                 }));
}

void ProcessorInterfaceManager::SetInterrupt(u32 cause_mask, bool set)
{
  if (auto* host = Host())
    host->SetInterrupt(cause_mask, set);
}
}  // namespace ProcessorInterface
