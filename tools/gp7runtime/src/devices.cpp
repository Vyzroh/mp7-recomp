#include <cstdlib>
#include <cstdio>
#include "devices.hpp"
#include "mp7_region.hpp"

#include <array>
#include <cstdio>
#include <cstring>
#include <vector>

namespace gp7 {
namespace {

// Registers that only keep what the guest wrote.
template <u32 Size>
class Plain : public RegisterWindow {
public:
  explicit Plain(u32 base) : m_base(base) {}
  u64 Read(u32 physical, u32 size) override {
    const u32 at = physical - m_base;
    return at + size <= Size ? LoadBig(m_regs.data() + at, size) : 0;
  }
  void Write(u32 physical, u64 value, u32 size) override {
    const u32 at = physical - m_base;
    if (at + size <= Size)
      StoreBig(m_regs.data() + at, value, size);
  }
  void SaveRegs(StateWriter &w) const { w.WriteBytes(m_regs.data(), m_regs.size()); }
  bool LoadRegs(StateReader &r) { return r.ReadBytes(m_regs.data(), m_regs.size()); }
  static bool ValidateRegs(StateReader &r) { return r.Skip(Size); }

protected:
  u32 Get32(u32 at) const { return static_cast<u32>(LoadBig(m_regs.data() + at, 4)); }
  void Set32(u32 at, u32 value) { StoreBig(m_regs.data() + at, value, 4); }
  u16 Get16(u32 at) const { return static_cast<u16>(LoadBig(m_regs.data() + at, 2)); }
  void Set16(u32 at, u16 value) { StoreBig(m_regs.data() + at, value, 2); }

  u32 m_base;
  std::array<u8, Size> m_regs{};
};

// ---- PI: interrupt cause and mask; the FIFO registers belong to video ------
class Pi final : public RegisterWindow {
public:
  Pi(Core &core, VideoPort &video) : m_core(core), m_video(video) {}
  u64 Read(u32 physical, u32 size) override {
    const u32 at = physical & 0xFFF;
    if (at >= 0x0C && at < 0x1C)
      return m_video.Read(physical, size);
    const u32 word = ReadWord(at & ~3u);
    return size == 4 ? word : size == 2 ? (at & 2 ? word & 0xFFFF : word >> 16) : 0;
  }
  void Write(u32 physical, u64 value, u32 size) override {
    const u32 at = physical & 0xFFF;
    if (at >= 0x0C && at < 0x1C) {
      m_video.Write(physical, value, size);
      return;
    }
    const u32 v = static_cast<u32>(value);
    switch (at) {
    case 0x00: m_core.InterruptCause() &= ~v; break;  // write 1 to clear
    case 0x04: m_core.InterruptMask() = v; break;
    case 0x24: m_reset_code = v; break;
    default: break;
    }
  }
  void SaveState(StateWriter &w) const { w.WriteU32(m_reset_code); }
  bool LoadState(StateReader &r) { return r.ReadU32(m_reset_code); }
  static bool ValidateState(StateReader &r) {
    u32 tmp = 0;
    return r.ReadU32(tmp);
  }

private:
  u32 ReadWord(u32 at) {
    switch (at) {
    case 0x00: return m_core.InterruptCause();
    case 0x04: return m_core.InterruptMask();
    case 0x24: return m_reset_code;
    case 0x2C: return 0x246500B1;  // Flipper revision C
    default: return 0;
    }
  }
  Core &m_core;
  VideoPort &m_video;
  u32 m_reset_code = 0;  // cold reset
};

// ---- VI: field timing, beam position and the four display interrupts ------
// Supports NTSC/PAL60 (59.94 Hz, 525 lines = 1050 half-lines, 8,108,100 cycles/field)
// and PAL 50 Hz (50.00 Hz, 625 lines = 1250 half-lines, 9,720,000 cycles/field),
// switching dynamically from the guest's VI registers (VTR/VTO/VTE and DCR.FMT).
// As in the emulator, the position is counted in half-lines over the whole frame
// of two fields: the odd field starts at half-line 0, the even one at half-frame.
class Vi final : public Plain<0x100> {
public:
  static constexpr u64 kNtscFieldCycles = 8'108'100;  // 486 MHz / 59.94
  static constexpr u32 kNtscFrameHalfLines = 1050;
  static constexpr u32 kNtscFieldHalfLines = kNtscFrameHalfLines / 2;
  static constexpr u64 kNtscHalfLineCycles = kNtscFieldCycles / kNtscFieldHalfLines;  // 15,444

