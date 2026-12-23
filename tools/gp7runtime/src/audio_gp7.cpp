// gp7audio::AudioHost on the native machine: its clock and events, the DSP
// interface's interrupt bits and audio RAM of devices.cpp, and Cubeb output.
#include "audio_gp7.hpp"

#include <cstdio>

#include "audio_hle_internal.hpp"
#include "audio_out.hpp"
#include "save_paths.hpp"

namespace gp7 {
namespace {

struct Context {
  Core *core = nullptr;
  Devices *devices = nullptr;
  std::filesystem::path user, program;
  bool output = false;
  float gain = 1.0f;
};
Context s_context;

class NativeAudioHost final : public gp7audio::AudioHost {
public:
  NativeAudioHost() {
    if (s_context.core) {
      s_context.core->RegisterEventId(
          event_id::kAudioAiBufferEnd, Fire,
          &m_slots[static_cast<u32>(gp7audio::Event::AiBufferEnd)]);
      s_context.core->RegisterEventId(
          event_id::kAudioAramDone, Fire,
          &m_slots[static_cast<u32>(gp7audio::Event::AramDone)]);
      s_context.core->RegisterEventId(event_id::kAudioRaiseLater, RaiseLater, &m_raise);
    }
  }
  u64 Ticks() override { return s_context.core->Cycles(); }
  // One 32-byte block at 32,028 Hz: 108 MHz / 3,372 per stereo sample, 8 samples,
  // in 486 MHz CPU cycles (as the emulator's AI DMA period).
  u32 AiBlockCycles() override { return 121'392; }

  void Schedule(gp7audio::Event event, s64 cycles) override {
    s_context.core->Schedule(cycles, Fire, &m_slots[static_cast<u32>(event)],
                             static_cast<u64>(event));
  }
  void Cancel(gp7audio::Event event) override {
    s_context.core->Cancel(Fire, &m_slots[static_cast<u32>(event)]);
  }

  void Raise(gp7audio::Irq irq, int cycles) override {
    const u16 bit = static_cast<u16>(irq);
    if (cycles <= 0) {
      DspRaise(*s_context.devices, bit);
      return;
    }
    s_context.core->Schedule(cycles, RaiseLater, &m_raise, bit);
  }
  void CancelRaises() override { s_context.core->Cancel(RaiseLater, &m_raise); }

  u8 *Ram() override { return s_context.core->Ram(); }
  u32 RamSize() override { return s_context.core->RamSize(); }

  gp7audio::Aram GetAram() override {
    gp7audio::Aram aram;
    aram.data = DspAram(*s_context.devices);
    aram.mask = 0x00FFFFFF;
    return aram;
  }

  std::vector<std::string> CoefficientPaths() override {
    std::vector<std::string> paths;
    if (!s_context.user.empty())
      paths.push_back(PathToUtf8(s_context.user / "GC" / "dsp_coef.bin"));
    paths.push_back(PathToUtf8(s_context.program / "Sys" / "GC" / "dsp_coef.bin"));
    return paths;
  }

  std::unique_ptr<gp7audio::AudioSink> MakeSink(u32 rate) override {
    return s_context.output ? gp7audio::MakeCubebSink(rate, s_context.gain) : nullptr;
  }

  // The init functions are host code here; their register state goes straight
  // into devices.cpp, so its start-up, mailbox, ARAM and AI stand-ins stay unused.
  bool NativeInit() override { return true; }
  void SetDspControl(u16 clear, u16 set) override { DspSetControl(*s_context.devices, clear, set); }
  void SetAramConfig(u16 value) override { DspSetAramConfig(*s_context.devices, value); }
  void ResetAi(u32 control) override { AiReset(*s_context.devices, control); }
  void SetAiInterruptMask(bool enabled) override { AiSetInterruptMask(*s_context.devices, enabled); }

private:
  static void Fire(void *, u64 event, s64) { gp7audio::OnEvent(static_cast<gp7audio::Event>(event)); }
  static void RaiseLater(void *, u64 bit, s64) { DspRaise(*s_context.devices, static_cast<u16>(bit)); }
  int m_slots[static_cast<u32>(gp7audio::Event::Count)]{};
  int m_raise = 0;
};

const mp7::host::PartRegistrar s_audio("audio", [](std::vector<mp7::host::Function> *functions) {
  if (!s_context.core) {
    std::fprintf(stderr, "[native] audio: no machine; left out\n");
    return;
  }
  gp7audio::Setup(std::make_unique<NativeAudioHost>(), gp7audio::Mode::Native, functions);
});

} // namespace

void SetAudioMachine(Core &core, Devices &devices, const std::filesystem::path &user,
                     const std::filesystem::path &program_folder, bool output, float gain) {
  s_context = {&core, &devices, user, program_folder, output, gain};
}

} // namespace gp7
