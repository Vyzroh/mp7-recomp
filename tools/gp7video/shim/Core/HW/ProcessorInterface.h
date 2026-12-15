// SPDX-License-Identifier: GPL-2.0-or-later
// Stand-in for Dolphin's Core/HW/ProcessorInterface.h. The video library keeps only the CPU
// FIFO registers; the interrupt cause and mask registers belong to the host.
#pragma once

#include "Common/CommonTypes.h"

namespace Core
{
class System;
}
namespace MMIO
{
class Mapping;
}

namespace ProcessorInterface
{
enum InterruptCause
{
  INT_CAUSE_PI = 0x1,
  INT_CAUSE_RSW = 0x2,
  INT_CAUSE_DI = 0x4,
  INT_CAUSE_SI = 0x8,
  INT_CAUSE_EXI = 0x10,
  INT_CAUSE_AI = 0x20,
  INT_CAUSE_DSP = 0x40,
  INT_CAUSE_MEMORY = 0x80,
  INT_CAUSE_VI = 0x100,
  INT_CAUSE_PE_TOKEN = 0x200,
  INT_CAUSE_PE_FINISH = 0x400,
  INT_CAUSE_CP = 0x800,
  INT_CAUSE_DEBUG = 0x1000,
  INT_CAUSE_HSP = 0x2000,
  INT_CAUSE_WII_IPC = 0x4000,
  INT_CAUSE_RST_BUTTON = 0x10000
};

enum
{
  PI_INTERRUPT_CAUSE = 0x00,
  PI_INTERRUPT_MASK = 0x04,
  PI_FIFO_BASE = 0x0C,
  PI_FIFO_END = 0x10,
  PI_FIFO_WPTR = 0x14,
  PI_FIFO_RESET = 0x18,
};

class ProcessorInterfaceManager
{
public:
  explicit ProcessorInterfaceManager(Core::System& system);
  ProcessorInterfaceManager(const ProcessorInterfaceManager&) = delete;
  ProcessorInterfaceManager& operator=(const ProcessorInterfaceManager&) = delete;

  void Init();
  // Registers only the FIFO registers (base | 0x0C .. 0x18).
  void RegisterMMIO(MMIO::Mapping* mmio, u32 base);
  // Forwards to gp7video::VideoHost::SetInterrupt.
  void SetInterrupt(u32 cause_mask, bool set = true);

  u32 m_fifo_cpu_base = 0;
  u32 m_fifo_cpu_end = 0;
  u32 m_fifo_cpu_write_pointer = 0;

private:
  Core::System& m_system;
};
}  // namespace ProcessorInterface
