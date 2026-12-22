// The runner's host for the native replacements: the emulator core provides
// time, events, interrupts, input, sound input, settings and the card folder.
// The native host in tools/gp7runtime implements the same interface without it.
#include "mp7_hle.hpp"

#include "AudioCommon/CubebUtils.h"
#include "Common/Config/Config.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SessionSettings.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/EXI/EXI_Device.h"
#include "Core/HW/EXI/EXI_DeviceMemoryCard.h"
#include "Core/HW/GCPad.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SI/SI.h"
#include "Core/HW/SI/SI_DeviceGCController.h"
#include "Core/HW/Sram.h"
#include "Core/HW/SystemTimers.h"
#include "Core/NetPlay/NetPlayProto.h"
#include "Core/PowerPC/StaticRecomp/StaticRecompHle.h"
#include "Core/System.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"

#include <cubeb/cubeb.h>

#include <algorithm>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace mp7::hle {
namespace {

class DolphinHost final : public Host {
public:
  u8 *Ram() override { return System().GetMemory().GetRAM(); }
  u32 RamSize() override { return System().GetMemory().GetRamSizeReal(); }

  u64 Ticks() override { return System().GetCoreTiming().GetTicks(); }
  u32 TicksPerSecond() override { return System().GetSystemTimers().GetTicksPerSecond(); }
  void Throttle() override {
    auto &timing = System().GetCoreTiming();
    timing.Throttle(timing.GetTicks());
  }

  int RegisterEvent(const char *name, EventCallback callback) override {
    const int index = static_cast<int>(m_events.size());
    CoreTiming::EventType *type =
        System().GetCoreTiming().RegisterEvent(name, [](Core::System &, u64 userdata, s64) {
          auto *self = static_cast<DolphinHost *>(&host::Current());
          self->m_events[userdata].callback(*self);
        });
    m_events.push_back({type, callback});
    return index;
  }
  void ScheduleEvent(int event, s64 cycles_from_now) override {
    System().GetCoreTiming().ScheduleEvent(cycles_from_now, m_events[event].type,
                                           static_cast<u64>(event));
  }
  void RemoveEvent(int event) override {
    System().GetCoreTiming().RemoveAllEvents(m_events[event].type);
  }

  void SetInterrupt(host::Interrupt cause, bool pending) override {
    System().GetProcessorInterface().SetInterrupt(static_cast<u32>(cause), pending);
  }
  void TapResetButton() override { System().GetProcessorInterface().ResetButton_Tap(); }
  void ExecutableReloaded() override { StaticRecompHle::OnExecutableReloaded(); }

  bool NetplayActive() override { return NetPlay::IsNetPlayRunning(); }
  void UpdateInput() override {
    Core::UpdateInputGate(!Config::Get(Config::MAIN_INPUT_BACKGROUND_INPUT),
                          Config::Get(Config::MAIN_LOCK_CURSOR));
    g_controller_interface.SetCurrentInputChannel(ciface::InputChannel::SerialInterface);
    g_controller_interface.UpdateInput();
  }
  GCPadStatus PadStatus(u32 port, bool with_replay) override {
    GCPadStatus status = Pad::GetStatus(static_cast<int>(port));
    if (with_replay) {
      SerialInterface::CSIDevice_GCController::HandleMoviePadStatus(System().GetMovie(),
                                                                    static_cast<int>(port), &status);
    }
    return status;
  }
  void Rumble(u32 port, bool on) override { Pad::Rumble(static_cast<int>(port), on ? 1.0 : 0.0); }
  void DetachSerialDevice(u32 port) override {
    System().GetSerialInterface().ChangeDevice(SerialInterface::SIDEVICE_NONE,
                                               static_cast<int>(port));
  }

  bool MicrophoneInSlotB() override {
    return Config::Get(Config::MAIN_SLOT_B) == ExpansionInterface::EXIDeviceType::Microphone;
  }
  bool MicButton(u32 slot) override { return Pad::GetMicButton(static_cast<int>(slot)); }
  bool OpenMic(u32 rate, u32 frames, MicSink sink, void *user) override {
    m_mic_sink = sink;
    m_mic_user = user;
    return MicWorker().Execute([this, rate, frames] { OpenMicDevice(rate, frames); });
  }
  void CloseMic() override {
    if (m_mic_stream) {
      MicWorker().Execute([this] {
        cubeb_stream_stop(m_mic_stream);
        cubeb_stream_destroy(m_mic_stream);
        m_mic_stream = nullptr;
      });
    }
  }

