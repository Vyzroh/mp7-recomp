// Native AI, ARAM and DSP functions, and the shadow comparison. Host-neutral:
// everything outside guest memory goes through AudioHost (audio_host.hpp).
// SPDX-License-Identifier: GPL-2.0-or-later
#include "audio_hle.hpp"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

#include "audio_host.hpp"
#include "audio_hle_internal.hpp"
#include "ax_mixer.hpp"
#include "mp7_region.hpp"
#include "shadow_memory.hpp"

namespace gp7audio {
namespace {

// Cached region addresses & r13 offsets (refreshed in Setup).
mp7::Region::Audio s_audio = mp7::ActiveRegion().audio;
// The five 64-bit tick counts of the sample-rate sync, nanoseconds per entry.
constexpr u32 kAiTickNanoseconds[5] = {31524, 42024, 42000, 63000, 3000};
constexpr u32 kArUserBase = 0x4000;       // ARGetBaseAddress
constexpr u32 kArInternal = 0x01000000;   // 16 MB, no expansion (see ARInit below)
constexpr u32 kSimulatedAramSize = 0x800000D0;  // the probe stores the size here too
constexpr u32 kInterruptMask = 0x800000C4, kUserInterruptMask = 0x800000C8;
constexpr u32 kBusClock = 0x800000F8;
constexpr u32 kDspInitScratch = 0x81000000;

// Interrupt numbers of __OSSetInterruptHandler and their __OSUnmaskInterrupts bits.
constexpr u32 kIrqAiDma = 5, kIrqAram = 6, kIrqDsp = 7, kIrqAiStream = 8;
constexpr u32 IrqBit(u32 irq) { return 0x80000000u >> irq; }

// DSP control bits.
constexpr u16 kDspHalt = 0x0004, kDspInitBit = 0x0800, kDspDmaBusy = 0x0200;
constexpr u16 kDspMaskBits = 0x0010 | 0x0040 | 0x0100;

// ARAM DMA: Dolphin's measured rate, 246 cycles per 32 bytes.
constexpr u64 kAramCyclesPer32Bytes = 246;
// Dolphin raises the AI interrupt this long after the DMA is switched on.
constexpr int kAiStartInterruptCycles = 200;

u32 Read32(CPUState *cpu, u32 address) {
  const u32 offset = address & 0x3FFFFFFFu;
  if (offset > cpu->ram_size || 4 > cpu->ram_size - offset)
    return 0;
  const u8 *p = cpu->ram + offset;
  return static_cast<u32>(p[0]) << 24 | static_cast<u32>(p[1]) << 16 |
         static_cast<u32>(p[2]) << 8 | p[3];
}
u32 Small(CPUState *cpu, s32 offset) { return cpu->gpr[13] + static_cast<u32>(offset); }

u8 *GuestBytes(CPUState *cpu, u32 address, u32 size) {
  const u32 offset = address & 0x3FFFFFFFu;
  if (offset > cpu->ram_size || size > cpu->ram_size - offset)
    return nullptr;
  return cpu->ram + offset;
}
void Write32(CPUState *cpu, u32 address, u32 value) {
  if (u8 *p = GuestBytes(cpu, address, 4)) {
    p[0] = static_cast<u8>(value >> 24);
    p[1] = static_cast<u8>(value >> 16);
    p[2] = static_cast<u8>(value >> 8);
    p[3] = static_cast<u8>(value);
  }
}
u32 ReadSmall(CPUState *cpu, s32 offset) { return Read32(cpu, Small(cpu, offset)); }
void WriteSmall(CPUState *cpu, s32 offset, u32 value) { Write32(cpu, Small(cpu, offset), value); }

bool Logging() {
  static const bool on = [] {
    const char *value = std::getenv("GP7AUDIO_LOG");
    return value && *value && *value != '0';
  }();
  return on;
}

// Every finished AI buffer, for comparisons between the two paths.
class Dump {
public:
  void Open(const char *path) {
    m_file = std::fopen(path, "wb");
    if (m_file)
      std::fwrite("GP7AUDMP\1\0\0\0", 1, 12, m_file);
    else
      std::fprintf(stderr, "[audio] can't write %s\n", path);
  }
  ~Dump() {
    if (m_file)
      std::fclose(m_file);
  }
  // At each AIInitDMA call, the buffer given two calls earlier has finished
  // playing (the DMA latches a buffer when the previous one ends). The same rule
  // is used on both paths, so their files line up.
  void OnInitDma(AudioHost &host, u32 start, u32 length) {
    if (!m_file)
      return;
    if (m_count >= 2) {
      const Buffer &done = m_history[m_count % 2];
      u8 *ram = host.Ram();
      const u32 size = host.RamSize();
      if (done.start <= size && done.length <= size - done.start) {
        const u32 sequence = static_cast<u32>(m_count - 2);
        const u64 ticks = host.Ticks();
        std::fwrite(&sequence, 4, 1, m_file);
        std::fwrite(&done.start, 4, 1, m_file);
        std::fwrite(&done.length, 4, 1, m_file);
        std::fwrite(&ticks, 8, 1, m_file);
        std::fwrite(ram + done.start, 1, done.length, m_file);
      }
    }
    m_history[m_count % 2] = {start, length};
    ++m_count;
  }

private:
  struct Buffer {
    u32 start = 0, length = 0;
  };
  std::FILE *m_file = nullptr;
  Buffer m_history[2];
  u64 m_count = 0;
};

struct Stats {
  u64 command_lists = 0;
  u64 shadow_frames = 0;
  u64 shadow_bytes = 0;
  u64 shadow_different_bytes = 0;
  u64 shadow_bad_frames = 0;
  u64 ai_buffers = 0;
  u64 aram_transfers = 0;
  u64 aram_bytes = 0;
  // Time between AIInitDMA calls, which follow the AI interrupt.
  u64 init_dma_calls = 0;
  u64 init_dma_last = 0;
  u64 init_dma_min = std::numeric_limits<u64>::max();
  u64 init_dma_max = 0;
  u64 init_dma_sum = 0;
  u64 init_dma_samples = 0;
};

struct State {
  Mode mode = Mode::Native;
  // The init and stop functions are host code too (AudioHost::NativeInit).
  bool native_init = false;
  std::unique_ptr<AudioHost> host;
  Stats stats;
  Dump dump;

