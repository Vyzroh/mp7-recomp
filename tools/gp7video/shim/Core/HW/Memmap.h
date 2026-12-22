// SPDX-License-Identifier: GPL-2.0-or-later
// Stand-in for Dolphin's Core/HW/Memmap.h: MEM1 only, owned by the host.
#pragma once
#include "Common/MathUtil.h"
#include "Common/Swap.h"

#include <cstddef>
#include <span>

#include "Common/CommonTypes.h"

namespace Core
{
class System;
}

namespace Memory
{
class MemoryManager
{
public:
  explicit MemoryManager(Core::System& system);
  MemoryManager(const MemoryManager&) = delete;
  MemoryManager& operator=(const MemoryManager&) = delete;

  // Called by gp7video::Init with the host's RAM.
  void SetRam(u8* ram, u32 size)
  {
    m_ram = ram;
    m_ram_size = size;
  }

  u32 GetRamSizeReal() const { return m_ram_size; }
  u32 GetRamSize() const { return m_ram_size; }
  u32 GetRamMask() const { return m_ram_size - 1; }
  u8*& GetRAM() { return m_ram; }

  std::span<u8> GetSpanForAddress(u32 address) const;
  u8* GetPointerForRange(u32 address, size_t size) const;
  void CopyFromEmu(void* data, u32 address, size_t size) const;
  void CopyToEmu(u32 address, const void* data, size_t size);

private:
  u8* m_ram = nullptr;
  u32 m_ram_size = 0;
};
}  // namespace Memory