  static constexpr u64 kPalFieldCycles = 9'720'000;  // 486 MHz / 50.00
  static constexpr u32 kPalFrameHalfLines = 1250;
  static constexpr u32 kPalFieldHalfLines = kPalFrameHalfLines / 2;
  static constexpr u64 kPalHalfLineCycles = kPalFieldCycles / kPalFieldHalfLines;  // 15,552

  Vi(Core &core, VideoPort &video)
      : Plain(0x0C002000), m_core(core), m_video(video), m_pal_50hz(mp7::ActiveRegion().pal) {
    // PAL: the display is on in PAL format (DCR.FMT 1, ENB), as the console's start-up menu
    // leaves it. With ENB clear the game's VIInit sets NTSC up and stores that as the TV
    // mode (0x800000CC), and VIConfigure then refuses the PAL mode (HuPanic).
    Set16(0x02, m_pal_50hz ? 0x0101u : 0x0000u);
    // As the emulator starts the VI: DI0 and DI1 enabled at line 1.
    Set32(0x30, 0x10010001);
    Set32(0x34, 0x10010001);
    m_core.RegisterEventId(event_id::kViHalfLine, OnHalfLine, this);
    m_core.Schedule(static_cast<s64>(HalfLineCycles()), OnHalfLine, this, 0);
  }

  void SaveState(StateWriter &w) const {
    SaveRegs(w);
    w.WriteBool(m_pal_50hz);
    w.WriteU32(m_half_line);
    w.WriteU64(m_line_start);
    for (bool s : m_status)
      w.WriteBool(s);
    w.WriteBool(m_odd_field);
  }
  static bool ValidateState(StateReader &r) {
    bool pal = false, odd = false;
    u32 half_line = 0;
    u64 line_start = 0;
    std::array<bool, 4> st{};
    if (!ValidateRegs(r) || !r.ReadBool(pal) || !r.ReadU32(half_line) || !r.ReadU64(line_start))
      return false;
    for (bool &s : st)
      if (!r.ReadBool(s))
        return false;
    if (!r.ReadBool(odd))
      return false;
    const u32 max_hl = pal ? kPalFrameHalfLines : kNtscFrameHalfLines;
    return half_line < max_hl;
  }
  bool LoadState(StateReader &r) {
    if (!LoadRegs(r) || !r.ReadBool(m_pal_50hz) || !r.ReadU32(m_half_line) || !r.ReadU64(m_line_start))
      return false;
    for (bool &s : m_status)
      if (!r.ReadBool(s))
        return false;
    return r.ReadBool(m_odd_field);
  }

  u64 FieldCycles() const { return m_pal_50hz ? kPalFieldCycles : kNtscFieldCycles; }
  u32 FrameHalfLines() const { return m_pal_50hz ? kPalFrameHalfLines : kNtscFrameHalfLines; }
  u32 FieldHalfLines() const { return m_pal_50hz ? kPalFieldHalfLines : kNtscFieldHalfLines; }
  u64 HalfLineCycles() const { return m_pal_50hz ? kPalHalfLineCycles : kNtscHalfLineCycles; }
  u64 LineCycles() const { return 2 * HalfLineCycles(); }

  u64 Read(u32 physical, u32 size) override {
    const u32 at = physical & 0xFF;
    if (at == 0x2C || at == 0x2E) {
      const u32 hlw = Get32(0x04) & 0x1FFu;
      const u32 hct_scale = hlw ? hlw : (m_pal_50hz ? 432u : 429u);
      const u32 vct = 1 + m_half_line / 2,
                hct = 1 + static_cast<u32>((m_core.Cycles() - m_line_start) * hct_scale / LineCycles());
      const u32 word = vct << 16 | hct;
      return size == 4 ? word : at == 0x2C ? vct : hct;
    }
    return Plain::Read(physical, size);
  }

