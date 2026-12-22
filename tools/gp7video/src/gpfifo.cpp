// SPDX-License-Identifier: GPL-2.0-or-later
// Write-gather pipe, following Dolphin's Core/HW/GPFifo.cpp, with the fill count kept here
// instead of in the PowerPC state.

#include "Core/HW/GPFifo.h"

#include <cstring>

#include "Common/Swap.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/System.h"
#include "VideoCommon/CommandProcessor.h"

namespace GPFifo
{
GPFifoManager::GPFifoManager(Core::System& system) : m_system(system)
{
}

void GPFifoManager::Init()
{
  ResetGatherPipe();
  std::memset(m_gather_pipe, 0, sizeof(m_gather_pipe));
}

void GPFifoManager::ResetGatherPipe()
{
  m_count = 0;
}

bool GPFifoManager::IsBNE() const
{
  // Dolphin always reports an empty buffer: GXRedirectWriteGatherPipe and
  // GXRestoreWriteGatherPipe wait for the bit to clear. Keep the same behaviour.
  return false;
}

void GPFifoManager::UpdateGatherPipe()
{
  auto& memory = m_system.GetMemory();
  auto& processor_interface = m_system.GetProcessorInterface();

  size_t pipe_count = m_count;
  size_t processed;
  for (processed = 0; pipe_count >= GATHER_PIPE_SIZE; processed += GATHER_PIPE_SIZE)
  {
    memory.CopyToEmu(processor_interface.m_fifo_cpu_write_pointer, m_gather_pipe + processed,
                     GATHER_PIPE_SIZE);
    pipe_count -= GATHER_PIPE_SIZE;

    if (processor_interface.m_fifo_cpu_write_pointer == processor_interface.m_fifo_cpu_end)
      processor_interface.m_fifo_cpu_write_pointer = processor_interface.m_fifo_cpu_base;
    else
      processor_interface.m_fifo_cpu_write_pointer += GATHER_PIPE_SIZE;

    m_system.GetCommandProcessor().GatherPipeBursted();
  }

  std::memmove(m_gather_pipe, m_gather_pipe + processed, pipe_count);
  m_count = pipe_count;
}

void GPFifoManager::FastCheckGatherPipe()
{
  if (m_count >= GATHER_PIPE_SIZE)
    UpdateGatherPipe();
}

void GPFifoManager::CheckGatherPipe()
{
  FastCheckGatherPipe();
}

void GPFifoManager::Write8(const u8 value)
{
  m_gather_pipe[m_count] = value;
  m_count += sizeof(u8);
  CheckGatherPipe();
}

void GPFifoManager::Write16(u16 value)
{
  value = Common::swap16(value);
  std::memcpy(m_gather_pipe + m_count, &value, sizeof(u16));
  m_count += sizeof(u16);
  CheckGatherPipe();
}

void GPFifoManager::Write32(u32 value)
{
  value = Common::swap32(value);
  std::memcpy(m_gather_pipe + m_count, &value, sizeof(u32));
  m_count += sizeof(u32);
  CheckGatherPipe();
}

void GPFifoManager::Write64(u64 value)
{
  value = Common::swap64(value);
  std::memcpy(m_gather_pipe + m_count, &value, sizeof(u64));
  m_count += sizeof(u64);
  CheckGatherPipe();
}
}  // namespace GPFifo
