// Types and memory views shared by the native audio code. No emulator headers.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace gp7audio {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s8 = std::int8_t;
using s16 = std::int16_t;
using s32 = std::int32_t;
using s64 = std::int64_t;

inline u16 Swap16(u16 v) { return static_cast<u16>((v >> 8) | (v << 8)); }
inline u32 Swap32(u32 v) {
  return (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24);
}
template <typename T> T SwapValue(T v) {
  static_assert(sizeof(T) == 2 || sizeof(T) == 4);
  if constexpr (sizeof(T) == 2)
    return std::bit_cast<T>(Swap16(std::bit_cast<u16>(v)));
  else
    return std::bit_cast<T>(Swap32(std::bit_cast<u32>(v)));
}

// Guest main memory as the DSP sees it: physical addresses (the top two bits are
// ignored, as for the console's DMA engines). Out-of-range reads give zeros and
// out-of-range writes are dropped.
class GuestMemory {
public:
  virtual ~GuestMemory() = default;
  // A pointer to `size` readable bytes at `address`, or nullptr.
  virtual const u8 *ReadRange(u32 address, u32 size) = 0;
  // A pointer to `size` writable bytes at `address`, or nullptr.
  virtual u8 *WriteRange(u32 address, u32 size) = 0;

  static constexpr u32 Physical(u32 address) { return address & 0x3FFFFFFFu; }

  // The names follow the emulator's memory manager, so the lifted code reads the same.
  template <typename T> void CopyFromEmuSwapped(T *dst, u32 address, std::size_t bytes) {
    const u8 *src = ReadRange(address, static_cast<u32>(bytes));
    if (!src) {
      std::memset(dst, 0, bytes);
      return;
    }
    for (std::size_t i = 0; i < bytes / sizeof(T); ++i) {
      T value;
      std::memcpy(&value, src + i * sizeof(T), sizeof(T));
      dst[i] = SwapValue(value);
    }
  }
  template <typename T> void CopyToEmuSwapped(u32 address, const T *src, std::size_t bytes) {
    u8 *dst = WriteRange(address, static_cast<u32>(bytes));
    if (!dst)
      return;
    for (std::size_t i = 0; i < bytes / sizeof(T); ++i) {
      const T value = SwapValue(src[i]);
      std::memcpy(dst + i * sizeof(T), &value, sizeof(T));
    }
  }
  void CopyToEmu(u32 address, const void *src, std::size_t bytes) {
    if (u8 *dst = WriteRange(address, static_cast<u32>(bytes)))
      std::memcpy(dst, src, bytes);
  }
  // Big-endian 32-bit words, as the lifted code reads them through a pointer.
  s32 ReadS32(u32 address) {
    const u8 *p = ReadRange(address, 4);
    if (!p)
      return 0;
    u32 v;
    std::memcpy(&v, p, 4);
    return static_cast<s32>(Swap32(v));
  }
  u16 ReadU16(u32 address) {
    const u8 *p = ReadRange(address, 2);
    if (!p)
      return 0;
    u16 v;
    std::memcpy(&v, p, 2);
    return Swap16(v);
  }
};

// Direct view of guest RAM.
class DirectMemory final : public GuestMemory {
public:
  DirectMemory() = default;
  DirectMemory(u8 *ram, u32 size) : m_ram(ram), m_size(size) {}
  void Set(u8 *ram, u32 size) {
    m_ram = ram;
    m_size = size;
  }
  const u8 *ReadRange(u32 address, u32 size) override { return Range(address, size); }
  u8 *WriteRange(u32 address, u32 size) override { return Range(address, size); }

private:
  u8 *Range(u32 address, u32 size) const {
    const u32 offset = Physical(address);
    return m_ram && offset <= m_size && size <= m_size - offset ? m_ram + offset : nullptr;
  }
  u8 *m_ram = nullptr;
  u32 m_size = 0;
};

// Audio RAM. The console has 16 MB; addresses wrap with the mask.
struct Aram {
  u8 *data = nullptr;
  u32 mask = 0x00FFFFFF;
  bool writable = true;
  u8 Read(u32 address) const { return data ? data[address & mask] : 0; }
  void Write(u32 address, u8 value) {
    if (data && writable)
      data[address & mask] = value;
  }
};

// The console's Ector hash, which identifies DSP programs.
inline u32 HashEctor(const u8 *data, std::size_t length) {
  u32 crc = 0;
  for (std::size_t i = 0; i < length; ++i) {
    crc ^= data[i];
    crc = (crc << 3) | (crc >> 29);
  }
  return crc;
}

} // namespace gp7audio