  void Write(u32 physical, u64 value, u32 size) override {
    static const bool log = std::getenv("GP7_VI_LOG") != nullptr;
    if (log && m_writes++ < 200)
      std::fprintf(stderr, "[vi] write %02X size %u value %llX\n", physical & 0xFF, size,
                   static_cast<unsigned long long>(value));
    const bool di0_was = m_status[0], di1_was = m_status[1];
    Plain::Write(physical, value, size);
    const u32 at = physical & 0xFF;
    if (at <= 0x13)
      UpdateTimingMode();
    // The status bit only clears; writes don't set it.
    for (u32 i = 0; i < 4; ++i) {
      const u32 di_at = 0x30 + 4 * i;
      const u32 reg = Get32(di_at);
      Set32(di_at, (reg & 0x7FFFFFFF) | (m_status[i] && (reg >> 31) ? 0x80000000u : 0));
      m_status[i] = Get32(di_at) >> 31;
    }
    // The retrace handler acknowledged (DI0 in the even field, DI1 in the odd
    // one): a sign of life, once per field.
    if ((di0_was && !m_status[0]) || (di1_was && !m_status[1]))
      m_core.OnField();
    Update();
  }

private:
  void UpdateTimingMode() {
    const u16 vtr = Get16(0x00), dcr = Get16(0x02);
    const u32 equ = vtr & 0xFu, acv = (vtr >> 4) & 0x3FFu;
    const u32 psb_odd = Get16(0x0C) & 0x3FFu, prb_odd = Get16(0x0E) & 0x3FFu;
    const u32 psb_even = Get16(0x10) & 0x3FFu, prb_even = Get16(0x12) & 0x3FFu;
    const u32 total_hl = 6 * equ + prb_odd + psb_odd + prb_even + psb_even + 4 * acv;
    const u32 fmt = (dcr >> 8) & 3u;
    // PAL 50 Hz uses 625 lines (1250 half-lines); NTSC and PAL60 (EURGB60) use 525 (1050).
    const bool pal_50hz = (acv != 0 && total_hl >= 900) ? (total_hl >= 1150) : (fmt == 1);
    if (pal_50hz != m_pal_50hz) {
      m_pal_50hz = pal_50hz;
      m_half_line %= FrameHalfLines();
    }
  }
  // As the emulator's VideoInterfaceManager::OutputField with its default
  // force-progressive setting: the frame buffer of this field (top for odd
  // fields, bottom for even), its width and stride from the picture
  // configuration (in 16-byte units; the stride doubled to step from line to
  // line) and the active lines from the vertical timing. For an interlaced
  // picture whose buffer holds both fields, the whole buffer is shown instead:
  // half the stride, twice the lines, from the field that has the first line.
  // The address is physical.
  void OutputField() {
    const u16 vtr = Get16(0x00), picconf = Get16(0x48);
    const u32 wpl = (picconf >> 8) & 0x7F, std_ = picconf & 0xFF;
    const u32 width = wpl * 16;
    u32 stride = std_ * 16 * 2;
    const u32 equ = vtr & 0xF;
    u32 height = (vtr >> 4) & 0x3FF;
    const u32 prb_odd = Get16(0x0E) & 0x3FF, prb_even = Get16(0x12) & 0x3FF;
    const u32 psb_even = Get16(0x10) & 0x3FF;
    const u32 top = Get32(0x1C);
    const bool page_offset = top >> 28 & 1;
    const bool odd = m_odd_field;
    const u32 reg = odd ? top : Get32(0x24);
    u32 xfb = (reg & 0xFFFFFF) << (page_offset ? 5 : 0);
    const bool both_fields = wpl != 0 && std_ / wpl == 2;
    const bool interlaced = ((3 * equ + prb_even + 2 * height + psb_even) & 1) == 1;
    if (both_fields && interlaced) {
      stride /= 2;
      height *= 2;
      if (xfb && ((odd && prb_odd == prb_even + 1) || (!odd && prb_odd + 1 == prb_even)))
        xfb -= stride;
    }
    static const bool log = std::getenv("GP7_VI_LOG") != nullptr;
    if (log && m_logged++ < 8)
    {
      std::fprintf(stderr, "[vi] field xfb %08X %ux%u stride %u regs", xfb, width, height, stride);
      for (u32 i = 0; i < 0x50; i += 2)
        std::fprintf(stderr, " %04X", Get16(i));
      std::fprintf(stderr, "\n");
    }
    if (xfb && width && stride && height)
      m_video.OutputXfb(xfb, width, stride, height);
  }

