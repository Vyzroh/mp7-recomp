// Graphics without a renderer: the gather pipe goes to the FIFO in guest RAM as
// on the console (so display lists and the PI write pointer work), and the BP
// commands that end a frame raise their interrupts. Nothing is drawn.
//
// The console library writes a BP command as a 1-byte 0x61 followed by a 4-byte
// register value, so that pair is what is watched for; vertex data written the
// same way could look alike [assumed rare enough for a stand-in].
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "devices.hpp"
#include "gp7runtime/state_io.hpp"

namespace gp7 {
namespace {

constexpr u32 kPeDone = 0x45, kPeTokenInt = 0x47, kPeToken = 0x48;
// PE control (0x0C00100A): token and finish interrupt enables and status.
constexpr u16 kTokenEnable = 0x1, kFinishEnable = 0x2, kTokenStatus = 0x4, kFinishStatus = 0x8;
constexpr s64 kFinishDelay = 500;  // cycles, as the emulator's single-core path

class NullVideo final : public VideoPort {
public:
  explicit NullVideo(Machine &machine) : m_machine(machine) {
    m_machine.RegisterEventId(event_id::kNullVideoFinish, OnFinish, this);
    m_machine.RegisterEventId(event_id::kNullVideoToken, OnToken, this);
  }

  void PipeWrite(u64 value, u32 size) override {
    u8 bytes[8];
    StoreBig(bytes, value, size);
    for (u32 i = 0; i < size; ++i) {
      m_pipe[m_count++] = bytes[i];
      if (m_count == m_pipe.size())
        Burst();
    }
    if (size == 1 && value == 0x61) {
      m_bp_next = true;
      return;
    }
    if (m_bp_next && size == 4)
      Bp(static_cast<u32>(value));
    m_bp_next = false;
  }
  bool PipeHasData() override { return false; }
  void PipeReset() override { m_count = 0; }

  u64 Read(u32 physical, u32 size) override {
    const u32 at = physical & 0x3FFF;
    if (at >= 0x300C && at < 0x301C) {  // PI FIFO
      const u32 word = m_pi[(at - 0x300C) / 4];
      return size == 4 ? word : (at & 2 ? word & 0xFFFF : word >> 16);
    }
    if (at < 0x1000) {
      if (at == 0x00)
        return 0x000C;  // CP status: read and command idle [assumed enough]
      return at + size <= m_cp.size() ? LoadBig(m_cp.data() + at, size) : 0;
    }
    const u32 pe = at - 0x1000;
    if (pe == 0x0A)  // the status bits are write-only, as the emulator has them
      return m_pe_control & (kTokenEnable | kFinishEnable);
    if (pe == 0x0E)
      return m_token;
    return pe + size <= m_pe.size() ? LoadBig(m_pe.data() + pe, size) : 0;
  }

  void Write(u32 physical, u64 value, u32 size) override {
    const u32 at = physical & 0x3FFF;
    if (at >= 0x300C && at < 0x301C) {
      const u32 index = (at - 0x300C) / 4;
      if (index < 3)
        m_pi[index] = static_cast<u32>(value) & 0xFFFFFFE0u;
      else if (value & 1)
        m_count = 0;  // FIFO reset (GXAbortFrame)
      return;
    }
    if (at < 0x1000) {
      if (at + size <= m_cp.size())
        StoreBig(m_cp.data() + at, value, size);
      return;
    }
    const u32 pe = at - 0x1000;
    if (pe == 0x0A) {
      const u16 v = static_cast<u16>(value);
      if (std::getenv("GP7_VIDEO_LOG"))
        std::fprintf(stderr, "[video] pe control write %04X (size %u) was %04X\n", v, size, m_pe_control);
      // Enables are written; status bits clear when written with 1.
      m_pe_control = static_cast<u16>((v & (kTokenEnable | kFinishEnable)) |
                                      (m_pe_control & (kTokenStatus | kFinishStatus) & ~v));
      Update();
      return;
    }
    if (pe + size <= m_pe.size())
      StoreBig(m_pe.data() + pe, value, size);
  }

  void OutputXfb(u32, u32, u32, u32) override {}
  void EndOfField() override {}