  // Native mode.
  DirectMemory memory;
  Aram aram;
  std::unique_ptr<AxMixer> mixer;
  std::unique_ptr<AudioSink> sink;
  struct {
    u32 start = 0, blocks = 0;          // what AIInitDMA set
    u32 current_start = 0, current_blocks = 0;  // the buffer that plays
    bool enabled = false;
  } ai;
  u32 aram_busy = 0;  // pending transfers
  std::vector<s16> out;

  // Shadow mode.
  bool attached = false;
  ShadowMemory shadow_memory;
  Aram shadow_aram;
  std::unique_ptr<AxMixer> shadow;

  u32 ai_block_cycles = 0;

  // At exit the emulator may be gone already: print, then leave the host objects alone.
  ~State() {
    PrintStats();
    (void)sink.release();
    (void)host.release();
  }
};
State *s_state = nullptr;
State &Ready();

void RaiseDsp(void *, int cycles) { s_state->host->Raise(Irq::Dsp, cycles); }
void IgnoreRaise(void *, int) {}

void InitDmaTiming(State &st) {
  const u64 now = st.host->Ticks();
  if (st.stats.init_dma_calls++ > 0) {
    const u64 delta = now - st.stats.init_dma_last;
    st.stats.init_dma_min = std::min(st.stats.init_dma_min, delta);
    st.stats.init_dma_max = std::max(st.stats.init_dma_max, delta);
    st.stats.init_dma_sum += delta;
    ++st.stats.init_dma_samples;
  }
  st.stats.init_dma_last = now;
}

// ---- AI DMA (native) ----

u32 AiStart(CPUState *cpu) { return cpu->gpr[3] & 0x03FFFFE0u; }
u32 AiBlocks(CPUState *cpu) { return (cpu->gpr[4] >> 5) & 0x7FFFu; }

// Cycles until the `blocks`-th AI block tick after now. The emulator consumes one
// 32-byte block per tick on a grid that starts at boot [assumed: at tick 0].
s64 CyclesToGrid(AudioHost &host, u32 blocks) {
  const u64 period = host.AiBlockCycles();
  const u64 now = host.Ticks();
  const u64 next_tick = (now / period + 1) * period;
  return static_cast<s64>(next_tick - now + (std::max<u32>(blocks, 1) - 1) * period);
}

void AiLatch(State &st) {
  st.ai.current_start = st.ai.start;
  st.ai.current_blocks = st.ai.blocks;
}

void AiBufferEnd(State &st) {
  if (!st.ai.enabled)
    return;
  ++st.stats.ai_buffers;
  // The buffer that finished goes to the host. It is big-endian, right first.
  const u32 bytes = st.ai.current_blocks * 32;
  if (st.sink && bytes) {
    const u8 *src = st.memory.ReadRange(st.ai.current_start, bytes);
    if (src) {
      const u32 frames = bytes / 4;
      st.out.resize(frames * 2);
      for (u32 i = 0; i < frames; ++i) {
        st.out[2 * i + 0] = static_cast<s16>(src[4 * i + 2] << 8 | src[4 * i + 3]);  // left
        st.out[2 * i + 1] = static_cast<s16>(src[4 * i + 0] << 8 | src[4 * i + 1]);  // right
      }
      st.sink->Push(st.out.data(), frames);
    }
  }
  AiLatch(st);
  st.host->Raise(Irq::AiDma, 0);
  // On the grid again, so that a late event does not move the following ones.
  st.host->Schedule(Event::AiBufferEnd, CyclesToGrid(*st.host, st.ai.current_blocks));
}

bool AIInitDMA(mp7::host::Host &, CPUState *cpu) {
  State &st = Ready();
  InitDmaTiming(st);
  st.dump.OnInitDma(*st.host, AiStart(cpu), AiBlocks(cpu) * 32);
  if (st.mode != Mode::Native)
    return false;
  st.ai.start = AiStart(cpu);
  st.ai.blocks = AiBlocks(cpu);
  return true;
}

bool AIStartDMA(mp7::host::Host &, CPUState *) {
  State &st = Ready();
  if (!st.ai.enabled) {
    st.ai.enabled = true;
    AiLatch(st);
    st.host->Raise(Irq::AiDma, kAiStartInterruptCycles);
    st.host->Cancel(Event::AiBufferEnd);
    st.host->Schedule(Event::AiBufferEnd, CyclesToGrid(*st.host, st.ai.current_blocks));
  }
  return true;
}

bool AIStopDMA(mp7::host::Host &, CPUState *) {
  State &st = Ready();
  st.ai.enabled = false;
  st.host->Cancel(Event::AiBufferEnd);
  return true;
}

bool AIGetDMAStartAddr(mp7::host::Host &, CPUState *cpu) {
  cpu->gpr[3] = Ready().ai.start;
  return true;
}

// ---- The OS's interrupt table and mask, as the library's init functions use them ----

// __OSSetInterruptHandler 800A19A4: one word per interrupt in the table that
// r13-28440 points to.
void SetInterruptHandler(CPUState *cpu, u32 irq, u32 handler) {
  Write32(cpu, ReadSmall(cpu, s_audio.interrupt_table) + 4 * irq, handler);
}

// __OSUnmaskInterrupts 800A1DA8, for the DSP-interface group (5-7) and the AI (8):
// clears `bits` in the OS mask (0x800000C4), then SetInterruptMask 800A1A48
// writes the mask bits of each group it touched from the OS and user masks
// together. Its stores leave the status bits alone (they clear on 1, it writes 0).
// The processor interface's mask is not in these groups.
void UnmaskInterrupts(AudioHost &host, CPUState *cpu, u32 bits) {
  const u32 previous = Read32(cpu, kInterruptMask), user = Read32(cpu, kUserInterruptMask);
  const u32 now = previous & ~bits;
  Write32(cpu, kInterruptMask, now);
  const u32 masked = now | user;
  const u32 touched = bits & (previous | user);
  if (touched & (IrqBit(kIrqAiDma) | IrqBit(kIrqAram) | IrqBit(kIrqDsp))) {
    u16 set = 0;
    if (!(masked & IrqBit(kIrqAiDma)))
      set |= 0x0010;
    if (!(masked & IrqBit(kIrqAram)))
      set |= 0x0040;
    if (!(masked & IrqBit(kIrqDsp)))
      set |= 0x0100;
    host.SetDspControl(kDspMaskBits, set);
  }
  if (touched & IrqBit(kIrqAiStream))
    host.SetAiInterruptMask(!(masked & IrqBit(kIrqAiStream)));
}

void LogAramState(CPUState *cpu, const char *when) {
  if (!Logging())
    return;
  std::fprintf(stderr,
               "[audio] %s: ARAM size %08X, internal %08X, expansion %08X, 0x800000D0 %08X, "
               "next free %08X\n",
               when, ReadSmall(cpu, s_audio.ar_size), ReadSmall(cpu, s_audio.ar_internal_size),
               ReadSmall(cpu, s_audio.ar_expansion_size), Read32(cpu, kSimulatedAramSize),
               ReadSmall(cpu, s_audio.ar_next_free));
}

// ---- The library's init and stop functions (native when the host says so) ----

// AIInit 800B2140. Observed in both modes: a new AIInit (boot or restart) stops
// the old DMA. Natively, the guest's work without its two sample-rate sync loops
// (fn_800B242C), which spin on the AI sample counter against the time base.
bool AIInit(mp7::host::Host &, CPUState *cpu) {
  State &st = Ready();
  // A second call returns at once in the guest too (0x800B2160) and leaves the AI running.
  if (ReadSmall(cpu, s_audio.ai_initialized) == 1)
    return st.native_init;
  if (st.mode == Mode::Native) {
    st.ai.enabled = false;
    st.host->Cancel(Event::AiBufferEnd);
  }
  if (!st.native_init)
    return false;
  // OSRegisterVersion only reports the library's version string; left out.
  // OSNanosecondsToTicks as the guest computes it, from the bus clock.
  const u32 timer = Read32(cpu, kBusClock) >> 2;
  const u32 per_8us = static_cast<u32>((u64{timer} * 0x431BDE83u) >> 32) >> 15;
  for (std::size_t i = 0; i < 5; ++i) {
    const u32 product = per_8us * kAiTickNanoseconds[i];
    WriteSmall(cpu, s_audio.ai_tick_counts[i] - 4, 0);
    WriteSmall(cpu, s_audio.ai_tick_counts[i],
               static_cast<u32>((u64{product} * 0x10624DD3u) >> 32) >> 9);
  }
  // Reset, volume 0, interrupt timing 0, then __AI_set_stream_sample_rate(1)
  // (control 0x02) and AISetDSPSampleRate(0) (0x40: 32 kHz).
  st.host->ResetAi(0x42);
  WriteSmall(cpu, s_audio.ai_stream_callback, 0);
  WriteSmall(cpu, s_audio.ai_dma_callback, 0);
  WriteSmall(cpu, s_audio.ai_callback_stack, cpu->gpr[3]);
  SetInterruptHandler(cpu, kIrqAiDma, s_audio.ai_dma_handler);
  UnmaskInterrupts(*st.host, cpu, IrqBit(kIrqAiDma));
  SetInterruptHandler(cpu, kIrqAiStream, s_audio.ai_stream_handler);
  UnmaskInterrupts(*st.host, cpu, IrqBit(kIrqAiStream));
  WriteSmall(cpu, s_audio.ai_initialized, 1);
  if (Logging())
    std::fprintf(stderr, "[audio] native AIInit\n");
  return true;
}

// ARInit 800B2864 (r3 stack, r4 entries; returns the first free address). The
// size probe fn_800B29B4 (register-level ARAM DMAs of test patterns) is not run;
// its result is written as its "no expansion" exit 800B4188 leaves it: 16 MB in
// __AR_Size and 0x800000D0, internal size 16 MB (800B29EC), expansion size 0
// (800B2AD4), size setting (old & ~0x3F) | 0x23 (800B2A0C) [assumed: that the
// probe takes this exit on 16 MB of ARAM without expansion is not checked; with
// GP7AUDIO_LOG and GP7AUDIO_GUEST_INIT=1 the guest probe's result is printed at
// DSPInit, for comparison]. The test patterns it leaves below 0x4000 (the OS's
// part of ARAM) are not written.
bool ARInit(mp7::host::Host &, CPUState *cpu) {
  State &st = Ready();
  if (!st.native_init)
    return false;
  if (ReadSmall(cpu, s_audio.ar_initialized) == 1) {
    cpu->gpr[3] = kArUserBase;
    return true;
  }
  const u32 stack = cpu->gpr[3], entries = cpu->gpr[4];
  // OSRegisterVersion left out, as in AIInit.
  WriteSmall(cpu, s_audio.ar_dma_callback, 0);
  SetInterruptHandler(cpu, kIrqAram, s_audio.aram_handler);
  UnmaskInterrupts(*st.host, cpu, IrqBit(kIrqAram));
  WriteSmall(cpu, s_audio.ar_stack_entries, entries);
  WriteSmall(cpu, s_audio.ar_next_free, kArUserBase);
  WriteSmall(cpu, s_audio.ar_stack_pointer, stack);
  // The guest's store to 0xCC00501A writes back its own value; left out.
  // What the probe leaves.
  WriteSmall(cpu, s_audio.ar_internal_size, kArInternal);
  WriteSmall(cpu, s_audio.ar_expansion_size, 0);
  WriteSmall(cpu, s_audio.ar_size, kArInternal);
  Write32(cpu, kSimulatedAramSize, kArInternal);
  st.host->SetAramConfig((0x0043 & ~0x3F) | 0x23);  // 0x43 from __OSInitAudioSystem
  WriteSmall(cpu, s_audio.ar_initialized, 1);
  cpu->gpr[3] = kArUserBase;
  LogAramState(cpu, "native ARInit");
  return true;
}

// __OSInitAudioSystem 8009F5E8 (from OSInit). The guest saves the 128 bytes at
// 0x81000000 below the arena's top, copies the DSP's start-up program there, runs
// it (two 32-byte ARAM DMAs from 0x01000000 to ARAM 0, mail handshakes, resets),
// copies the 128 bytes back and leaves the DSP halted with every DSP-interface
// interrupt masked and acknowledged. Its result is not used (the mail it reads at
// 8009F740/8009F750 goes nowhere).
bool OSInitAudioSystem(mp7::host::Host &, CPUState *cpu) {
  State &st = Ready();
  if (!st.native_init)
    return false;
  const u32 arena_hi = ReadSmall(cpu, s_audio.arena_hi);
  u8 *saved = GuestBytes(cpu, arena_hi - 128, 128);
  const u8 *scratch = GuestBytes(cpu, kDspInitScratch, 128);
  if (saved && scratch)
    std::memmove(saved, scratch, 128);
  if (const u8 *program = GuestBytes(cpu, s_audio.dsp_init_program, 32); program && st.aram.data)
    std::memcpy(st.aram.data, program, 32);
  st.host->SetAramConfig(0x0043);
  st.host->SetDspControl(static_cast<u16>(~kDspDmaBusy), kDspHalt | kDspInitBit);
  if (st.mixer)
    st.mixer->Reset();
  if (Logging())
    std::fprintf(stderr, "[audio] native __OSInitAudioSystem\n");
  return true;
}

// __OSStopAudioSystem 8009F7A4 (reset and restart paths): masks every DSP-interface
// interrupt, stops the AI DMA, waits for ARAM DMA, acknowledges everything, halts
// and resets the DSP. A transfer still pending here loses its interrupt, as on
// the console (the guest acknowledges it after waiting).
bool OSStopAudioSystem(mp7::host::Host &, CPUState *) {
  State &st = Ready();
  if (!st.native_init)
    return false;
  st.ai.enabled = false;
  st.host->Cancel(Event::AiBufferEnd);
  st.host->Cancel(Event::AramDone);
  st.host->CancelRaises();  // a DSP or AI-start interrupt still on its way
  st.aram_busy = 0;
  st.host->SetDspControl(static_cast<u16>(~kDspDmaBusy), kDspHalt | kDspInitBit);
  if (st.mixer)
    st.mixer->Reset();
  if (Logging())
    std::fprintf(stderr, "[audio] native __OSStopAudioSystem\n");
  return true;
}

// ---- ARAM DMA (native) ----

bool ARStartDMA(mp7::host::Host &, CPUState *cpu) {
  State &st = Ready();
  const bool to_main = cpu->gpr[3] & 1;
  u32 main = cpu->gpr[4] & 0x03FFFFE0u;
  u32 aram = cpu->gpr[5] & 0x03FFFFE0u;
  u32 count = cpu->gpr[6] & 0x03FFFFE0u;
  ++st.stats.aram_transfers;
  st.stats.aram_bytes += count;
  ++st.aram_busy;
  st.host->Schedule(Event::AramDone, static_cast<s64>(count / 32 * kAramCyclesPer32Bytes));
  // Copied at once, 8 bytes at a time, as Dolphin does.
  if (aram < st.aram.mask + 1u) {
    for (; count; count -= 8, main += 8, aram += 8) {
      u8 *ram = st.memory.WriteRange(main, 8);
      if (!ram)
        continue;
      u8 *ar = st.aram.data + (aram & st.aram.mask);
      if (to_main)
        std::memcpy(ram, ar, 8);
      else
        std::memcpy(ar, ram, 8);
    }
  }
  return true;
}

bool ARGetDMAStatus(mp7::host::Host &, CPUState *cpu) {
  cpu->gpr[3] = Ready().aram_busy ? 0x200 : 0;
  return true;
}

// ---- DSP mailbox ----

// DSPInit 800B4590. CARDInit calls it too; the library returns early the second time.
bool DSPInit(mp7::host::Host &, CPUState *cpu) {
  State &st = Ready();
  const bool first = ReadSmall(cpu, s_audio.dsp_initialized) != 1;
  if (first) {
    if (st.mixer)
      st.mixer->Reset();
    if (st.shadow)
      st.shadow->Reset();
    // ARInit has run by now (from the game and msmSysInit).
    LogAramState(cpu, "DSPInit");
  }
  if (!st.native_init)
    return false;
  if (!first)
    return true;
  // The debug print and OSRegisterVersion are left out.
  SetInterruptHandler(cpu, kIrqDsp, s_audio.dsp_handler);
  UnmaskInterrupts(*st.host, cpu, IrqBit(kIrqDsp));
  // (control & ~0xA8) | 0x800, then & ~0xAC: the stores write 0 to the status
  // bits, so only the halt bit clears. The mixer above is already in its boot
  // ROM state, with the ready mail queued.
  st.host->SetDspControl(kDspHalt, kDspInitBit);
  for (const s32 offset : s_audio.dsp_task_variables)
    WriteSmall(cpu, offset, 0);
  WriteSmall(cpu, s_audio.dsp_initialized, 1);
  return true;
}

void ShadowCompare(State &st) {
  if (!st.shadow_memory.Dirty())
    return;
  const auto result = st.shadow_memory.CompareAndReset();
  ++st.stats.shadow_frames;
  st.stats.shadow_bytes += result.written;
  st.stats.shadow_different_bytes += result.different;
  if (result.different && (st.stats.shadow_bad_frames++ < 10 || Logging())) {
    std::fprintf(stderr,
                 "[audio] shadow: frame %" PRIu64 ": %" PRIu64 " of %" PRIu64
                 " bytes differ, first at 0x%08X (emulator %02X, native %02X)\n",
                 st.stats.shadow_frames, result.different, result.written, result.first_address,
                 result.expected, result.got);
  }
}

bool DSPCheckMailToDSP(mp7::host::Host &, CPUState *cpu) {
  State &st = Ready();
  if (st.mode == Mode::Shadow) {
    ShadowCompare(st);
    return false;
  }
  cpu->gpr[3] = 0;  // the mail is taken at once
  return true;
}

bool DSPCheckMailFromDSP(mp7::host::Host &, CPUState *cpu) {
  State &st = Ready();
  if (st.mode != Mode::Native)
    return false;
  cpu->gpr[3] = st.mixer->Out().HasMail() ? 1 : 0;
  return true;
}

bool DSPReadMailFromDSP(mp7::host::Host &, CPUState *cpu) {
  State &st = Ready();
  if (st.mode != Mode::Native)
    return false;
  cpu->gpr[3] = st.mixer->Out().Read();
  return true;
}

bool DSPSendMailToDSP(mp7::host::Host &, CPUState *cpu) {
  State &st = Ready();
  const u32 mail = cpu->gpr[3];
  if (st.mode == Mode::Shadow) {
    // The emulator handles this mail when the guest writes it, right after this.
    ShadowCompare(st);
    st.shadow_aram = st.host->GetAram();
    st.shadow_aram.writable = false;
    st.shadow->HandleMail(mail);
    st.shadow->Out().Clear();  // its answers are not used
    return false;
  }
  st.mixer->HandleMail(mail);
  return true;
}

} // namespace

void OnEvent(Event event) {
  State &st = Ready();
  switch (event) {
  case Event::AiBufferEnd:
    AiBufferEnd(st);
    break;
  case Event::AramDone:
    if (st.aram_busy)
      --st.aram_busy;
    st.host->Raise(Irq::AramDma, 0);
    break;
  case Event::Count:
    break;
  }
}

void PrintStats() {
  if (!s_state || !s_state->host)
    return;
  State &st = *s_state;
  const Stats &s = st.stats;
  if (st.sink && Logging())
    st.sink->Report();
  std::fprintf(stderr, "[audio] mode: %s%s\n", st.mode == Mode::Native ? "native" : "shadow",
               st.native_init ? ", init functions native" : "");
  if (s.init_dma_samples) {
    std::fprintf(stderr,
                 "[audio] AIInitDMA: %" PRIu64 " calls, %" PRIu64 " to %" PRIu64
                 " cycles apart, mean %" PRIu64 " (expected %u)\n",
                 s.init_dma_calls, s.init_dma_min, s.init_dma_max,
                 s.init_dma_sum / s.init_dma_samples, st.ai_block_cycles * 20);
  }
  const AxMixer *mixer = st.mode == Mode::Native ? st.mixer.get() : st.shadow.get();
  if (mixer) {
    const auto &m = mixer->GetStats();
    std::fprintf(stderr,
                 "[audio] mixer: %" PRIu64 " command lists, program CRC %08X%s, %" PRIu64
                 " unknown mails, coefficients %s\n",
                 m.command_lists, m.last_crc, m.wrong_program ? " (not supported)" : "",
                 m.unknown_mails, mixer->HasCoefficients() ? "loaded" : "missing");
  }
  if (st.mode == Mode::Shadow) {
    std::fprintf(stderr,
                 "[audio] shadow: %" PRIu64 " frames compared, %" PRIu64 " with differences, %" PRIu64
                 " of %" PRIu64 " bytes differ\n",
                 s.shadow_frames, s.shadow_bad_frames, s.shadow_different_bytes, s.shadow_bytes);
  } else {
    std::fprintf(stderr,
                 "[audio] native: %" PRIu64 " AI buffers, %" PRIu64 " ARAM transfers (%" PRIu64
                 " bytes)\n",
                 s.ai_buffers, s.aram_transfers, s.aram_bytes);
  }
}

void Setup(std::unique_ptr<AudioHost> host, Mode mode, std::vector<mp7::host::Function> *functions) {
  static State state;
  if (s_state) {
    std::fprintf(stderr, "[audio] audio and audio-shadow can't both be on; using the first\n");
    return;
  }
  s_state = &state;
  state.mode = mode;
  state.host = std::move(host);
  if (const char *path = std::getenv("GP7AUDIO_DUMP"); path && *path)
    state.dump.Open(path);

  s_audio = mp7::ActiveRegion().audio;
  auto add = [functions](u32 address, mp7::host::Handler handler, const char *name) {
    functions->push_back({address, handler, name});
  };
  // Observed in both modes (the handlers return false where nothing is replaced).
  add(s_audio.ai_init_dma, AIInitDMA, "AIInitDMA");
  add(s_audio.ai_init, AIInit, "AIInit");
  add(s_audio.dsp_init, DSPInit, "DSPInit");
  add(s_audio.dsp_check_mail_to_dsp, DSPCheckMailToDSP, "DSPCheckMailToDSP");
  add(s_audio.dsp_send_mail_to_dsp, DSPSendMailToDSP, "DSPSendMailToDSP");
  if (mode == Mode::Native) {
    add(s_audio.ai_start_dma, AIStartDMA, "AIStartDMA");
    add(s_audio.ai_stop_dma, AIStopDMA, "AIStopDMA");
    add(s_audio.ai_get_dma_start_addr, AIGetDMAStartAddr, "AIGetDMAStartAddr");
    add(s_audio.ar_start_dma, ARStartDMA, "ARStartDMA");
    add(s_audio.ar_get_dma_status, ARGetDMAStatus, "ARGetDMAStatus");
    add(s_audio.dsp_check_mail_from_dsp, DSPCheckMailFromDSP, "DSPCheckMailFromDSP");
    add(s_audio.dsp_read_mail_from_dsp, DSPReadMailFromDSP, "DSPReadMailFromDSP");
  }
  // GP7AUDIO_GUEST_INIT=1 keeps them guest code on a host that could replace
  // them, to compare the state they leave.
  const char *guest_init = std::getenv("GP7AUDIO_GUEST_INIT");
  state.native_init = mode == Mode::Native && state.host->NativeInit() &&
                      !(guest_init && *guest_init && *guest_init != '0');
  if (state.native_init) {
    add(s_audio.os_init_audio_system, OSInitAudioSystem, "__OSInitAudioSystem");
    add(s_audio.os_stop_audio_system, OSStopAudioSystem, "__OSStopAudioSystem");
    add(s_audio.ar_init, ARInit, "ARInit");
  }
}

// After the core has memory (first handler call or host start).
void Attach() {
  State &st = *s_state;
  st.ai_block_cycles = st.host->AiBlockCycles();
  if (st.mode == Mode::Native) {
    if (st.mixer)
      return;
    st.memory.Set(st.host->Ram(), st.host->RamSize());
    st.aram = st.host->GetAram();
    st.mixer = std::make_unique<AxMixer>(&st.memory, &st.aram);
    st.mixer->LoadCoefficients(st.host->CoefficientPaths());
    st.mixer->Out().SetRaise(RaiseDsp, nullptr);
    st.mixer->Reset();
    // 108 MHz / 3,372: the console's "32 kHz".
    st.sink = st.host->MakeSink(32028);
  } else {
    if (st.shadow)
      return;
    st.shadow_memory.Attach(st.host->Ram(), st.host->RamSize());
    st.shadow_aram = st.host->GetAram();
    st.shadow_aram.writable = false;
    st.shadow = std::make_unique<AxMixer>(&st.shadow_memory, &st.shadow_aram);
    st.shadow->LoadCoefficients(st.host->CoefficientPaths());
    st.shadow->Out().SetRaise(IgnoreRaise, nullptr);
    st.shadow->Reset();
  }
}

namespace {
State &Ready() {
  if (!s_state->attached) {
    s_state->attached = true;
    Attach();
  }
  return *s_state;
}

void PushLe32(std::vector<u8> &out, u32 v) {
  for (int i = 0; i < 4; ++i)
    out.push_back(static_cast<u8>((v >> (8 * i)) & 0xFFu));
}

bool PopLe32(const u8 *data, std::size_t size, std::size_t &pos, u32 &v) {
  if (pos > size || 4 > size - pos)
    return false;
  v = static_cast<u32>(data[pos]) | (static_cast<u32>(data[pos + 1]) << 8) |
      (static_cast<u32>(data[pos + 2]) << 16) | (static_cast<u32>(data[pos + 3]) << 24);
  pos += 4;
  return true;
}
} // namespace

bool IsNativeActive() { return s_state != nullptr && s_state->mode == Mode::Native; }

bool SaveState(std::vector<u8> &out, std::string *error) {
  out.clear();
  if (!IsNativeActive())
    return true;
  State &st = Ready();
  if (!st.mixer) {
    if (error)
      *error = "audio mixer not initialized";
    return false;
  }
  PushLe32(out, st.ai.start);
  PushLe32(out, st.ai.blocks);
  PushLe32(out, st.ai.current_start);
  PushLe32(out, st.ai.current_blocks);
  out.push_back(st.ai.enabled ? 1u : 0u);
  PushLe32(out, st.aram_busy);
  st.mixer->SaveState(out);
  return true;
}

bool ValidateState(const u8 *data, std::size_t size, std::string *error) {
  if (!IsNativeActive()) {
    if (size != 0) {
      if (error)
        *error = "save state has audio data but native audio is off";
      return false;
    }
    return true;
  }
  std::size_t pos = 0;
  u32 a = 0, b = 0, c = 0, d = 0, aram_busy = 0;
  if (!PopLe32(data, size, pos, a) || !PopLe32(data, size, pos, b) ||
      !PopLe32(data, size, pos, c) || !PopLe32(data, size, pos, d) ||
      pos >= size || data[pos] > 1u) {
    if (error)
      *error = "corrupt audio AI state";
    return false;
  }
  ++pos;
  if (!PopLe32(data, size, pos, aram_busy) || !AxMixer::ValidateState(data + pos, size - pos)) {
    if (error)
      *error = "corrupt audio mixer state";
    return false;
  }
  return true;
}

bool LoadState(const u8 *data, std::size_t size, std::string *error) {
  if (!ValidateState(data, size, error))
    return false;
  if (!IsNativeActive())
    return true;
  State &st = Ready();
  std::size_t pos = 0;
  PopLe32(data, size, pos, st.ai.start);
  PopLe32(data, size, pos, st.ai.blocks);
  PopLe32(data, size, pos, st.ai.current_start);
  PopLe32(data, size, pos, st.ai.current_blocks);
  st.ai.enabled = data[pos++] != 0;
  PopLe32(data, size, pos, st.aram_busy);
  return st.mixer->LoadState(data + pos, size - pos);
}

} // namespace gp7audio