  static void OnHalfLine(void *context, u64, s64 late) {
    auto *self = static_cast<Vi *>(context);
    self->m_half_line = (self->m_half_line + 1) % self->FrameHalfLines();
    const u32 half_line = self->m_half_line;
    if (half_line % 2 == 0)
      self->m_line_start = self->m_core.Cycles() - static_cast<u64>(late);
    if (half_line % self->FieldHalfLines() == 0) {
      self->m_odd_field = half_line == 0;
      self->m_core.CountViField();
      self->OutputField();
      self->m_video.EndOfField();
    }
    // HLW (horizontal timing 0), the half-line width in HCT units.
    const u32 hlw = self->Get32(0x04) & 0x1FF;
    for (u32 i = 0; i < 4; ++i) {
      const u32 reg = self->Get32(0x30 + 4 * i);
      const u32 vct = (reg >> 16) & 0x7FF, hct = reg & 0x7FF;
      if (1 + half_line / 2 == vct && half_line % 2 == (hct > hlw ? 1u : 0u)) {
        self->m_status[i] = true;
        self->Set32(0x30 + 4 * i, reg | 0x80000000u);
      }
    }
    self->Update();
    self->m_core.Schedule(static_cast<s64>(self->HalfLineCycles()) - late, OnHalfLine, self, 0);
  }

  void Update() {
    bool any = false;
    for (u32 i = 0; i < 4; ++i)
      any |= m_status[i] && (Get32(0x30 + 4 * i) >> 28 & 1);
    m_core.SetInterrupt(irq::kVi, any);
  }

  Core &m_core;
  VideoPort &m_video;
  bool m_pal_50hz = false;
  u32 m_half_line = 0;
  u64 m_line_start = 0;
  std::array<bool, 4> m_status{};
  bool m_odd_field = true;
  u32 m_logged = 0;
  u32 m_writes = 0;
};

// ---- DI: the disc HLE replaces reads; other commands (inquiry, and reads
// if the disc part is off) end after a short time with zeros ----------------
class Di final : public Plain<0x40> {
public:
  static constexpr u32 kDeInt = 0x4, kDeMask = 0x2, kTcInt = 0x10, kTcMask = 0x8,
                       kBrkInt = 0x40, kBrkMask = 0x20;
  explicit Di(Core &core) : Plain(0x0C006000), m_core(core) {
    m_core.RegisterEventId(event_id::kDiDone, OnDone, this);
  }
  void Write(u32 physical, u64 value, u32 size) override {
    const u32 at = physical & 0x3F;
    if (at == 0x00 && size == 4) {  // DISR: interrupt bits clear on 1
      const u32 v = static_cast<u32>(value), old = Get32(0x00);
      constexpr u32 kStatus = kDeInt | kTcInt | kBrkInt;
      Set32(0x00, (v & ~kStatus) | (old & kStatus & ~v));
      Update();
      return;
    }
    Plain::Write(physical, value, size);
    if (at == 0x1C && (Get32(0x1C) & 1)) {
      const u32 command = Get32(0x08) >> 24;
      if (command == 0xA8 && ++m_reads == 1)
        m_core.Note("a disc read went to the drive; run with --native-io disc");
      if (Get32(0x1C) & 2) {  // DMA: the result is zeros
        const u32 address = Get32(0x14) & 0x03FFFFE0, length = Get32(0x18);
        if (address + length <= m_core.RamSize())
          std::memset(m_core.Ram() + address, 0, length);
        Set32(0x18, 0);
      }
      Set32(0x20, 0);  // immediate result
      m_core.Schedule(Machine::kCyclesPerSecond / 3000, OnDone, this, 0);
    }
  }

private:
  static void OnDone(void *context, u64, s64) {
    auto *self = static_cast<Di *>(context);
    self->Set32(0x1C, self->Get32(0x1C) & ~1u);
    self->Set32(0x00, self->Get32(0x00) | kTcInt);
    self->Update();
  }
  void Update() {
    const u32 sr = Get32(0x00);
    m_core.SetInterrupt(irq::kDi, ((sr & kDeInt) && (sr & kDeMask)) ||
                                      ((sr & kTcInt) && (sr & kTcMask)) ||
                                      ((sr & kBrkInt) && (sr & kBrkMask)));
  }
  Core &m_core;
  u64 m_reads = 0;
};

// ---- SI: the pad HLE replaces polling; transfers end at once ---------------
class Si final : public Plain<0x100> {
public:
  Si() : Plain(0x0C006400) {}
  void Write(u32 physical, u64 value, u32 size) override {
    Plain::Write(physical, value, size);
    if ((physical & 0xFF) == 0x34 && (Get32(0x34) & 1))
      Set32(0x34, (Get32(0x34) & ~1u) | 0x80000000u);  // TSTART done, TCINT
  }
};

// ---- EXI: no devices answer; transfers end at once -------------------------
class Exi final : public Plain<0x40> {
public:
  explicit Exi(Core &core) : Plain(0x0C006800), m_core(core) {}
  void Write(u32 physical, u64 value, u32 size) override {
    const u32 at = physical & 0x3F;
    if (at < 0x3C && at % 0x14 == 0) {  // CSR: interrupt status bits clear on 1
      const u32 v = static_cast<u32>(value), old = Get32(at);
      constexpr u32 kStatus = 0x80A;  // EXTINT, TCINT, EXIINT
      Set32(at, (v & ~kStatus) | (old & kStatus & ~v));
      return;
    }
    Plain::Write(physical, value, size);
    if (at < 0x3C && at % 0x14 == 0x0C && (Get32(at) & 1)) {
      const u32 channel = at / 0x14;
      Set32(channel * 0x14 + 0x10, 0);  // nothing answers
      Set32(at, Get32(at) & ~1u);
      Set32(channel * 0x14, Get32(channel * 0x14) | 0x8);  // TCINT
    }
  }

private:
  Core &m_core;
};

// ---- AI: the streaming sample counter, as the emulator computes it --------
// (Core/HW/AudioInterface.cpp, including its reading while stopped). The
// library's AIInit times this counter against the time base.
class Ai final : public Plain<0x20> {
public:
  static constexpr u32 kPlay = 0x1, kAis48k = 0x2, kAiInt = 0x8, kReset = 0x20;
  explicit Ai(Core &core) : Plain(0x0C006C00), m_core(core) {}
  u64 Read(u32 physical, u32 size) override {
    ++m_accesses;
    if ((physical & 0x1F) == 0x08) {
      const u64 streamed = (m_control & kPlay) ? m_core.Cycles() - m_last : m_last;
      Set32(0x08, m_counter + static_cast<u32>(streamed / CyclesPerSample()));
    } else if ((physical & 0x1F) < 4) {
      Set32(0x00, m_control);
    }
    return Plain::Read(physical, size);
  }
  void Write(u32 physical, u64 value, u32 size) override {
    ++m_accesses;
    const u32 at = physical & 0x1F;
    Plain::Write(physical, value, size);
    if (at == 0x00 && size == 4) {
      const u32 v = Get32(0x00);
      if ((v ^ m_control) & kPlay)
        m_last = m_core.Cycles();
      m_control = (v & ~(kReset | kAiInt)) | (m_control & kAiInt & ~(v & kAiInt));
      if (v & kReset) {
        m_counter = 0;
        m_last = m_core.Cycles();
      }
    } else if (at == 0x08 && size == 4) {
      m_counter = Get32(0x08);
      m_last = m_core.Cycles();
    }
  }

