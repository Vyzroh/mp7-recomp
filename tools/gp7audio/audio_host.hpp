// What the native audio code needs from the program that runs the game. The
// runner on the emulator core implements it in audio_dolphin.cpp; the native host
// will implement it with its own scheduler and DSP control register.
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "ax_common.hpp"

namespace gp7audio {

// The three DSP-interface interrupt sources, as bits of DSP control (0xCC00500A).
enum class Irq : u16 { AiDma = 0x08, AramDma = 0x20, Dsp = 0x80 };

enum class Event : u32 { AiBufferEnd = 0, AramDone = 1, Count = 2 };

// Takes finished audio: interleaved left/right 16-bit samples in host order.
class AudioSink {
public:
  virtual ~AudioSink() = default;
  virtual void Push(const s16 *left_right, u32 frames) = 0;
};

class AudioHost {
public:
  virtual ~AudioHost() = default;
  // Guest time in CPU cycles.
  virtual u64 Ticks() = 0;
  // CPU cycles per 32-byte AI block (8 stereo samples): 121,392 at 486 MHz.
  virtual u32 AiBlockCycles() = 0;
  // An occurrence of `event` after `cycles`. Several may be pending. The host
  // calls OnEvent (audio_hle.cpp) on the CPU thread.
  virtual void Schedule(Event event, s64 cycles) = 0;
  virtual void Cancel(Event event) = 0;
  virtual void Raise(Irq irq, int cycles) = 0;
  virtual u8 *Ram() = 0;
  virtual u32 RamSize() = 0;
  // Audio RAM: the emulator's own buffer on the emulator core.
  virtual Aram GetAram() = 0;
  // Files to try for the polyphase coefficients, in order.
  virtual std::vector<std::string> CoefficientPaths() = 0;
  // The output for the native mode; nullptr for none.
  virtual std::unique_ptr<AudioSink> MakeSink(u32 rate) = 0;
};

// The handlers' entry for the host's events.
void OnEvent(Event event);

} // namespace gp7audio
