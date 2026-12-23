// Explicit little-endian binary reader/writer for save states.
// No raw C++ struct dumps; every read checks bounds without overflow.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace gp7 {

class StateWriter {
public:
  void Reserve(std::size_t bytes) { m_data.reserve(bytes); }

  void WriteU8(std::uint8_t v) { m_data.push_back(v); }
  void WriteBool(bool v) { WriteU8(v ? 1u : 0u); }
  void WriteU16(std::uint16_t v) {
    m_data.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    m_data.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
  }
  void WriteU32(std::uint32_t v) {
    for (int i = 0; i < 4; ++i)
      m_data.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu));
  }
  void WriteU64(std::uint64_t v) {
    for (int i = 0; i < 8; ++i)
      m_data.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu));
  }
  void WriteS16(std::int16_t v) { WriteU16(static_cast<std::uint16_t>(v)); }
  void WriteS32(std::int32_t v) { WriteU32(static_cast<std::uint32_t>(v)); }
  void WriteS64(std::int64_t v) { WriteU64(static_cast<std::uint64_t>(v)); }
  void WriteF64(double v) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    WriteU64(bits);
  }
  void WriteBytes(const void *src, std::size_t len) {
    if (len == 0)
      return;
    const auto *p = static_cast<const std::uint8_t *>(src);
    m_data.insert(m_data.end(), p, p + len);
  }
  void WriteString(const std::string &s) {
    WriteU32(static_cast<std::uint32_t>(s.size()));
    WriteBytes(s.data(), s.size());
  }

  std::vector<std::uint8_t> &Data() { return m_data; }
  const std::vector<std::uint8_t> &Data() const { return m_data; }
  std::size_t Size() const { return m_data.size(); }

private:
  std::vector<std::uint8_t> m_data;
};

class StateReader {
public:
  StateReader(const std::uint8_t *data, std::size_t size) : m_data(data), m_size(size) {}

  bool Ok() const { return m_ok; }
  std::size_t Position() const { return m_pos; }
  std::size_t Remaining() const { return m_pos <= m_size ? m_size - m_pos : 0; }
  bool AtEnd() const { return m_ok && m_pos == m_size; }

  bool ReadU8(std::uint8_t &out) {
    if (!Need(1))
      return false;
    out = m_data[m_pos++];
    return true;
  }
  bool ReadBool(bool &out) {
    std::uint8_t v = 0;
    if (!ReadU8(v) || v > 1u) {
      m_ok = false;
      return false;
    }
    out = v != 0;
    return true;
  }
  bool ReadU16(std::uint16_t &out) {
    if (!Need(2))
      return false;
    out = static_cast<std::uint16_t>(m_data[m_pos]) |
          static_cast<std::uint16_t>(static_cast<std::uint16_t>(m_data[m_pos + 1]) << 8);
    m_pos += 2;
    return true;
  }
  bool ReadU32(std::uint32_t &out) {
    if (!Need(4))
      return false;
    out = static_cast<std::uint32_t>(m_data[m_pos]) |
          (static_cast<std::uint32_t>(m_data[m_pos + 1]) << 8) |
          (static_cast<std::uint32_t>(m_data[m_pos + 2]) << 16) |
          (static_cast<std::uint32_t>(m_data[m_pos + 3]) << 24);
    m_pos += 4;
    return true;
  }
  bool ReadU64(std::uint64_t &out) {
    if (!Need(8))
      return false;
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i)
      v |= static_cast<std::uint64_t>(m_data[m_pos + i]) << (8 * i);
    m_pos += 8;
    out = v;
    return true;
  }
  bool ReadS16(std::int16_t &out) {
    std::uint16_t v = 0;
    if (!ReadU16(v))
      return false;
    out = static_cast<std::int16_t>(v);
    return true;
  }
  bool ReadS32(std::int32_t &out) {
    std::uint32_t v = 0;
    if (!ReadU32(v))
      return false;
    out = static_cast<std::int32_t>(v);
    return true;
  }
  bool ReadS64(std::int64_t &out) {
    std::uint64_t v = 0;
    if (!ReadU64(v))
      return false;
    out = static_cast<std::int64_t>(v);
    return true;
  }
  bool ReadF64(double &out) {
    std::uint64_t bits = 0;
    if (!ReadU64(bits))
      return false;
    std::memcpy(&out, &bits, sizeof(out));
    return true;
  }
  bool ReadBytes(void *dst, std::size_t len) {
    if (!Need(len))
      return false;
    if (len > 0)
      std::memcpy(dst, m_data + m_pos, len);
    m_pos += len;
    return true;
  }
  bool ReadString(std::string &out, std::size_t max_len) {
    std::uint32_t len = 0;
    if (!ReadU32(len) || len > max_len || !Need(len)) {
      m_ok = false;
      return false;
    }
    out.assign(reinterpret_cast<const char *>(m_data + m_pos), len);
    m_pos += len;
    return true;
  }
  bool Skip(std::size_t len) {
    if (!Need(len))
      return false;
    m_pos += len;
    return true;
  }
  const std::uint8_t *Slice(std::size_t len) {
    if (!Need(len))
      return nullptr;
    const std::uint8_t *p = m_data + m_pos;
    m_pos += len;
    return p;
  }

private:
  bool Need(std::size_t len) {
    if (!m_ok || m_pos > m_size || len > m_size - m_pos) {
      m_ok = false;
      return false;
    }
    return true;
  }

  const std::uint8_t *m_data = nullptr;
  std::size_t m_size = 0;
  std::size_t m_pos = 0;
  bool m_ok = true;
};

} // namespace gp7