  // The audio part's AIInit (no guest access).
  void Reset(u32 control) {
    m_control = control & ~(kReset | kAiInt);
    m_counter = 0;
    m_last = m_core.Cycles();
    Set32(0x00, m_control);
    Set32(0x04, 0);  // volume
    Set32(0x08, 0);
    Set32(0x0C, 0);  // interrupt timing
  }
  void SetInterruptMask(bool enabled) {
    m_control = enabled ? m_control | kAiIntMask : m_control & ~kAiIntMask;
    Set32(0x00, m_control);
  }
  u64 Accesses() const { return m_accesses; }
  void SaveState(StateWriter &w) const {
    SaveRegs(w);
    w.WriteU32(m_control);
    w.WriteU32(m_counter);
    w.WriteU64(m_last);
  }
  static bool ValidateState(StateReader &r) {
    u32 ctrl = 0, cnt = 0;
    u64 last = 0;
    return ValidateRegs(r) && r.ReadU32(ctrl) && r.ReadU32(cnt) && r.ReadU64(last);
  }
  bool LoadState(StateReader &r) {
    return LoadRegs(r) && r.ReadU32(m_control) && r.ReadU32(m_counter) && r.ReadU64(m_last);
  }

private:
  static constexpr u32 kAiIntMask = 0x4;
  u64 CyclesPerSample() const {
    return Machine::kCyclesPerSecond / (m_control & kAis48k ? 48000 : 32000);
  }
  Core &m_core;
  u32 m_control = 0;
  u32 m_counter = 0;
  u64 m_last = 0;
  u64 m_accesses = 0;
};

// ---- DSP interface: control bits, AI DMA timing, ARAM copies ---------------
// Only the plumbing; the mixer and the mail protocol come from tools/gp7audio.
class Dsp final : public Plain<0x200> {
public:
  static constexpr u16 kAidInt = 0x08, kAidMask = 0x10, kArInt = 0x20, kArMask = 0x40,
                       kDspInt = 0x80, kDspMask = 0x100, kDmaBusy = 0x200, kHalt = 0x4;
  static constexpr u64 kAiBlockCycles = 121'392;

