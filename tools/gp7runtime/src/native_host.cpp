// The native replacements (tools/mp7_hle_*.cpp) on the native machine. The card
// part uses the emulator's card file classes (plain files, no emulator state);
// the pads are neutral, or from a replay script, until an input library is attached.
#include "native_host.hpp"
#include "host_log.hpp"
#include "precise_sleep.hpp"
#include "save_paths.hpp"
#include "session_log.hpp"

#include <cstdio>
#include <cstdlib>
#include <thread>
#include <cstring>
#include <ctime>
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

NativeHost::NativeHost(Core &core, const std::filesystem::path &save_root)
    : m_core(core), m_save_root(save_root) {
  m_core.RegisterEventId(event_id::kHostResetRelease, OnResetRelease, &m_core);
  m_core.SetFieldHook(OnField, this);
  std::memcpy(m_sram.data(), kDefaultSram, sizeof(kDefaultSram));
  if (!save_root.empty()) {
    std::ifstream file(save_root / "GC" / m_save_region.SramName(), std::ios::binary);
    std::array<char, 4 + 64> raw{};
    if (file.read(raw.data(), raw.size())) {
      std::memcpy(m_sram_prefix.data(), raw.data(), m_sram_prefix.size());
      std::memcpy(m_sram.data(), raw.data() + 4, m_sram.size());
    }
  }
}

NativeHost::~NativeHost() { FlushSram(); }

void NativeHost::SetLanguage(u8 language) {
  m_sram[0x12] = language;
  // The checksums cover the four 16-bit words from the clock bias to the flags.
  u16 sum = 0, inverse = 0;
  for (std::size_t at = 0x0C; at < 0x14; at += 2) {
    const u16 word = static_cast<u16>(m_sram[at] << 8 | m_sram[at + 1]);
    sum = static_cast<u16>(sum + word);
    inverse = static_cast<u16>(inverse + static_cast<u16>(~word));
  }
  m_sram[0] = static_cast<u8>(sum >> 8);
  m_sram[1] = static_cast<u8>(sum);
  m_sram[2] = static_cast<u8>(inverse >> 8);
  m_sram[3] = static_cast<u8>(inverse);
}

void NativeHost::OnSramWritten() {
  if (m_save_root.empty() || !m_sram_writable)
    return;
  m_sram_dirty = true;
  m_core.SetFieldHook(OnField, this);
  const auto now = std::chrono::steady_clock::now();
  if (m_last_sram_write.time_since_epoch().count() == 0 ||
      now - m_last_sram_write >= std::chrono::seconds(1)) {
    FlushSram();
  }
}

void NativeHost::FlushSram() {
  if (!m_sram_dirty || m_save_root.empty() || !m_sram_writable)
    return;
  if (WriteSramAtomic(m_save_root, m_sram_prefix, m_sram, m_save_region)) {
    m_sram_dirty = false;
    m_last_sram_write = std::chrono::steady_clock::now();
  }
}

void NativeHost::BackupSavesBeforeWrite() {
  if (m_save_root.empty() || !m_card_folder.empty())
    return;
  FlushSram();
  BackupSaves(m_save_root, 10, {}, m_save_region);
}

int NativeHost::RegisterEvent(const char *name, EventCallback callback) {
  m_events.push_back({this, callback});
  if (name && std::string_view(name) == "MP7Disc")
    m_core.RegisterEventId(event_id::kHleDisc, OnEvent, &m_events.back());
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

void NativeHost::SetNetplay(Netplay *netplay) {
  m_netplay = netplay;
  if (const char *poke = std::getenv("GP7_NETPLAY_TEST_POKE"))
    m_poke_field = std::strtoull(poke, nullptr, 10);
  m_core.SetFieldHook(OnField, this);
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
    // A file another program (a virus scanner) still holds reads as empty: leave it
    // for the next check instead of losing the command, and keep the later ones
    // behind it in order. Senders never write an empty command.
    // After 10 checks (300 fields) an empty file is treated as broken and set aside.
    if (command.empty() && ++m_empty_command_checks[path.filename().string()] < 10)
      break;
    m_empty_command_checks.erase(path.filename().string());
    if (command.empty()) {
      std::fprintf(stderr, "[native] automation: %s has no command; skipped\n",
                   path.filename().string().c_str());
      fs::rename(path, m_automation / "processed" / path.filename(), ec);
      continue;
    }
    std::fprintf(stderr, "[native] automation: %s %s\n", command.c_str(), target.c_str());
    if (command == "stop") {
      HostLog::Get().SetExitReason("automation stop");
      m_core.RequestStop();
    }
    else if (command == "screenshot" && m_shot && !target.empty())
      m_shot(target);
    fs::rename(path, m_automation / "processed" / path.filename(), ec);
  }
}

