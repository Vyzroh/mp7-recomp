// AudioHost on the emulator core (the runner of Phase 2): its scheduler for the
// events, its DSP interface for the three interrupts, its audio RAM, and its
// audio settings for the output.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "audio_hle_internal.hpp"
#include "audio_out.hpp"

#include <array>
#include <string>

#include "AudioCommon/Enums.h"
#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Core/Config/MainSettings.h"
#include "Core/CoreTiming.h"
#include "Core/HW/AudioInterface.h"
#include "Core/HW/DSP.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/SystemTimers.h"
#include "Core/System.h"

namespace gp7audio {
namespace {

class DolphinAudioHost final : public AudioHost {
public:
  u64 Ticks() override { return System().GetCoreTiming().GetTicks(); }

  u32 AiBlockCycles() override {
    // As the emulator's AudioDMACallback period: one 32-byte block at
    // 108 MHz / divisor (3,372 for 32 kHz, the rate this game uses).
    auto &system = System();
    const u64 clock = system.GetSystemTimers().GetTicksPerSecond();
    const u64 divisor = system.GetAudioInterface().GetAIDSampleRateDivisor();
    return static_cast<u32>(clock * divisor / (108000000ull * 4 / 32));
  }

  void Schedule(Event event, s64 cycles) override {
    System().GetCoreTiming().ScheduleEvent(cycles, Type(event), static_cast<u64>(event));
  }
  void Cancel(Event event) override { System().GetCoreTiming().RemoveAllEvents(Type(event)); }

  void Raise(Irq irq, int cycles) override {
    DSP::DSPInterruptType type = DSP::INT_DSP;
    if (irq == Irq::AiDma)
      type = DSP::INT_AID;
    else if (irq == Irq::AramDma)
      type = DSP::INT_ARAM;
    System().GetDSP().GenerateDSPInterruptFromDSPEmu(type, cycles);
  }

  u8 *Ram() override { return System().GetMemory().GetRAM(); }
  u32 RamSize() override { return System().GetMemory().GetRamSizeReal(); }

  Aram GetAram() override {
    Aram aram;
    aram.data = System().GetDSP().GetARAMPtr();
    aram.mask = DSP::ARAM_MASK;
    return aram;
  }

  std::vector<std::string> CoefficientPaths() override {
    // The same files, in the same order, as the emulator's AX code.
    return {File::GetUserPath(D_GCUSER_IDX) + "dsp_coef.bin",
            File::GetSysDirectory() + "/GC/dsp_coef.bin"};
  }

  std::unique_ptr<AudioSink> MakeSink(u32 rate) override {
    if (Config::Get(Config::MAIN_AUDIO_BACKEND) == BACKEND_NULLSOUND)
      return nullptr;  // headless runs
    const float gain = Config::Get(Config::MAIN_AUDIO_MUTED) ?
                           0.0f :
                           static_cast<float>(Config::Get(Config::MAIN_AUDIO_VOLUME)) / 100.0f;
    return MakeCubebSink(rate, gain);
  }

private:
  static Core::System &System() { return Core::System::GetInstance(); }

  CoreTiming::EventType *Type(Event event) {
    auto &type = m_types[static_cast<u32>(event)];
    if (!type) {
      static constexpr std::array<const char *, 2> names{"GP7AudioAiBuffer", "GP7AudioAram"};
      type = System().GetCoreTiming().RegisterEvent(
          names[static_cast<u32>(event)],
          [](Core::System &, u64 userdata, s64) { OnEvent(static_cast<Event>(userdata)); });
    }
    return type;
  }

  std::array<CoreTiming::EventType *, static_cast<u32>(Event::Count)> m_types{};
};

} // namespace

void AddAudio(std::vector<mp7::host::Function> *functions, Mode mode) {
  Setup(std::make_unique<DolphinAudioHost>(), mode, functions);
}

namespace {
// --native-io audio / audio-shadow (not part of "all").
const mp7::host::PartRegistrar s_native("audio", [](std::vector<mp7::host::Function> *functions) {
  AddAudio(functions, Mode::Native);
});
const mp7::host::PartRegistrar s_shadow("audio-shadow",
                                        [](std::vector<mp7::host::Function> *functions) {
                                          AddAudio(functions, Mode::Shadow);
                                        });
} // namespace

} // namespace gp7audio