  explicit Dsp(Core &core) : Plain(0x0C005000), m_core(core), m_aram(16 * 1024 * 1024) {
    Set16(0x12, 0x0043);  // ARAM size setting as the IPL leaves it [assumed]
    Set16(0x16, 0x0001);  // ARAM ready, as the emulator reports it
    m_core.RegisterEventId(event_id::kDspAramDone, OnAramDone, this);
    m_core.RegisterEventId(event_id::kDspAiStart, OnAiStart, this);
    m_core.RegisterEventId(event_id::kDspAiEnd, OnAiEnd, this);
  }

  u64 Read(u32 physical, u32 size) override {
    const u32 at = physical & 0x1FF;
    if (at != 0x0A && at != 0x08)
      ++m_other_accesses;
    if (at == 0x04 || at == 0x06) {
      if (++m_mail_reads == 100000)
        m_core.Note("the guest waits for DSP mail; there is no DSP mixer without the audio part");
      if (at == 0x06 || size == 4) {
        const u64 value = Plain::Read(physical, size);
        Set16(0x04, Get16(0x04) & 0x7FFF);  // the low half takes the mail
        return value;
      }
    }
    if (at == 0x3A)
      Set16(0x3A, AiBlocksLeft());
    if (at == 0x16)
      Set16(0x16, 0x0001);
    return Plain::Read(physical, size);
  }

  void Write(u32 physical, u64 value, u32 size) override {
    const u32 at = physical & 0x1FF;
    if (at != 0x0A && at != 0x08)
      ++m_other_accesses;
    if (at == 0x0A || (at == 0x08 && size == 4)) {
      if (size == 4)
        Set16(0x08, static_cast<u16>(value >> 16));
      const u16 v = static_cast<u16>(value);
      const u16 old = Get16(0x0A);
      constexpr u16 kAcks = kAidInt | kArInt | kDspInt;
      u16 next = static_cast<u16>((v & ~kAcks) | (old & kAcks & ~v));
      next &= ~1u;  // reset is done at once
      Set16(0x0A, next | (old & kDmaBusy));
      if ((old & kHalt) && !(next & kHalt))
        Started();
      Update();
      return;
    }
    Plain::Write(physical, value, size);
    if (at == 0x02 || (at == 0x00 && size == 4))
      Set16(0x00, Get16(0x00) & 0x7FFF);  // the DSP takes mail at once
    if (at == 0x28 || (at == 0x2A && size == 2))
      StartAram();
    if (at == 0x36 || (at == 0x34 && size == 4))
      StartAi();
  }

  u8 *Aram() { return m_aram.data(); }
  u32 AramSize() const { return static_cast<u32>(m_aram.size()); }

  void SaveState(StateWriter &w) const {
    SaveRegs(w);
    w.WriteBool(m_ai_on);
    w.WriteU32(m_ai_blocks);
    w.WriteU64(m_ai_started);
    w.WriteU32(m_starts);
  }
  static bool ValidateState(StateReader &r) {
    bool ai_on = false;
    u32 blocks = 0, starts = 0;
    u64 started = 0;
    return ValidateRegs(r) && r.ReadBool(ai_on) && r.ReadU32(blocks) && r.ReadU64(started) &&
           r.ReadU32(starts);
  }
  bool LoadState(StateReader &r) {
    return LoadRegs(r) && r.ReadBool(m_ai_on) && r.ReadU32(m_ai_blocks) &&
           r.ReadU64(m_ai_started) && r.ReadU32(m_starts);
  }

  void Raise(u16 bit) {
    Set16(0x0A, Get16(0x0A) | bit);
    Update();
  }

  // The audio part's init functions (no guest access, so no start stand-in).
  void SetControl(u16 clear, u16 set) {
    Set16(0x0A, static_cast<u16>((Get16(0x0A) & ~clear) | set));
    Update();
  }
  void SetRegister16(u32 at, u16 value) { Set16(at, value); }
  // Guest accesses to anything but DSP control (mailboxes, ARAM and AI DMA).
  u64 OtherAccesses() const { return m_other_accesses; }

private:
  // The DSP runs after a reset. The first time it is the OS's small start-up
  // program, then the boot ROM, as the emulator's INIT and ROM stand-ins answer
  // [assumed: enough for __OSInitAudioSystem and the start of DSPInit; the
  // mail protocol after that is the audio part's].
  void Started() {
    const u32 mail = m_starts++ == 0 ? 0x80544348u : 0x8071FEEDu;
    Set16(0x04, static_cast<u16>(mail >> 16));
    Set16(0x06, static_cast<u16>(mail));
  }