void NativeHost::StartAt(const std::string &target, int humans) {
  m_start_at = std::make_unique<mp7::StartAtCore>(target, humans);
  m_core.SetFieldHook(OnField, this);
}

// F12 screenshot, resize notice and the field rate in the title (once a second).
void NativeHost::WindowExtras(u64 field) {
  if (m_window->TakeResized() && m_resized)
    m_resized();
  if (m_window->TakeOverlayToggle() && m_toggle_overlay)
    m_toggle_overlay();
  if (const Window::StateSlotRequest req = m_window->TakeStateSlotRequest();
      req.slot > 0 && m_state_slot_cb)
    m_state_slot_cb(req.slot, req.save);
  if (m_window->TakeScreenshotRequest() && m_shot && !m_screenshot_folder.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(m_screenshot_folder, ec);
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char name[48];
    std::strftime(name, sizeof(name), "%Y-%m-%d_%H-%M-%S", &local);
    // A PNG is written a frame later, so the file can't show yet that a second F12 in the
    // same second took the name: count them here as well.
    std::string stem = name;
    m_shot_serial = stem == m_last_shot_stem ? m_shot_serial + 1 : 1;
    m_last_shot_stem = stem;
    if (m_shot_serial > 1)
      stem += "-" + std::to_string(m_shot_serial);
    std::filesystem::path path = m_screenshot_folder / (stem + ".png");
    for (int n = 2; std::filesystem::exists(path, ec); ++n)
      path = m_screenshot_folder / (stem + "-" + std::to_string(n) + ".png");
    std::printf("[native] screenshot: %s\n", path.string().c_str());
    m_shot(path.string());
  }
  if (m_show_fps) {
    const auto now = std::chrono::steady_clock::now();
    if (now < m_status_until) {
      m_fps_start = now;
      m_fps_field = field;
    } else if (m_fps_start.time_since_epoch().count() == 0) {
      m_fps_start = now;
      m_fps_field = field;
    } else if (now - m_fps_start >= std::chrono::seconds(1)) {
      const double seconds = std::chrono::duration<double>(now - m_fps_start).count();
      char title[64];
      std::snprintf(title, sizeof(title), "Mario Party 7 - %.1f FPS", static_cast<double>(field - m_fps_field) / seconds);
      m_window->SetTitle(title);
      m_fps_start = now;
      m_fps_field = field;
    }
  } else if (m_status_until.time_since_epoch().count() != 0 &&
             std::chrono::steady_clock::now() >= m_status_until) {
    m_status_until = {};
    m_window->SetTitle(m_netplay ? "Mario Party 7 - playing with " + m_netplay->PeerNames()
                                 : "Mario Party 7");
  }
}

