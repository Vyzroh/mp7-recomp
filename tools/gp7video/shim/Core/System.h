// SPDX-License-Identifier: GPL-2.0-or-later
// Stand-in for Dolphin's Core/System.h in the native video build. It owns only the video
// objects and small facades that forward to gp7video::VideoHost. Same getters as Dolphin's,
// so VideoCommon compiles unchanged.
#pragma once

#include <memory>

class GeometryShaderManager;
class PerformanceMetrics;
class PixelShaderManager;
class VertexShaderManager;
struct VideoEvents;
class XFStateManager;
class FifoPlayer;
class FifoRecorder;

namespace CommandProcessor
{
class CommandProcessorManager;
}
namespace CoreTiming
{
class CoreTimingManager;
}
namespace Fifo
{
class FifoManager;
}
namespace GPFifo
{
class GPFifoManager;
}
namespace Memory
{
class MemoryManager;
}
namespace Movie
{
class MovieManager;
}
namespace PixelEngine
{
class PixelEngineManager;
}
namespace PowerPC
{
struct PowerPCState;
}
namespace ProcessorInterface
{
class ProcessorInterfaceManager;
}
namespace SystemTimers
{
class SystemTimersManager;
}
namespace VideoCommon
{
class CustomResourceManager;
}
namespace VideoInterface
{
class VideoInterfaceManager;
}

namespace Core
{
class System
{
public:
  ~System();

  System(const System&) = delete;
  System& operator=(const System&) = delete;
  System(System&&) = delete;
  System& operator=(System&&) = delete;

  static System& GetInstance()
  {
    static System instance;
    return instance;
  }

  bool IsDualCoreMode() const { return m_dual_core; }
  void SetDualCoreMode(bool dual_core) { m_dual_core = dual_core; }
  bool IsMMUMode() const { return false; }
  bool IsPauseOnPanicMode() const { return false; }
  bool IsMIOS() const { return false; }
  bool IsTriforce() const { return false; }
  bool IsWii() const { return false; }

  CommandProcessor::CommandProcessorManager& GetCommandProcessor() const;
  CoreTiming::CoreTimingManager& GetCoreTiming() const;
  Fifo::FifoManager& GetFifo() const;
  FifoPlayer& GetFifoPlayer() const;
  FifoRecorder& GetFifoRecorder() const;
  GeometryShaderManager& GetGeometryShaderManager() const;
  GPFifo::GPFifoManager& GetGPFifo() const;
  Memory::MemoryManager& GetMemory() const;
  Movie::MovieManager& GetMovie() const;
  PerformanceMetrics& GetPerfMetrics() const;
  PixelEngine::PixelEngineManager& GetPixelEngine() const;
  PixelShaderManager& GetPixelShaderManager() const;
  PowerPC::PowerPCState& GetPPCState() const;
  ProcessorInterface::ProcessorInterfaceManager& GetProcessorInterface() const;
  SystemTimers::SystemTimersManager& GetSystemTimers() const;
  VertexShaderManager& GetVertexShaderManager() const;
  XFStateManager& GetXFStateManager() const;
  VideoInterface::VideoInterfaceManager& GetVideoInterface() const;
  VideoCommon::CustomResourceManager& GetCustomResourceManager() const;
  VideoEvents& GetVideoEvents() const;

private:
  System();

  struct Impl;
  std::unique_ptr<Impl> m_impl;
  bool m_dual_core = false;
};
}  // namespace Core