  void Update() {
    const u16 cr = Get16(0x0A);
    static const bool log = std::getenv("GP7_DSP_LOG") != nullptr;
    if (log)
      std::fprintf(stderr, "[dsp] cr %04X at %llu\n", cr, static_cast<unsigned long long>(m_core.Cycles()));
    m_core.SetInterrupt(irq::kDsp, ((cr & kAidInt) && (cr & kAidMask)) ||
                                       ((cr & kArInt) && (cr & kArMask)) ||
                                       ((cr & kDspInt) && (cr & kDspMask)));
  }

  void StartAram() {
    const u32 memory = Get32(0x20) & 0x03FFFFE0, aram = Get32(0x24) & 0x03FFFFE0;
    const u32 count = Get32(0x28);
    const u32 length = count & 0x7FFFFFE0;
    const bool to_memory = count >> 31;
    u8 *ram = m_core.Ram();
    if (memory + length <= m_core.RamSize() && aram + length <= m_aram.size()) {
      if (to_memory)
        std::memcpy(ram + memory, m_aram.data() + aram, length);
      else
        std::memcpy(m_aram.data() + aram, ram + memory, length);
    }
    Set32(0x28, count & 0x80000000u);
    Set16(0x0A, Get16(0x0A) | kDmaBusy);
    m_core.Schedule(static_cast<s64>(length / 32 * 246), OnAramDone, this, 0);
  }
  static void OnAramDone(void *context, u64, s64) {
    auto *self = static_cast<Dsp *>(context);
    self->Set16(0x0A, self->Get16(0x0A) & ~kDmaBusy);
    self->Raise(kArInt);
  }

  void StartAi() {
    const bool on = Get16(0x36) & 0x8000;
    if (on && !m_ai_on) {
      m_ai_blocks = Get16(0x36) & 0x7FFF;
      m_ai_started = m_core.Cycles();
      m_core.Schedule(200, OnAiStart, this, 0);
      ScheduleAiEnd();
    } else if (!on && m_ai_on) {
      m_core.Cancel(OnAiEnd, this);
    }
    m_ai_on = on;
  }
  void ScheduleAiEnd() {
    m_core.Schedule(static_cast<s64>(m_ai_blocks * kAiBlockCycles), OnAiEnd, this, 0);
  }
  u16 AiBlocksLeft() const {
    if (!m_ai_on || m_ai_blocks == 0)
      return 0;
    const u64 done = (m_core.Cycles() - m_ai_started) / kAiBlockCycles;
    return static_cast<u16>(done >= m_ai_blocks ? 0 : m_ai_blocks - done);
  }
  static void OnAiStart(void *context, u64, s64) { static_cast<Dsp *>(context)->Raise(kAidInt); }
  static void OnAiEnd(void *context, u64, s64) {
    auto *self = static_cast<Dsp *>(context);
    // The next buffer comes from the registers as they are now.
    self->m_ai_blocks = self->Get16(0x36) & 0x7FFF;
    self->m_ai_started = self->m_core.Cycles();
    self->Raise(kAidInt);
    if (self->m_ai_blocks)
      self->ScheduleAiEnd();
  }

  Core &m_core;
  std::vector<u8> m_aram;
  bool m_ai_on = false;
  u32 m_ai_blocks = 0;
  u64 m_ai_started = 0;
  u64 m_mail_reads = 0;
  u32 m_starts = 0;
  u64 m_other_accesses = 0;
};

} // namespace

struct Devices {
  std::unique_ptr<Pi> pi;
  std::unique_ptr<Vi> vi;
  std::unique_ptr<Plain<0x80>> mi;
  std::unique_ptr<Di> di;
  std::unique_ptr<Si> si;
  std::unique_ptr<Exi> exi;
  std::unique_ptr<Ai> ai;
  std::unique_ptr<Dsp> dsp;
  std::unique_ptr<RegisterWindow> video;

