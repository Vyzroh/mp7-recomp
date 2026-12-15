// The native replacements (tools/mp7_hle_*.cpp) on the native machine. The card
// part uses the emulator's card file classes (plain files, no emulator state);
// the pads are neutral, or from a replay script, until an input library is attached.
#include "native_host.hpp"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

#include "mp7_hle.hpp"

namespace gp7 {
namespace {

// The emulator's default settings memory (Core/HW/Sram.cpp), without the clock.
constexpr u8 kDefaultSram[64] = {
    0x00, 0x2C, 0xFF, 0xD0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x2C,
    'D', 'O', 'L', 'P', 'H', 'I', 'N', 'S', 'L', 'O', 'T', 'A',
    'D', 'O', 'L', 'P', 'H', 'I', 'N', 'S', 'L', 'O', 'T', 'B',
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x6E, 0x6D, 0, 0, 0, 0};

} // namespace

NativeHost::NativeHost(Core &core, const std::filesystem::path &user) : m_core(core), m_user(user) {
  std::memcpy(m_sram.data(), kDefaultSram, sizeof(kDefaultSram));
  if (!user.empty()) {
    std::ifstream file(user / "GC" / "SRAM.raw", std::ios::binary);
    std::array<char, 4 + 64> raw{};
    if (file.read(raw.data(), raw.size()))
      std::memcpy(m_sram.data(), raw.data() + 4, m_sram.size());
  }
}

int NativeHost::RegisterEvent(const char *, EventCallback callback) {
  m_events.push_back({this, callback});
  return static_cast<int>(m_events.size() - 1);
}

void NativeHost::OnEvent(void *context, u64, s64) {
  auto *event = static_cast<Event *>(context);
  event->callback(*event->host);
}

void NativeHost::ScheduleEvent(int event, s64 cycles_from_now) {
  // Several pending at once are allowed, as with the emulator's events.
  m_core.Schedule(cycles_from_now, OnEvent, &m_events[event], 0);
}

void NativeHost::RemoveEvent(int event) { m_core.Cancel(OnEvent, &m_events[event]); }

bool NativeHost::LoadScript(const std::filesystem::path &script, std::string *error) {
  std::ifstream file(script);
  if (!file) {
    *error = "can't open " + script.string();
    return false;
  }
  std::string line;
  for (int number = 1; std::getline(file, line); ++number) {
    if (const auto hash = line.find('#'); hash != std::string::npos)
      line.resize(hash);
    std::istringstream words(line);
    std::string first, kind;
    if (!(words >> first))
      continue;
    if (first == "end") {
      words >> m_script_end;
      continue;
    }
    if (first == "every" || !(words >> kind))
      continue;
    if (kind == "shot") {
      std::string name;
      words >> name;
      m_shots.emplace_back(std::stoull(first), name);
      continue;
    }
    if (kind != "pad")
      continue;  // RAM pages and checkpoints are the runner's
    Press press;
    press.begin = std::stoull(first);
    u64 hold = 0;
    if (!(words >> press.port >> hold) || press.port > 3) {
      *error = "line " + std::to_string(number) + ": expected <field> pad <port> <hold> <control>...";
      return false;
    }
    press.end = press.begin + hold;
    std::string control;
    while (words >> control) {
      double value = 1.0;
      if (const auto equals = control.find('='); equals != std::string::npos) {
        value = std::stod(control.substr(equals + 1));
        control.resize(equals);
      }
      press.controls.emplace_back(control, value);
    }
    m_presses.push_back(std::move(press));
  }
  m_core.SetFieldHook(OnField, this);
  return true;
}

void NativeHost::SetWindow(Window *window) {
  m_window = window;
  m_core.SetFieldHook(OnField, this);
}

void NativeHost::SetAutomation(const std::filesystem::path &folder) {
  m_automation = folder;
  std::error_code ec;
  std::filesystem::create_directories(folder / "commands", ec);
  std::filesystem::create_directories(folder / "processed", ec);
  m_core.SetFieldHook(OnField, this);
}

void NativeHost::Automate(u64 field) {
  namespace fs = std::filesystem;
  std::error_code ec;
  {
    std::ofstream status(m_automation / "status.tmp", std::ios::trunc);
    status << "present_count=" << field << "\nframe_count=" << field << '\n';
  }
  fs::rename(m_automation / "status.tmp", m_automation / "status.txt", ec);
  std::vector<fs::path> commands;
  for (const auto &item : fs::directory_iterator(m_automation / "commands", ec))
    if (item.path().extension() == ".txt")
      commands.push_back(item.path());
  std::sort(commands.begin(), commands.end());
  for (const fs::path &path : commands) {
    std::ifstream file(path);
    std::string line, command, target;
    while (std::getline(file, line)) {
      if (line.rfind("command=", 0) == 0)
        command = line.substr(8);
      else if (line.rfind("path=", 0) == 0)
        target = line.substr(5);
    }
    file.close();
    std::fprintf(stderr, "[native] automation: %s %s\n", command.c_str(), target.c_str());
    if (command == "stop")
      m_core.RequestStop();
    else if (command == "screenshot" && m_shot && !target.empty())
      m_shot(target);
    fs::rename(path, m_automation / "processed" / path.filename(), ec);
  }
}

void NativeHost::StartAt(const std::string &target, int humans) {
  m_start_at = std::make_unique<mp7::StartAtCore>(target, humans);
  m_core.SetFieldHook(OnField, this);
}

void NativeHost::OnField(void *context, u64 field) {
  auto *self = static_cast<NativeHost *>(context);
  if (self->m_start_at && !self->m_start_failed) {
    const auto press = [self](mp7::StartAtCore::Button button, bool down) {
      const u16 bit = button == mp7::StartAtCore::Button::A ? PAD_BUTTON_A : PAD_BUTTON_START;
      self->m_start_buttons = down ? (self->m_start_buttons | bit) : (self->m_start_buttons & ~bit);
    };
    const auto say = [](const std::string &line) { std::printf("%s\n", line.c_str()); };
    if (!self->m_start_at->OnField(self->m_core.Ram(), press, say)) {
      self->m_start_failed = true;
      self->m_core.RequestStop();
    }
  }
  if (self->m_window && !self->m_window->Pump()) {
    std::fprintf(stderr, "[native] the window was closed\n");
    self->m_core.RequestStop();
  }
  if (!self->m_automation.empty() && field % 30 == 0)
    self->Automate(field);
  if (self->m_shot)
    for (const auto &[at, name] : self->m_shots)
      if (at == field)
        self->m_shot(self->m_shots_folder + "/" + name + ".png");
  if (self->m_script_end && field >= self->m_script_end) {
    std::fprintf(stderr, "replay: finished at field %llu\n", static_cast<unsigned long long>(field));
    self->m_core.RequestStop();
  }
}

GCPadStatus NativeHost::PadStatus(u32 port, bool) {
  GCPadStatus status{};  // neutral
  status.isConnected = port == 0;
  if (m_window)
    status = m_window->Pad(static_cast<int>(port));
  const u64 field = m_core.Fields();
  // A stick value from -1 to 1, as the runner's input override takes it.
  const auto axis = [](double value) {
    const double scaled = 128.0 + value * 127.0;
    return static_cast<u8>(scaled < 0 ? 0 : scaled > 255 ? 255 : scaled);
  };
  if (port == 0 && m_start_buttons) {
    status.button |= m_start_buttons;
    if (m_start_buttons & PAD_BUTTON_A)
      status.analogA = 0xFF;
  }
  for (const Press &press : m_presses) {
    if (press.port != port || field < press.begin || field >= press.end)
      continue;
    for (const auto &[name, value] : press.controls) {
      const bool on = value >= 0.5;
      if (name == "a") { if (on) { status.button |= PAD_BUTTON_A; status.analogA = 0xFF; } }
      else if (name == "b") { if (on) { status.button |= PAD_BUTTON_B; status.analogB = 0xFF; } }
      else if (name == "x") { if (on) status.button |= PAD_BUTTON_X; }
      else if (name == "y") { if (on) status.button |= PAD_BUTTON_Y; }
      else if (name == "z") { if (on) status.button |= PAD_TRIGGER_Z; }
      else if (name == "start") { if (on) status.button |= PAD_BUTTON_START; }
      else if (name == "dpad_up") { if (on) status.button |= PAD_BUTTON_UP; }
      else if (name == "dpad_down") { if (on) status.button |= PAD_BUTTON_DOWN; }
      else if (name == "dpad_left") { if (on) status.button |= PAD_BUTTON_LEFT; }
      else if (name == "dpad_right") { if (on) status.button |= PAD_BUTTON_RIGHT; }
      else if (name == "l") { if (on) { status.button |= PAD_TRIGGER_L; status.triggerLeft = 0xFF; } }
      else if (name == "r") { if (on) { status.button |= PAD_TRIGGER_R; status.triggerRight = 0xFF; } }
      else if (name == "main_x") status.stickX = axis(value);
      else if (name == "main_y") status.stickY = axis(value);
      else if (name == "c_x") status.substickX = axis(value);
      else if (name == "c_y") status.substickY = axis(value);
    }
  }
  return status;
}

void NativeHost::ExecutableReloaded() { m_core.ExecutableReloaded(); }

void NativeHost::TapResetButton() {
  // Pressed now, released a little later; the library polls the state bit.
  m_core.SetInterrupt(irq::kResetButtonState, false);
  m_core.SetInterrupt(irq::kResetSwitch, true);
  m_core.Schedule(Machine::kCyclesPerSecond / 10, [](void *context, u64, s64) {
    static_cast<Core *>(context)->SetInterrupt(irq::kResetButtonState, true);
  }, &m_core, 0);
}

void Install(NativeHost &host, mp7::hle::Options options) {
  using namespace mp7;
  hle::MutableOptions() = std::move(options);
  const hle::Options &on = hle::GetOptions();
  host::SetCurrent(&host);
  hle::Functions functions;
  if (on.card) {
    if (host.SlotAIsGciFolder()) {
      std::filesystem::create_directories(host.GciFolder());
      hle::AddCard(&functions);
    } else {
      std::fprintf(stderr, "[native] card: no --user-dir, so no memory card\n");
    }
  }
  if (on.restart)
    hle::AddRestart(&functions);
  if (on.disc)
    hle::AddDisc(&functions);
  if (on.pad)
    hle::AddPad(&functions);
  if (on.mic)
    hle::AddMic(&functions);
  if (on.time)
    hle::AddTime(&functions);
  host::AddExtraParts(on.extra, &functions);
  const bool any = !functions.empty();
  host::Registry::Configure(std::move(functions));
  if (any)
    host.GetCore().AttachHleHook(host::Registry::Call);
}

} // namespace gp7
