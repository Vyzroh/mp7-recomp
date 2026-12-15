// Guest memory for checking the native mixer against another one.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <algorithm>
#include <cstring>
#include <vector>

#include "ax_common.hpp"

namespace gp7audio {

// Guest memory for the shadow mixer: reads see guest RAM as it was before the
// emulator's mixer ran, plus the shadow's own writes; writes never reach RAM.
class ShadowMemory final : public GuestMemory {
public:
  static constexpr u32 kPage = 4096;

  void Attach(u8 *ram, u32 size) {
    m_ram = ram;
    m_size = size;
    m_copy.assign(size, 0);
    m_written.assign((size + 63) / 64, 0);
    m_valid.assign((size + kPage - 1) / kPage, 0);
    m_touched.clear();
  }
  const u8 *ReadRange(u32 address, u32 size) override { return Prepare(address, size, false); }
  u8 *WriteRange(u32 address, u32 size) override { return Prepare(address, size, true); }
  bool Dirty() const { return !m_touched.empty(); }

  struct Result {
    u64 written = 0;
    u64 different = 0;
    u32 first_address = 0;
    u8 expected = 0, got = 0;
  };
  // Compares the bytes the shadow wrote with guest RAM, then forgets them.
  Result CompareAndReset() {
    Result result;
    for (const u32 page : m_touched) {
      const u32 begin = page * kPage, end = std::min(m_size, begin + kPage);
      for (u32 a = begin; a < end; ++a) {
        if (!(m_written[a / 64] >> (a % 64) & 1))
          continue;
        ++result.written;
        if (m_copy[a] != m_ram[a]) {
          if (result.different++ == 0) {
            result.first_address = a;
            result.expected = m_ram[a];
            result.got = m_copy[a];
          }
        }
      }
      for (u32 w = begin / 64; w < (end + 63) / 64; ++w)
        m_written[w] = 0;
      m_valid[page] = 0;
    }
    m_touched.clear();
    return result;
  }

private:
  u8 *Prepare(u32 address, u32 size, bool write) {
    const u32 offset = Physical(address);
    if (!m_ram || offset > m_size || size > m_size - offset)
      return nullptr;
    if (size == 0)
      return m_copy.data() + offset;
    for (u32 page = offset / kPage; page <= (offset + size - 1) / kPage; ++page) {
      if (!m_valid[page]) {
        const u32 begin = page * kPage;
        std::memcpy(m_copy.data() + begin, m_ram + begin, std::min(kPage, m_size - begin));
        m_valid[page] = 1;
        m_touched.push_back(page);
      }
    }
    if (write) {
      for (u32 a = offset; a < offset + size; ++a)
        m_written[a / 64] |= u64{1} << (a % 64);
    }
    return m_copy.data() + offset;
  }

  u8 *m_ram = nullptr;
  u32 m_size = 0;
  std::vector<u8> m_copy;
  std::vector<u64> m_written;
  std::vector<u8> m_valid;
  std::vector<u32> m_touched;
};

} // namespace gp7audio
