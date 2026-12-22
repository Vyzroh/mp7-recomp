#include "mp7_replay.hpp"

#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/Crypto/SHA1.h"
#include "Common/Hash.h"
#include "Common/HookableEvent.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"
#include "Core/CoreTiming.h"
#include "Core/HW/DSP.h"
#include "Core/HW/EXI/EXI_Device.h"
#include "Core/HW/EXI/EXI_DeviceIPL.h"
#include "Core/HW/Memmap.h"
#include "Core/System.h"
#include "InputCommon/ControllerInterface/Touch/InputOverrider.h"
#include "VideoCommon/FrameDumper.h"
#include "VideoCommon/VideoEvents.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;

namespace mp7 {
namespace {
using ciface::Touch::ControlID;

const std::map<std::string, ControlID, std::less<>> kControls = {
    {"a", ControlID::GCPAD_A_BUTTON},
    {"b", ControlID::GCPAD_B_BUTTON},
    {"x", ControlID::GCPAD_X_BUTTON},
    {"y", ControlID::GCPAD_Y_BUTTON},
    {"z", ControlID::GCPAD_Z_BUTTON},
    {"start", ControlID::GCPAD_START_BUTTON},
    {"dpad_up", ControlID::GCPAD_DPAD_UP},
    {"dpad_down", ControlID::GCPAD_DPAD_DOWN},
    {"dpad_left", ControlID::GCPAD_DPAD_LEFT},
    {"dpad_right", ControlID::GCPAD_DPAD_RIGHT},
    {"l", ControlID::GCPAD_L_DIGITAL},
    {"r", ControlID::GCPAD_R_DIGITAL},
    {"main_x", ControlID::GCPAD_MAIN_STICK_X},
    {"main_y", ControlID::GCPAD_MAIN_STICK_Y},
    {"c_x", ControlID::GCPAD_C_STICK_X},
    {"c_y", ControlID::GCPAD_C_STICK_Y},
};

// 2005-12-13 12:00:00 UTC. Any fixed value works.
constexpr u32 kFixedClock = 1134475200;
constexpr std::size_t kPageSize = 0x10000;

// Guest globals from the matching decomp's symbol file.
constexpr u32 kGlobalCounter = 0x802F2C3C;
constexpr u32 kCurrentOverlay = 0x802F2F3C;
constexpr u32 kRandomSeed = 0x802F21EC;

struct Press {
  u64 begin = 0;
  u64 end = 0;
  int port = 0;
  std::vector<std::pair<ControlID, double>> controls;
};

struct Shot {
  u64 field = 0;
  std::string name;
};
} // namespace

struct Replay::Impl {
  std::vector<Press> presses;
  std::vector<Shot> shots;
  std::vector<Shot> dumps;
  u64 every = 300;
  u64 end = 0;
  fs::path output;

  u64 field = 0;
  bool done = false;
  std::function<void()> stop;
  Common::EventHook hook;
  std::ofstream checkpoints;
  std::ofstream pages;

