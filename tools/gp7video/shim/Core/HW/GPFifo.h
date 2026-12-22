// SPDX-License-Identifier: GPL-2.0-or-later
// Stand-in for Dolphin's Core/HW/GPFifo.h. Same API; the buffer and its fill count live here
// instead of in the PowerPC state, and there is no JIT to notify.
#pragma once

#include <cstddef>

#include "Common/CommonTypes.h"

namespace Core
{
class System;
}

namespace GPFifo
{
constexpr u32 GATHER_PIPE_PHYSICAL_ADDRESS = 0x0C008000;

constexpr u32 GATHER_PIPE_SIZE = 32;
constexpr u32 GATHER_PIPE_EXTRA_SIZE = GATHER_PIPE_SIZE * 16;

class GPFifoManager final
{
public:
  explicit GPFifoManager(Core::System& system);

  void Init();
  void ResetGatherPipe();
  void UpdateGatherPipe();
  void CheckGatherPipe();
  void FastCheckGatherPipe();

  bool IsBNE() const;

  // The buffer and its fill count, for the guest thread's inline pipe stores
  // (GXRuntime cpu.h gather_pipe_store). They behave exactly like Write8..Write64.
  u8* GatherPipeBuffer() { return m_gather_pipe; }
  size_t* GatherPipeCount() { return &m_count; }

  // Values as the guest stored them; written to the pipe in guest (big-endian) byte order.
  void Write8(u8 value);
  void Write16(u16 value);
  void Write32(u32 value);
  void Write64(u64 value);

private:
  alignas(GATHER_PIPE_SIZE) u8 m_gather_pipe[GATHER_PIPE_EXTRA_SIZE]{};
  size_t m_count = 0;

  Core::System& m_system;
};
}  // namespace GPFifo