void NativeHost::OnField(void *context, u64 field) {
  auto *self = static_cast<NativeHost *>(context);
  session::OnField(field, self->m_core.Cycles(), self->m_core.Cpu().pc, self->m_core.Cpu().lr);
  // Cheat codes first, at the same point of every field on both netplay sides.
  if (self->m_cheats)
    self->m_cheats->Apply(self->m_core.Ram(), self->m_core.RamSize());
  if (self->m_randomizer)
    self->m_randomizer->OnField(self->m_core.Ram(), self->m_core.RamSize());
  self->m_achievements.Frame();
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
  if (self->m_sram_dirty &&
      std::chrono::steady_clock::now() - self->m_last_sram_write >= std::chrono::seconds(1)) {
    self->FlushSram();
  }
  if (self->m_window && !self->m_window->Pump()) {
    std::fprintf(stderr, "[native] the window was closed\n");
    HostLog::Get().SetExitReason("window closed");
    self->m_core.RequestStop();
    if (self->m_netplay)
      self->m_netplay->Quit();
  }
  if (self->m_window)
    self->WindowExtras(field);
  if (!self->m_automation.empty() && field % 30 == 0)
    self->Automate(field);
  if (self->m_shot)
    for (const auto &[at, name] : self->m_shots)
      if (at == field)
        self->m_shot(self->m_shots_folder + "/" + name + ".png");
  if (self->m_script_end && field >= self->m_script_end) {
    std::fprintf(stderr, "replay: finished at field %llu\n", static_cast<unsigned long long>(field));
    HostLog::Get().SetExitReason("replay finished");
    self->m_core.RequestStop();
  }
  if (self->m_field_trigger)
    self->m_field_trigger(field);
  if (self->m_netplay) {
    if (self->m_poke_field && field == self->m_poke_field) {
      self->m_core.Ram()[0x01700000] ^= 0xFF;  // test only: makes this side's RAM differ
      std::fprintf(stderr, "netplay: test poke of RAM 0x81700000 at field %llu\n",
                   static_cast<unsigned long long>(field));
    }
    std::array<GCPadStatus, 4> local;
    for (u32 port = 0; port < 4; ++port)
      local[port] = self->LocalPad(port, field);
    if (!self->m_window)  // tests: the controllers this side brings, played by a replay script
      for (u32 port = 0; port < 4; ++port)
        local[port].isConnected = static_cast<int>(port) < self->m_netplay->LocalPads();
    if (!self->m_netplay->OnField(field, local, self->m_core.Ram(), self->m_core.RamSize()))
      self->m_core.RequestStop();
    // GP7_LOG_PAD=1: also what each GameCube port gets, the same on every PC.
    static const bool log_ports = std::getenv("GP7_LOG_PAD") != nullptr;
    for (u32 port = 0; log_ports && port < 4; ++port) {
      static std::array<u64, 4> last{};
      const GCPadStatus pad = self->m_netplay->Pad(port, field);
      const u64 key = pad.button | u64(pad.stickX) << 16 | u64(pad.stickY) << 24 | u64(pad.isConnected) << 32;
      if (key == std::exchange(last[port], key))
        continue;
      std::fprintf(stderr, "[netpad] port %u field %llu connected=%d buttons=0x%04x stick=%u,%u\n", port + 1,
                   static_cast<unsigned long long>(field), pad.isConnected, pad.button, pad.stickX, pad.stickY);
    }
    // Deterministic mode doesn't pace; in a window, netplay paces itself to the game's
    // field rate (59.94 a second, 50 for the European game).
    if (self->m_window) {
      const auto now = std::chrono::steady_clock::now();
      if (!self->m_pace_started) {
        self->m_pace_started = true;
        self->m_pace_start = now;
      }
      const u64 cycles = self->m_field_cycles ? self->m_field_cycles() : Machine::kCyclesPerSecond * 1001 / 60000;
      self->m_pace_elapsed += std::chrono::nanoseconds((field - self->m_pace_field) * cycles * 1'000'000'000ull /
                                                       Machine::kCyclesPerSecond);
      self->m_pace_field = field;
      const auto due = self->m_pace_start + self->m_pace_elapsed;
      if (now > due + std::chrono::milliseconds(100))
        self->m_pace_start = now - self->m_pace_elapsed;
      else {
        // The host passes the players' input on while it waits for its next field.
        if (self->m_netplay->IsHost())
          while (due - std::chrono::steady_clock::now() > std::chrono::milliseconds(3)) {
            PreciseSleepUntil(std::chrono::steady_clock::now() + std::chrono::milliseconds(1));
            self->m_netplay->Poll(0);
          }
        PreciseSleepUntil(due);
      }
    }
  }
}