  bool EmulatesCardHardware() override { return true; }
  bool SlotAIsGciFolder() override {
    return Config::Get(Config::GetInfoForEXIDevice(ExpansionInterface::Slot::A)) ==
           ExpansionInterface::EXIDeviceType::MemoryCardFolder;
  }
  std::string GciFolder() override {
    using namespace ExpansionInterface;
    return CEXIMemoryCard::GetGCIFolderPath(Slot::A, AllowMovieFolder::Yes, System().GetMovie())
               .first +
           '/';
  }
  int MemoryCardSizeSetting() override { return Config::Get(Config::MAIN_MEMORY_CARD_SIZE); }
  bool SaveDataWritable() override { return Config::Get(Config::SESSION_SAVE_DATA_WRITABLE); }
  bool GciFolderCurrentGameOnly() override {
    return Config::Get(Config::SESSION_GCI_FOLDER_CURRENT_GAME_ONLY);
  }
  FlashId CardFlashId() override { return System().GetSRAM().settings_ex.flash_id[0]; }

  u8 *SramSettings() override {
    static_assert(sizeof(Sram) >= sizeof(u32) + 64);
    return reinterpret_cast<u8 *>(&System().GetSRAM()) + sizeof(u32);
  }

private:
  struct Event {
    CoreTiming::EventType *type;
    EventCallback callback;
  };

  static Core::System &System() { return Core::System::GetInstance(); }

  static long OnMicData(cubeb_stream *, void *user, const void *input, void *, long count) {
    auto *self = static_cast<DolphinHost *>(user);
    self->m_mic_sink(self->m_mic_user, static_cast<const s16 *>(input), count);
    return count;
  }

  void OpenMicDevice(u32 rate, u32 frames) {
    if (!m_cubeb)
      m_cubeb = CubebUtils::GetContext();
    if (!m_cubeb)
      return;
    cubeb_stream_params params{};
    params.format = CUBEB_SAMPLE_S16LE;
    params.rate = rate;
    params.channels = 1;
    params.layout = CUBEB_LAYOUT_MONO;
    u32 latency = 0;
    cubeb_get_min_latency(m_cubeb.get(), &params, &latency);
    if (cubeb_stream_init(m_cubeb.get(), &m_mic_stream, "Mario Party 7 Microphone", nullptr,
                          &params, nullptr, nullptr, std::max<u32>(frames, latency), OnMicData,
                          [](cubeb_stream *, void *, cubeb_state) {}, this) != CUBEB_OK) {
      m_mic_stream = nullptr;
      std::cerr << "microphone: can't open the sound input\n";
    } else if (cubeb_stream_start(m_mic_stream) != CUBEB_OK) {
      std::cerr << "microphone: can't start the sound input\n";
    }
  }

  // Made at the first use, so a run without the microphone has no such thread.
  CubebUtils::CoInitSyncWorker &MicWorker() {
    if (!m_mic_worker)
      m_mic_worker = std::make_unique<CubebUtils::CoInitSyncWorker>("Microphone");
    return *m_mic_worker;
  }

  std::vector<Event> m_events;
  std::unique_ptr<CubebUtils::CoInitSyncWorker> m_mic_worker;
  std::shared_ptr<cubeb> m_cubeb;
  cubeb_stream *m_mic_stream = nullptr;
  MicSink m_mic_sink = nullptr;
  void *m_mic_user = nullptr;
};

// Never destroyed, because the sound input can still deliver while the program ends.
DolphinHost &GetHost() {
  static auto *const host = new DolphinHost;
  return *host;
}

} // namespace

void Install(Options options) {
  MutableOptions() = std::move(options);
  const Options &on = GetOptions();
  host::SetCurrent(&GetHost());
  Functions functions;
  if (on.restart)
    AddRestart(&functions);
  if (on.disc)
    AddDisc(&functions);
  if (on.card)
    AddCard(&functions);
  if (on.pad)
    AddPad(&functions);
  if (on.mic)
    AddMic(&functions);
  if (on.time)
    AddTime(&functions);
  host::AddExtraParts(on.extra, &functions);
  const bool any = !functions.empty();
  host::Registry::Configure(std::move(functions));
  StaticRecompHle::Configure(any ? host::Registry::Call : nullptr, host::Registry::PrintStats);
}

} // namespace mp7::hle
