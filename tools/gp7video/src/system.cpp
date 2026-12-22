// SPDX-License-Identifier: GPL-2.0-or-later
// The small Core::System of the native video build.

#include "Core/System.h"

#include "Core/CoreTiming.h"
#include "Core/FifoPlayer/FifoPlayer.h"
#include "Core/FifoPlayer/FifoRecorder.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SystemTimers.h"
#include "Core/HW/VideoInterface.h"
#include "Core/Movie.h"
#include "Core/PowerPC/PowerPC.h"

#include "VideoCommon/CommandProcessor.h"
#include "VideoCommon/Fifo.h"
#include "VideoCommon/GeometryShaderManager.h"
#include "VideoCommon/PerformanceMetrics.h"
#include "VideoCommon/PixelEngine.h"
#include "VideoCommon/PixelShaderManager.h"
#include "VideoCommon/Resources/CustomResourceManager.h"
#include "VideoCommon/VertexShaderManager.h"
#include "VideoCommon/VideoEvents.h"
#include "VideoCommon/XFStateManager.h"

namespace Core
{
struct System::Impl
{
  explicit Impl(System& system)
      : m_core_timing(system), m_command_processor{system}, m_fifo{system}, m_gp_fifo(system),
        m_memory(system), m_pixel_engine{system}, m_processor_interface(system),
        m_system_timers(system), m_video_interface(system)
  {
  }

  VideoEvents m_video_events;
  CoreTiming::CoreTimingManager m_core_timing;
  CommandProcessor::CommandProcessorManager m_command_processor;
  Fifo::FifoManager m_fifo;
  FifoPlayer m_fifo_player;
  FifoRecorder m_fifo_recorder;
  GeometryShaderManager m_geometry_shader_manager;
  GPFifo::GPFifoManager m_gp_fifo;
  Memory::MemoryManager m_memory;
  Movie::MovieManager m_movie;
  PerformanceMetrics m_perf_metrics;
  PixelEngine::PixelEngineManager m_pixel_engine;
  PixelShaderManager m_pixel_shader_manager;
  PowerPC::PowerPCState m_ppc_state;
  ProcessorInterface::ProcessorInterfaceManager m_processor_interface;
  SystemTimers::SystemTimersManager m_system_timers;
  VertexShaderManager m_vertex_shader_manager;
  XFStateManager m_xf_state_manager;
  VideoInterface::VideoInterfaceManager m_video_interface;
  VideoCommon::CustomResourceManager m_custom_resource_manager;
};

System::System() : m_impl{std::make_unique<Impl>(*this)}
{
}

System::~System() = default;

CommandProcessor::CommandProcessorManager& System::GetCommandProcessor() const
{
  return m_impl->m_command_processor;
}
CoreTiming::CoreTimingManager& System::GetCoreTiming() const
{
  return m_impl->m_core_timing;
}
Fifo::FifoManager& System::GetFifo() const
{
  return m_impl->m_fifo;
}
FifoPlayer& System::GetFifoPlayer() const
{
  return m_impl->m_fifo_player;
}
FifoRecorder& System::GetFifoRecorder() const
{
  return m_impl->m_fifo_recorder;
}
GeometryShaderManager& System::GetGeometryShaderManager() const
{
  return m_impl->m_geometry_shader_manager;
}
GPFifo::GPFifoManager& System::GetGPFifo() const
{
  return m_impl->m_gp_fifo;
}
Memory::MemoryManager& System::GetMemory() const
{
  return m_impl->m_memory;
}
Movie::MovieManager& System::GetMovie() const
{
  return m_impl->m_movie;
}
PerformanceMetrics& System::GetPerfMetrics() const
{
  return m_impl->m_perf_metrics;
}
PixelEngine::PixelEngineManager& System::GetPixelEngine() const
{
  return m_impl->m_pixel_engine;
}
PixelShaderManager& System::GetPixelShaderManager() const
{
  return m_impl->m_pixel_shader_manager;
}
PowerPC::PowerPCState& System::GetPPCState() const
{
  return m_impl->m_ppc_state;
}
ProcessorInterface::ProcessorInterfaceManager& System::GetProcessorInterface() const
{
  return m_impl->m_processor_interface;
}
SystemTimers::SystemTimersManager& System::GetSystemTimers() const
{
  return m_impl->m_system_timers;
}
VertexShaderManager& System::GetVertexShaderManager() const
{
  return m_impl->m_vertex_shader_manager;
}
XFStateManager& System::GetXFStateManager() const
{
  return m_impl->m_xf_state_manager;
}
VideoInterface::VideoInterfaceManager& System::GetVideoInterface() const
{
  return m_impl->m_video_interface;
}
VideoCommon::CustomResourceManager& System::GetCustomResourceManager() const
{
  return m_impl->m_custom_resource_manager;
}
VideoEvents& System::GetVideoEvents() const
{
  return m_impl->m_video_events;
}
}  // namespace Core

VideoEvents& GetVideoEvents()
{
  return Core::System::GetInstance().GetVideoEvents();
}