  u8 StateVideoKind() const override { return 0; }
  u32 StateAbiTag() const override { return 1; }
  bool SaveState(std::vector<u8> &out, std::string *) override {
    StateWriter w;
    w.WriteBytes(m_pipe.data(), m_pipe.size());
    w.WriteU32(m_count);
    w.WriteBool(m_bp_next);
    for (u32 v : m_pi)
      w.WriteU32(v);
    w.WriteBytes(m_cp.data(), m_cp.size());
    w.WriteBytes(m_pe.data(), m_pe.size());
    w.WriteU16(m_pe_control);
    w.WriteU16(m_token);
    out = std::move(w.Data());
    return true;
  }
  bool ValidateState(const u8 *data, std::size_t size, std::string *error) const override {
    StateReader r(data, size);
    u32 count = 0;
    bool bp_next = false;
    u16 pe_ctrl = 0, tok = 0;
    const bool ok = r.Skip(m_pipe.size()) && r.ReadU32(count) && count <= m_pipe.size() &&
                    r.ReadBool(bp_next) && r.Skip(m_pi.size() * 4) && r.Skip(m_cp.size()) &&
                    r.Skip(m_pe.size()) && r.ReadU16(pe_ctrl) && r.ReadU16(tok) && r.AtEnd();
    if (!ok && error)
      *error = "corrupt null video state";
    return ok;
  }
  bool LoadState(const u8 *data, std::size_t size, std::string *error) override {
    if (!ValidateState(data, size, error))
      return false;
    StateReader r(data, size);
    r.ReadBytes(m_pipe.data(), m_pipe.size());
    r.ReadU32(m_count);
    r.ReadBool(m_bp_next);
    for (u32 &v : m_pi)
      r.ReadU32(v);
    r.ReadBytes(m_cp.data(), m_cp.size());
    r.ReadBytes(m_pe.data(), m_pe.size());
    r.ReadU16(m_pe_control);
    r.ReadU16(m_token);
    return true;
  }

private:
  // 32 bytes to the FIFO at the PI write pointer, wrapping at its end.
  void Burst() {
    u32 &base = m_pi[0], &end = m_pi[1], &write = m_pi[2];
    const u32 physical = write & 0x03FFFFE0u;
    if (physical + 32 <= m_machine.RamSize())
      std::memcpy(m_machine.Ram() + physical, m_pipe.data(), 32);
    write = write == end ? base : write + 32;
    m_count = 0;
  }

  void Bp(u32 command) {
    const u32 reg = command >> 24;
    static const bool log = std::getenv("GP7_VIDEO_LOG") != nullptr;
    if (log && (reg == kPeDone || reg == kPeTokenInt || reg == kPeToken))
      std::fprintf(stderr, "[video] bp %08X pe %04X at %llu\n", command, m_pe_control,
                   static_cast<unsigned long long>(m_machine.Cycles()));
    if (reg == kPeDone) {
      m_machine.Schedule(kFinishDelay, OnFinish, this, 0);
    } else if (reg == kPeTokenInt) {
      m_machine.Schedule(kFinishDelay, OnToken, this, command & 0xFFFF);
    } else if (reg == kPeToken) {
      m_token = static_cast<u16>(command);
    }
  }
  static void OnFinish(void *context, u64, s64) {
    auto *self = static_cast<NullVideo *>(context);
    if (std::getenv("GP7_VIDEO_LOG"))
      std::fprintf(stderr, "[video] finish at %llu\n", static_cast<unsigned long long>(self->m_machine.Cycles()));
    self->m_pe_control |= kFinishStatus;
    self->Update();
  }
  static void OnToken(void *context, u64 token, s64) {
    auto *self = static_cast<NullVideo *>(context);
    self->m_token = static_cast<u16>(token);
    self->m_pe_control |= kTokenStatus;
    self->Update();
  }
  void Update() {
    m_machine.SetInterrupt(irq::kPeToken,
                           (m_pe_control & kTokenStatus) && (m_pe_control & kTokenEnable));
    m_machine.SetInterrupt(irq::kPeFinish,
                           (m_pe_control & kFinishStatus) && (m_pe_control & kFinishEnable));
  }

  Machine &m_machine;
  std::array<u8, 32> m_pipe{};
  u32 m_count = 0;
  bool m_bp_next = false;
  std::array<u32, 3> m_pi{};  // FIFO base, end, write pointer
  std::array<u8, 0x80> m_cp{};
  std::array<u8, 0x100> m_pe{};
  u16 m_pe_control = 0;
  u16 m_token = 0;
};

} // namespace

std::unique_ptr<VideoPort> MakeNullVideo(Machine &machine) {
  return std::make_unique<NullVideo>(machine);
}

} // namespace gp7