  void ApplyInput() const;
  void Checkpoint();
  void OnField();
};

void Replay::Impl::ApplyInput() const {
  for (int port = 0; port < 4; ++port) {
    for (int id = ciface::Touch::FIRST_GC_CONTROL;
         id <= ciface::Touch::LAST_GC_CONTROL; ++id)
      ciface::Touch::SetControlState(port, static_cast<ControlID>(id), 0.0);
  }
  for (const Press &press : presses) {
    if (field < press.begin || field >= press.end)
      continue;
    for (const auto &[control, value] : press.controls)
      ciface::Touch::SetControlState(press.port, control, value);
  }
}

void Replay::Impl::Checkpoint() {
  auto &system = Core::System::GetInstance();
  auto &memory = system.GetMemory();
  const u8 *ram = memory.GetRAM();
  const std::size_t ram_size = memory.GetRamSizeReal();
  const u8 *aram = system.GetDSP().GetARAMPtr();
  if (!ram)
    return;

  const auto read32 = [&](u32 address) {
    return Common::swap32(ram + (address & 0x01FFFFFF));
  };
  checkpoints << field << ',' << system.GetCoreTiming().GetTicks() << ','
              << static_cast<s32>(read32(kCurrentOverlay)) << ','
              << read32(kGlobalCounter) << ',' << read32(kRandomSeed) << ','
              << Common::SHA1::DigestToString(
                     Common::SHA1::CalculateDigest(ram, ram_size))
              << ','
              << (aram ? Common::SHA1::DigestToString(
                             Common::SHA1::CalculateDigest(aram, DSP::ARAM_SIZE))
                       : std::string{})
              << '\n';

  // Per-page checksums show where two runs first differ.
  pages << field;
  for (std::size_t offset = 0; offset < ram_size; offset += kPageSize) {
    char text[10];
    std::snprintf(text, sizeof(text), ",%08x",
                  Common::ComputeCRC32(ram + offset,
                                       std::min(kPageSize, ram_size - offset)));
    pages << text;
  }
  pages << '\n';
}

void Replay::Impl::OnField() {
  if (done)
    return;
  ++field;
  ApplyInput();
  if (field % every == 0 || field == end)
    Checkpoint();
  for (const Shot &shot : shots) {
    if (shot.field == field && g_frame_dumper)
      g_frame_dumper->SaveScreenshot((output / (shot.name + ".png")).string());
  }
  for (const Shot &dump : dumps) {
    if (dump.field != field)
      continue;
    auto &memory = Core::System::GetInstance().GetMemory();
    std::ofstream(output / (dump.name + ".bin"), std::ios::binary)
        .write(reinterpret_cast<const char *>(memory.GetRAM()),
               memory.GetRamSizeReal());
  }
  // Leave a few fields after the last checkpoint so a final screenshot lands.
  if (field >= end + 5) {
    done = true;
    checkpoints.flush();
    pages.flush();
    std::cout << "replay: finished at field " << field << std::endl;
    stop();
  }
}

Replay::Replay(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}
Replay::~Replay() = default;

std::unique_ptr<Replay> Replay::Load(const fs::path &script,
                                     const fs::path &output,
                                     std::string *error) {
  std::ifstream input(script);
  if (!input) {
    *error = "can't open replay script";
    return nullptr;
  }
  auto impl = std::make_unique<Impl>();
  std::string line;
  int line_number = 0;
  const auto fail = [&](std::string_view why) {
    *error = "replay script line " + std::to_string(line_number) + ": " +
             std::string(why);
    return nullptr;
  };
  while (std::getline(input, line)) {
    ++line_number;
    line = line.substr(0, line.find('#'));
    std::istringstream words(line);
    std::string first;
    if (!(words >> first))
      continue;
    if (first == "every" || first == "end") {
      u64 value = 0;
      if (!(words >> value) || value == 0)
        return fail("expected a field count");
      (first == "every" ? impl->every : impl->end) = value;
      continue;
    }
    u64 at = 0;
    try {
      at = std::stoull(first);
    } catch (const std::exception &) {
      return fail("expected a field number, 'every' or 'end'");
    }
    std::string action;
    words >> action;
    if (action == "shot" || action == "ram") {
      Shot shot{at, {}};
      if (!(words >> shot.name) ||
          shot.name.find_first_of("/\\:.") != std::string::npos)
        return fail("shot and ram need a plain name");
      (action == "shot" ? impl->shots : impl->dumps).push_back(std::move(shot));
    } else if (action == "pad") {
      // <field> pad <port 0-3> <fields to hold> <control[=value]>...
      Press press;
      u64 hold = 0;
      if (!(words >> press.port >> hold) || press.port < 0 || press.port > 3 ||
          hold == 0)
        return fail("expected: <field> pad <port 0-3> <hold> <control>...");
      press.begin = at;
      press.end = at + hold;
      std::string control;
      while (words >> control) {
        double value = 1.0;
        if (const auto equals = control.find('='); equals != std::string::npos) {
          try {
            value = std::stod(control.substr(equals + 1));
          } catch (const std::exception &) {
            return fail("bad control value");
          }
          control.resize(equals);
        }
        const auto it = kControls.find(control);
        if (it == kControls.end())
          return fail("unknown control '" + control + "'");
        press.controls.emplace_back(it->second, value);
      }
      impl->presses.push_back(std::move(press));
    } else {
      return fail("unknown action '" + action + "'");
    }
  }
  if (impl->end == 0) {
    *error = "replay script needs an 'end <field>' line";
    return nullptr;
  }

  std::error_code ec;
  fs::create_directories(output, ec);
  impl->output = output;
  impl->checkpoints.open(output / "checkpoints.csv", std::ios::binary);
  impl->pages.open(output / "pages.csv", std::ios::binary);
  if (!impl->checkpoints || !impl->pages) {
    *error = "can't write to the replay output folder";
    return nullptr;
  }
  impl->checkpoints << "field,ticks,overlay,global_counter,random_seed,ram_sha1,aram_sha1\n";
  return std::unique_ptr<Replay>(new Replay(std::move(impl)));
}

void Replay::Attach(std::function<void()> stop) {
  // These go above the per-game INI layer, which turns on dual core. Everything
  // that depends on host timing or the host's clock has to be off.
  Config::SetCurrent(Config::MAIN_CPU_THREAD, false);
  ExpansionInterface::CEXIIPL::SetReplayClock(kFixedClock);
  Config::SetCurrent(Config::MAIN_SLOT_B, ExpansionInterface::EXIDeviceType::None);
  Config::SetCurrent(Config::MAIN_EMULATION_SPEED, 0.0f);
  Config::SetCurrent(Config::MAIN_DUMP_AUDIO, true);
  Config::SetCurrent(Config::MAIN_DUMP_AUDIO_SILENT, true);

  for (int port = 0; port < 4; ++port)
    ciface::Touch::RegisterGameCubeInputOverrider(port);
  m_impl->ApplyInput();
  m_impl->stop = std::move(stop);
  Impl *impl = m_impl.get();
  m_impl->hook =
      Core::System::GetInstance().GetVideoEvents().vi_end_field_event.Register(
          [impl] { impl->OnField(); });
}

bool Replay::Finish() {
  m_impl->hook = {};
  m_impl->checkpoints.close();
  m_impl->pages.close();
  if (!m_impl->done)
    std::cout << "replay: stopped early at field " << m_impl->field << std::endl;
  return m_impl->done;
}

} // namespace mp7