GCPadStatus NativeHost::PadStatus(u32 port, bool) {
  const u64 field = m_core.Fields();
  GCPadStatus status = m_netplay ? m_netplay->Pad(port, field) : LocalPad(port, field);
  // --start-at presses on both netplay sides alike (it reads guest RAM), so it
  // isn't part of the exchanged input.
  if (port == 0 && m_start_buttons) {
    status.button |= m_start_buttons;
    if (m_start_buttons & PAD_BUTTON_A)
      status.analogA = 0xFF;
  }
  return status;
}

void NativeHost::Rumble(u32 port, bool on) {
  // In netplay the game runs all four ports here; only this side's own players feel it.
  if (m_netplay) {
    if (!m_netplay->OwnsPort(port))
      return;
    port = m_netplay->LocalPortFor(port);
  }
  if (m_window)
    m_window->Rumble(static_cast<int>(port), on);
}

GCPadStatus NativeHost::LocalPad(u32 port, u64 field) {
  GCPadStatus status{};  // neutral
  status.isConnected = port == 0;
  if (m_window)
    status = m_window->Pad(static_cast<int>(port));
  // A stick value from -1 to 1, as the runner's input override takes it.
  const auto axis = [](double value) {
    const double scaled = 128.0 + value * 127.0;
    return static_cast<u8>(scaled < 0 ? 0 : scaled > 255 ? 255 : scaled);
  };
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
  // GP7_LOG_PAD=1: a line whenever a local pad's buttons or sticks change (to check a
  // key or gamepad remap without a controller in hand).
  static const bool log_pad = std::getenv("GP7_LOG_PAD") != nullptr;
  if (log_pad && port < 4) {
    static u64 last[4] = {~0ull, ~0ull, ~0ull, ~0ull};
    const u64 key = status.button | (u64(status.stickX) << 16) | (u64(status.stickY) << 24) |
                    (u64(status.substickX) << 32) | (u64(status.substickY) << 40);
    if (key != last[port]) {
      last[port] = key;
      std::fprintf(stderr, "[pad] port %u field %llu buttons=0x%04x stick=%u,%u cstick=%u,%u\n", port,
                   static_cast<unsigned long long>(field), status.button, status.stickX, status.stickY,
                   status.substickX, status.substickY);
    }
  }
  return status;
}

void NativeHost::ExecutableReloaded() { m_core.ExecutableReloaded(); }

void NativeHost::OnResetRelease(void *context, u64, s64) {
  static_cast<Core *>(context)->SetInterrupt(irq::kResetButtonState, true);
}

void NativeHost::TapResetButton() {
  // Pressed now, released a little later; the library polls the state bit.
  m_core.SetInterrupt(irq::kResetButtonState, false);
  m_core.SetInterrupt(irq::kResetSwitch, true);
  m_core.Schedule(Machine::kCyclesPerSecond / 10, OnResetRelease, &m_core, 0);
}

void NativeHost::OnStateLoaded() {
  m_sram_dirty = false;
  m_pace_started = false;
  m_pace_field = 0;
  m_pace_elapsed = {};
  for (u32 port = 0; port < 4; ++port)
    Rumble(port, false);
}

void NativeHost::ShowStatusMessage(const std::string &message) {
  if (!m_window)
    return;
  m_window->SetTitle("Mario Party 7 - " + message);
  m_status_until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
}

void Install(NativeHost &host, mp7::hle::Options options) {
  using namespace mp7;
  hle::MutableOptions() = std::move(options);
  const hle::Options &on = hle::GetOptions();
  host::SetCurrent(&host);
  hle::Functions functions;
  if (on.card) {
    if (host.SlotAIsGciFolder()) {
      std::error_code ec;
      std::filesystem::create_directories(host.GciFolderPath(), ec);
      hle::AddCard(&functions);
    } else {
      std::fprintf(stderr, "[native] card: no save folder, so no memory card\n");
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