  // With GP7_DSP_LOG or GP7AUDIO_LOG: how much of the audio register stand-ins
  // the guest used. With the audio part's native init functions both stay 0
  // (DSP control itself is modelled on purpose: handlers and the interrupt
  // dispatcher use it).
  ~Devices() {
    const char *dsp_log = std::getenv("GP7_DSP_LOG"), *audio_log = std::getenv("GP7AUDIO_LOG");
    if ((dsp_log && *dsp_log) || (audio_log && *audio_log && *audio_log != '0')) {
      std::fprintf(stderr,
                   "[native] audio registers: %llu guest accesses besides DSP control, %llu to "
                   "the AI\n",
                   static_cast<unsigned long long>(dsp ? dsp->OtherAccesses() : 0),
                   static_cast<unsigned long long>(ai ? ai->Accesses() : 0));
    }
  }
};

namespace {
class VideoWindow final : public RegisterWindow {
public:
  explicit VideoWindow(VideoPort &video) : m_video(video) {}
  u64 Read(u32 physical, u32 size) override { return m_video.Read(physical, size); }
  void Write(u32 physical, u64 value, u32 size) override { m_video.Write(physical, value, size); }

private:
  VideoPort &m_video;
};
} // namespace

void DspRaise(Devices &devices, u16 bit) { devices.dsp->Raise(bit); }
u8 *DspAram(Devices &devices) { return devices.dsp->Aram(); }
u32 DspAramSize(const Devices &devices) { return devices.dsp->AramSize(); }

void SaveDevicesState(const Devices &devices, StateWriter &out) {
  devices.pi->SaveState(out);
  devices.vi->SaveState(out);
  devices.mi->SaveRegs(out);
  devices.di->SaveRegs(out);
  devices.si->SaveRegs(out);
  devices.exi->SaveRegs(out);
  devices.ai->SaveState(out);
  devices.dsp->SaveState(out);
}

bool ValidateDevicesState(const u8 *data, std::size_t size, std::string *error) {
  StateReader r(data, size);
  const bool ok = Pi::ValidateState(r) && Vi::ValidateState(r) && Plain<0x80>::ValidateRegs(r) &&
                  Plain<0x40>::ValidateRegs(r) && Plain<0x100>::ValidateRegs(r) &&
                  Plain<0x40>::ValidateRegs(r) && Ai::ValidateState(r) && Dsp::ValidateState(r) &&
                  r.AtEnd();
  if (!ok && error)
    *error = "corrupt devices section";
  return ok;
}

bool LoadDevicesState(Devices &devices, const u8 *data, std::size_t size, std::string *error) {
  if (!ValidateDevicesState(data, size, error))
    return false;
  StateReader r(data, size);
  devices.pi->LoadState(r);
  devices.vi->LoadState(r);
  devices.mi->LoadRegs(r);
  devices.di->LoadRegs(r);
  devices.si->LoadRegs(r);
  devices.exi->LoadRegs(r);
  devices.ai->LoadState(r);
  devices.dsp->LoadState(r);
  return true;
}
void DspSetControl(Devices &devices, u16 clear, u16 set) { devices.dsp->SetControl(clear, set); }
void DspSetAramConfig(Devices &devices, u16 value) { devices.dsp->SetRegister16(0x12, value); }
void AiReset(Devices &devices, u32 control) { devices.ai->Reset(control); }
void AiSetInterruptMask(Devices &devices, bool enabled) { devices.ai->SetInterruptMask(enabled); }
u64 ViFieldCycles(const Devices &devices) { return devices.vi->FieldCycles(); }
double ViFieldSeconds(const Devices &devices) {
  return static_cast<double>(devices.vi->FieldCycles()) / Machine::kCyclesPerSecond;
}

std::shared_ptr<Devices> InstallDevices(Core &core, VideoPort &video) {
  auto d = std::make_shared<Devices>();
  d->video = std::make_unique<VideoWindow>(video);
  d->pi = std::make_unique<Pi>(core, video);
  d->vi = std::make_unique<Vi>(core, video);
  d->mi = std::make_unique<Plain<0x80>>(0x0C004000);
  d->di = std::make_unique<Di>(core);
  d->si = std::make_unique<Si>();
  d->exi = std::make_unique<Exi>(core);
  d->ai = std::make_unique<Ai>(core);
  d->dsp = std::make_unique<Dsp>(core);
  core.Map(0x0C000000, 0x2000, d->video.get());  // CP and PE
  core.Map(0x0C002000, 0x100, d->vi.get());
  core.Map(0x0C003000, 0x100, d->pi.get());
  core.Map(0x0C004000, 0x80, d->mi.get());
  core.Map(0x0C005000, 0x200, d->dsp.get());
  core.Map(0x0C006000, 0x40, d->di.get());
  core.Map(0x0C006400, 0x100, d->si.get());
  core.Map(0x0C006800, 0x40, d->exi.get());
  core.Map(0x0C006C00, 0x20, d->ai.get());
  return d;
}

} // namespace gp7
