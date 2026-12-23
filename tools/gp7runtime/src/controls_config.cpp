#include "controls_config.hpp"

#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_scancode.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

namespace gp7 {
namespace {

struct ActionInfo {
  const char *key;
  const char *label;
};

constexpr ActionInfo kActions[kPadActionCount] = {
    {"a", "A Button"},
    {"b", "B Button"},
    {"x", "X Button"},
    {"y", "Y Button"},
    {"start", "Start / Pause"},
    {"z", "Z Button"},
    {"l", "L Trigger"},
    {"r", "R Trigger"},
    {"dpad_up", "D-Pad Up"},
    {"dpad_down", "D-Pad Down"},
    {"dpad_left", "D-Pad Left"},
    {"dpad_right", "D-Pad Right"},
    {"stick_up", "Control Stick Up"},
    {"stick_down", "Control Stick Down"},
    {"stick_left", "Control Stick Left"},
    {"stick_right", "Control Stick Right"},
    {"cstick_up", "C-Stick Up"},
    {"cstick_down", "C-Stick Down"},
    {"cstick_left", "C-Stick Left"},
    {"cstick_right", "C-Stick Right"},
    {"mic", "Microphone (push to talk)"},
};

struct ButtonName {
  const char *name;
  const char *display;
  SDL_GamepadButton button;
};

constexpr ButtonName kButtonNames[] = {
    {"South", "South (A)", SDL_GAMEPAD_BUTTON_SOUTH},
    {"East", "East (B)", SDL_GAMEPAD_BUTTON_EAST},
    {"West", "West (X)", SDL_GAMEPAD_BUTTON_WEST},
    {"North", "North (Y)", SDL_GAMEPAD_BUTTON_NORTH},
    {"Back", "Back / Select", SDL_GAMEPAD_BUTTON_BACK},
    {"Guide", "Guide", SDL_GAMEPAD_BUTTON_GUIDE},
    {"Start", "Start", SDL_GAMEPAD_BUTTON_START},
    {"LeftStick", "Left Stick Click", SDL_GAMEPAD_BUTTON_LEFT_STICK},
    {"RightStick", "Right Stick Click", SDL_GAMEPAD_BUTTON_RIGHT_STICK},
    {"LeftShoulder", "Left Bumper", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
    {"RightShoulder", "Right Bumper", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
    {"DPadUp", "D-Pad Up", SDL_GAMEPAD_BUTTON_DPAD_UP},
    {"DPadDown", "D-Pad Down", SDL_GAMEPAD_BUTTON_DPAD_DOWN},
    {"DPadLeft", "D-Pad Left", SDL_GAMEPAD_BUTTON_DPAD_LEFT},
    {"DPadRight", "D-Pad Right", SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
    {"Misc1", "Misc 1", SDL_GAMEPAD_BUTTON_MISC1},
    {"RightPaddle1", "Right Paddle 1", SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1},
    {"LeftPaddle1", "Left Paddle 1", SDL_GAMEPAD_BUTTON_LEFT_PADDLE1},
    {"RightPaddle2", "Right Paddle 2", SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2},
    {"LeftPaddle2", "Left Paddle 2", SDL_GAMEPAD_BUTTON_LEFT_PADDLE2},
    {"Touchpad", "Touchpad", SDL_GAMEPAD_BUTTON_TOUCHPAD},
};

struct AxisName {
  const char *base;     // "LeftX"
  const char *display;  // "Left Stick"
  SDL_GamepadAxis axis;
  bool trigger;
};

constexpr AxisName kAxisNames[] = {
    {"LeftX", "Left Stick", SDL_GAMEPAD_AXIS_LEFTX, false},
    {"LeftY", "Left Stick", SDL_GAMEPAD_AXIS_LEFTY, false},
    {"RightX", "Right Stick", SDL_GAMEPAD_AXIS_RIGHTX, false},
    {"RightY", "Right Stick", SDL_GAMEPAD_AXIS_RIGHTY, false},
    {"LeftTrigger", "Left Trigger", SDL_GAMEPAD_AXIS_LEFT_TRIGGER, true},
    {"RightTrigger", "Right Trigger", SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, true},
};

std::string Trim(std::string_view sv) {
  std::size_t start = 0;
  while (start < sv.size() && std::isspace(static_cast<unsigned char>(sv[start])))
    ++start;
  std::size_t end = sv.size();
  while (end > start && std::isspace(static_cast<unsigned char>(sv[end - 1])))
    --end;
  return std::string(sv.substr(start, end - start));
}

std::string Lower(std::string_view sv) {
  std::string out(sv);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

bool IsNoneText(const std::string &text) {
  const std::string low = Lower(text);
  return low.empty() || low == "none" || low == "unbound";
}

constexpr std::size_t Idx(PadAction a) { return static_cast<std::size_t>(a); }

void SetKeys(ControlBindings &b, PadAction a, SDL_Scancode primary, SDL_Scancode secondary = SDL_SCANCODE_UNKNOWN) {
  b.keys[Idx(a)] = {static_cast<int>(primary), static_cast<int>(secondary)};
}

GamepadInput Button(SDL_GamepadButton button) {
  return {GamepadInput::Kind::Button, static_cast<int>(button), 1};
}
GamepadInput Axis(SDL_GamepadAxis axis, int sign) {
  return {GamepadInput::Kind::Axis, static_cast<int>(axis), sign};
}
void SetPad(ControlBindings &b, PadAction a, GamepadInput primary, GamepadInput secondary = {}) {
  b.pad[Idx(a)] = {primary, secondary};
}

// The digital stick deflection of a key or button (what the keyboard has always given).
constexpr int kDigitalStick = 100;
constexpr int kAxisMax = 32767;
constexpr int kDigitalMagnitude = kDigitalStick * kAxisMax / 127 + 1;  // StickValue() then gives 100
constexpr int kTriggerDigital = 230;  // analog trigger level that also presses L / R

bool PadButtonDown(const GamepadState &state, int index) {
  return index >= 0 && index < GamepadState::kButtons && state.buttons[static_cast<std::size_t>(index)];
}

// How hard `input` is pressed, 0..32767 (axes: only the bound direction counts, and
// anything inside the dead zone is nothing).
int Magnitude(const GamepadInput &input, const GamepadState &state, int deadzone, bool digital_as_stick) {
  switch (input.kind) {
  case GamepadInput::Kind::None:
    return 0;
  case GamepadInput::Kind::Button:
    return PadButtonDown(state, input.index) ? (digital_as_stick ? kDigitalMagnitude : kAxisMax) : 0;
  case GamepadInput::Kind::Axis: {
    if (input.index < 0 || input.index >= GamepadState::kAxes)
      return 0;
    const int raw = state.axes[static_cast<std::size_t>(input.index)];
    const int directed = std::min(input.sign < 0 ? -raw : raw, kAxisMax);
    return directed < deadzone ? 0 : std::max(directed, 0);
  }
  }
  return 0;
}

bool SlotDown(const GamepadInput &a, const GamepadInput &b, const GamepadState &state) {
  const auto down = [&](const GamepadInput &in) {
    if (in.kind == GamepadInput::Kind::Button)
      return PadButtonDown(state, in.index);
    if (in.kind == GamepadInput::Kind::Axis && in.index >= 0 && in.index < GamepadState::kAxes) {
      const int raw = state.axes[static_cast<std::size_t>(in.index)];
      return (in.sign < 0 ? -raw : raw) > 16000;
    }
    return false;
  };
  return down(a) || down(b);
}

int PadMagnitude(const ControlBindings &b, PadAction action, const GamepadState &state, bool digital_as_stick) {
  const auto &slots = b.pad[Idx(action)];
  int m = 0;
  for (const GamepadInput &input : slots)
    m = std::max(m, Magnitude(input, state, b.stick_deadzone, digital_as_stick));
  return m;
}

std::uint8_t StickValue(int positive, int negative) {
  const int v = positive - negative;
  return static_cast<std::uint8_t>(std::clamp(128 + v * 127 / kAxisMax, 0, 255));
}

}  // namespace

const char *PadActionLabel(PadAction action) { return kActions[Idx(action)].label; }
const char *PadActionKey(PadAction action) { return kActions[Idx(action)].key; }

void ResetKeyboardBindings(ControlBindings &b) {
  for (auto &slots : b.keys)
    slots = {0, 0};
  // The runner's keyboard layout (mp7_run.cpp WriteFullPadBindings): Z/X/C/V = A/B/X/Y,
  // Left Shift = Z, Enter = Start, WASD or arrows = stick, IJKL = C-stick, Q/E = L/R,
  // T/F/G/H = D-pad, M = microphone.
  SetKeys(b, PadAction::A, SDL_SCANCODE_Z);
  SetKeys(b, PadAction::B, SDL_SCANCODE_X);
  SetKeys(b, PadAction::X, SDL_SCANCODE_C);
  SetKeys(b, PadAction::Y, SDL_SCANCODE_V);
  SetKeys(b, PadAction::Start, SDL_SCANCODE_RETURN);
  SetKeys(b, PadAction::Z, SDL_SCANCODE_LSHIFT);
  SetKeys(b, PadAction::L, SDL_SCANCODE_Q);
  SetKeys(b, PadAction::R, SDL_SCANCODE_E);
  SetKeys(b, PadAction::DUp, SDL_SCANCODE_T);
  SetKeys(b, PadAction::DDown, SDL_SCANCODE_G);
  SetKeys(b, PadAction::DLeft, SDL_SCANCODE_F);
  SetKeys(b, PadAction::DRight, SDL_SCANCODE_H);
  SetKeys(b, PadAction::StickUp, SDL_SCANCODE_W, SDL_SCANCODE_UP);
  SetKeys(b, PadAction::StickDown, SDL_SCANCODE_S, SDL_SCANCODE_DOWN);
  SetKeys(b, PadAction::StickLeft, SDL_SCANCODE_A, SDL_SCANCODE_LEFT);
  SetKeys(b, PadAction::StickRight, SDL_SCANCODE_D, SDL_SCANCODE_RIGHT);
  SetKeys(b, PadAction::CUp, SDL_SCANCODE_I);
  SetKeys(b, PadAction::CDown, SDL_SCANCODE_K);
  SetKeys(b, PadAction::CLeft, SDL_SCANCODE_J);
  SetKeys(b, PadAction::CRight, SDL_SCANCODE_L);
  SetKeys(b, PadAction::Mic, SDL_SCANCODE_M);
}

void ResetGamepadBindings(ControlBindings &b) {
  for (auto &slots : b.pad)
    slots = {GamepadInput{}, GamepadInput{}};
  b.stick_deadzone = 4000;
  // The runner's layout (GCPadNew.ini: Dolphin's SDL "Button A".."Button Y" are the Xbox
  // names): A south, B east, X west, Y north.
  SetPad(b, PadAction::A, Button(SDL_GAMEPAD_BUTTON_SOUTH));
  SetPad(b, PadAction::B, Button(SDL_GAMEPAD_BUTTON_EAST));
  SetPad(b, PadAction::X, Button(SDL_GAMEPAD_BUTTON_WEST));
  SetPad(b, PadAction::Y, Button(SDL_GAMEPAD_BUTTON_NORTH));
  SetPad(b, PadAction::Start, Button(SDL_GAMEPAD_BUTTON_START));
  SetPad(b, PadAction::Z, Button(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER));
  SetPad(b, PadAction::L, Axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 1));
  SetPad(b, PadAction::R, Axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 1));
  SetPad(b, PadAction::DUp, Button(SDL_GAMEPAD_BUTTON_DPAD_UP));
  SetPad(b, PadAction::DDown, Button(SDL_GAMEPAD_BUTTON_DPAD_DOWN));
  SetPad(b, PadAction::DLeft, Button(SDL_GAMEPAD_BUTTON_DPAD_LEFT));
  SetPad(b, PadAction::DRight, Button(SDL_GAMEPAD_BUTTON_DPAD_RIGHT));
  SetPad(b, PadAction::StickUp, Axis(SDL_GAMEPAD_AXIS_LEFTY, -1));
  SetPad(b, PadAction::StickDown, Axis(SDL_GAMEPAD_AXIS_LEFTY, 1));
  SetPad(b, PadAction::StickLeft, Axis(SDL_GAMEPAD_AXIS_LEFTX, -1));
  SetPad(b, PadAction::StickRight, Axis(SDL_GAMEPAD_AXIS_LEFTX, 1));
  SetPad(b, PadAction::CUp, Axis(SDL_GAMEPAD_AXIS_RIGHTY, -1));
  SetPad(b, PadAction::CDown, Axis(SDL_GAMEPAD_AXIS_RIGHTY, 1));
  SetPad(b, PadAction::CLeft, Axis(SDL_GAMEPAD_AXIS_RIGHTX, -1));
  SetPad(b, PadAction::CRight, Axis(SDL_GAMEPAD_AXIS_RIGHTX, 1));
  SetPad(b, PadAction::Mic, Button(SDL_GAMEPAD_BUTTON_BACK), Button(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER));
}

ControlBindings DefaultControlBindings() {
  ControlBindings b;
  ResetKeyboardBindings(b);
  ResetGamepadBindings(b);
  return b;
}

std::string KeyName(int scancode) {
  if (scancode <= 0 || scancode >= SDL_SCANCODE_COUNT)
    return "None";
  const char *name = SDL_GetScancodeName(static_cast<SDL_Scancode>(scancode));
  return (name && *name) ? name : "None";
}

int KeyFromName(std::string_view name, bool *ok) {
  const std::string text = Trim(name);
  if (ok)
    *ok = true;
  if (IsNoneText(text))
    return 0;
  const SDL_Scancode code = SDL_GetScancodeFromName(text.c_str());
  if (code == SDL_SCANCODE_UNKNOWN) {
    if (ok)
      *ok = false;
    return 0;
  }
  return static_cast<int>(code);
}

std::string GamepadInputName(const GamepadInput &input) {
  switch (input.kind) {
  case GamepadInput::Kind::None:
    return "None";
  case GamepadInput::Kind::Button:
    for (const ButtonName &b : kButtonNames)
      if (static_cast<int>(b.button) == input.index)
        return b.name;
    return "None";
  case GamepadInput::Kind::Axis:
    for (const AxisName &a : kAxisNames)
      if (static_cast<int>(a.axis) == input.index)
        return a.trigger ? std::string(a.base) : std::string(a.base) + (input.sign < 0 ? "-" : "+");
    return "None";
  }
  return "None";
}

GamepadInput GamepadInputFromName(std::string_view name, bool *ok) {
  const std::string text = Lower(Trim(name));
  if (ok)
    *ok = true;
  if (IsNoneText(text))
    return {};
  for (const ButtonName &b : kButtonNames)
    if (Lower(b.name) == text)
      return Button(b.button);
  for (const AxisName &a : kAxisNames) {
    const std::string base = Lower(a.base);
    if (a.trigger) {
      if (text == base || text == base + "+")
        return Axis(a.axis, 1);
    } else if (text == base + "-") {
      return Axis(a.axis, -1);
    } else if (text == base + "+") {
      return Axis(a.axis, 1);
    }
  }
  if (ok)
    *ok = false;
  return {};
}

std::string GamepadInputDisplayName(const GamepadInput &input) {
  switch (input.kind) {
  case GamepadInput::Kind::None:
    return "Not set";
  case GamepadInput::Kind::Button:
    for (const ButtonName &b : kButtonNames)
      if (static_cast<int>(b.button) == input.index)
        return b.display;
    return "Not set";
  case GamepadInput::Kind::Axis:
    for (const AxisName &a : kAxisNames) {
      if (static_cast<int>(a.axis) != input.index)
        continue;
      if (a.trigger)
        return a.display;
      const bool horizontal = a.axis == SDL_GAMEPAD_AXIS_LEFTX || a.axis == SDL_GAMEPAD_AXIS_RIGHTX;
      const char *dir = horizontal ? (input.sign < 0 ? "Left" : "Right") : (input.sign < 0 ? "Up" : "Down");
      return std::string(a.display) + " " + dir;
    }
    return "Not set";
  }
  return "Not set";
}

bool IsReservedKey(int scancode) {
  return (scancode >= SDL_SCANCODE_F1 && scancode <= SDL_SCANCODE_F8) ||
         scancode == SDL_SCANCODE_F10 || scancode == SDL_SCANCODE_F11 || scancode == SDL_SCANCODE_F12 ||
         scancode == SDL_SCANCODE_ESCAPE || scancode == SDL_SCANCODE_DELETE ||
         scancode == SDL_SCANCODE_BACKSPACE;
}

void AssignKey(ControlBindings &bindings, PadAction action, int slot, int scancode) {
  if (slot < 0 || slot >= kBindingSlots)
    return;
  if (scancode > 0)
    for (auto &slots : bindings.keys)
      for (int &key : slots)
        if (key == scancode)
          key = 0;
  bindings.keys[Idx(action)][static_cast<std::size_t>(slot)] = std::max(scancode, 0);
}

void AssignGamepad(ControlBindings &bindings, PadAction action, int slot, const GamepadInput &input) {
  if (slot < 0 || slot >= kBindingSlots)
    return;
  if (!input.IsNone())
    for (auto &slots : bindings.pad)
      for (GamepadInput &other : slots)
        if (other == input)
          other = {};
  bindings.pad[Idx(action)][static_cast<std::size_t>(slot)] = input;
}

void ParseControlsFromText(const std::string &text, ControlBindings &bindings) {
  std::string_view body = text;
  if (body.size() >= 3 && static_cast<unsigned char>(body[0]) == 0xEF &&
      static_cast<unsigned char>(body[1]) == 0xBB && static_cast<unsigned char>(body[2]) == 0xBF)
    body = body.substr(3);
  std::istringstream in{std::string(body)};
  std::string line;
  std::string section;
  while (std::getline(in, line)) {
    const std::string trimmed = Trim(line);
    if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == ';')
      continue;
    if (trimmed.front() == '[' && trimmed.back() == ']' && trimmed.size() >= 2) {
      section = Lower(Trim(trimmed.substr(1, trimmed.size() - 2)));
      continue;
    }
    if (section != "controls")
      continue;
    const std::size_t eq = trimmed.find('=');
    if (eq == std::string::npos)
      continue;
    const std::string key = Lower(Trim(trimmed.substr(0, eq)));
    const std::string value = Trim(trimmed.substr(eq + 1));

    if (key == "stick_deadzone") {
      try {
        std::size_t pos = 0;
        const int parsed = std::stoi(value, &pos);
        if (pos == value.size())
          bindings.stick_deadzone = std::clamp(parsed, 0, kMaxStickDeadzone);
      } catch (...) {
      }
      continue;
    }
    const bool is_kb = key.rfind("kb_", 0) == 0;
    const bool is_pad = key.rfind("pad_", 0) == 0;
    if (!is_kb && !is_pad)
      continue;
    std::string stem = key.substr(is_kb ? 3 : 4);
    int slot = 0;
    if (!stem.empty() && stem.back() == '2' && stem != "2") {
      slot = 1;
      stem.pop_back();
    }
    for (int i = 0; i < kPadActionCount; ++i) {
      if (stem != kActions[i].key)
        continue;
      bool ok = false;
      if (is_kb) {
        const int code = KeyFromName(value, &ok);
        if (ok)
          bindings.keys[static_cast<std::size_t>(i)][static_cast<std::size_t>(slot)] = code;
      } else {
        const GamepadInput input = GamepadInputFromName(value, &ok);
        if (ok)
          bindings.pad[static_cast<std::size_t>(i)][static_cast<std::size_t>(slot)] = input;
      }
      break;
    }
  }
}

ControlBindings LoadControlsFromUserDir(const std::filesystem::path &user_dir) {
  ControlBindings bindings = DefaultControlBindings();
  std::error_code ec;
  const std::filesystem::path ini = user_dir / "config.ini";
  if (user_dir.empty() || !std::filesystem::is_regular_file(ini, ec))
    return bindings;
  std::ifstream in(ini, std::ios::binary);
  if (!in)
    return bindings;
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  ParseControlsFromText(text, bindings);
  return bindings;
}

std::vector<IniUpdate> ControlsToIniUpdates(const ControlBindings &bindings) {
  std::vector<IniUpdate> updates;
  for (int i = 0; i < kPadActionCount; ++i) {
    const std::string stem = kActions[i].key;
    for (int slot = 0; slot < kBindingSlots; ++slot) {
      const std::string suffix = slot == 0 ? "" : "2";
      updates.push_back({"Controls", "kb_" + stem + suffix,
                         KeyName(bindings.keys[static_cast<std::size_t>(i)][static_cast<std::size_t>(slot)])});
    }
  }
  for (int i = 0; i < kPadActionCount; ++i) {
    const std::string stem = kActions[i].key;
    for (int slot = 0; slot < kBindingSlots; ++slot) {
      const std::string suffix = slot == 0 ? "" : "2";
      updates.push_back({"Controls", "pad_" + stem + suffix,
                         GamepadInputName(bindings.pad[static_cast<std::size_t>(i)][static_cast<std::size_t>(slot)])});
    }
  }
  updates.push_back({"Controls", "stick_deadzone", std::to_string(std::clamp(bindings.stick_deadzone, 0, kMaxStickDeadzone))});
  return updates;
}

bool SaveControlsToUserDir(const std::filesystem::path &user_dir, const ControlBindings &bindings,
                           std::string *error) {
  return UpdateIniFileAtomic(user_dir / "config.ini", ControlsToIniUpdates(bindings), "", error);
}

GCPadStatus PadFromKeyboard(const ControlBindings &b, const bool *keys) {
  GCPadStatus s{};
  const auto down = [&](PadAction action) {
    for (int code : b.keys[Idx(action)])
      if (code > 0 && code < kScancodeCount && keys[code])
        return true;
    return false;
  };
  if (down(PadAction::A)) s.button |= PAD_BUTTON_A;
  if (down(PadAction::B)) s.button |= PAD_BUTTON_B;
  if (down(PadAction::X)) s.button |= PAD_BUTTON_X;
  if (down(PadAction::Y)) s.button |= PAD_BUTTON_Y;
  if (down(PadAction::Start)) s.button |= PAD_BUTTON_START;
  if (down(PadAction::Z)) s.button |= PAD_TRIGGER_Z;
  if (down(PadAction::L)) { s.button |= PAD_TRIGGER_L; s.triggerLeft = 0xFF; }
  if (down(PadAction::R)) { s.button |= PAD_TRIGGER_R; s.triggerRight = 0xFF; }
  if (down(PadAction::DUp)) s.button |= PAD_BUTTON_UP;
  if (down(PadAction::DDown)) s.button |= PAD_BUTTON_DOWN;
  if (down(PadAction::DLeft)) s.button |= PAD_BUTTON_LEFT;
  if (down(PadAction::DRight)) s.button |= PAD_BUTTON_RIGHT;
  const auto axis = [&](PadAction positive, PadAction negative) {
    return static_cast<std::uint8_t>(128 + ((down(positive) ? 1 : 0) - (down(negative) ? 1 : 0)) * kDigitalStick);
  };
  s.stickX = axis(PadAction::StickRight, PadAction::StickLeft);
  s.stickY = axis(PadAction::StickUp, PadAction::StickDown);
  s.substickX = axis(PadAction::CRight, PadAction::CLeft);
  s.substickY = axis(PadAction::CUp, PadAction::CDown);
  if (s.button & PAD_BUTTON_A) s.analogA = 0xFF;
  if (s.button & PAD_BUTTON_B) s.analogB = 0xFF;
  return s;
}

bool KeyboardMicPressed(const ControlBindings &b, const bool *keys) {
  for (int code : b.keys[Idx(PadAction::Mic)])
    if (code > 0 && code < kScancodeCount && keys[code])
      return true;
  return false;
}

GCPadStatus PadFromGamepad(const ControlBindings &b, const GamepadState &state) {
  GCPadStatus s{};
  const auto down = [&](PadAction action) {
    for (const GamepadInput &input : b.pad[Idx(action)])
      if (SlotDown(input, GamepadInput{}, state))
        return true;
    return false;
  };
  if (down(PadAction::A)) s.button |= PAD_BUTTON_A;
  if (down(PadAction::B)) s.button |= PAD_BUTTON_B;
  if (down(PadAction::X)) s.button |= PAD_BUTTON_X;
  if (down(PadAction::Y)) s.button |= PAD_BUTTON_Y;
  if (down(PadAction::Start)) s.button |= PAD_BUTTON_START;
  if (down(PadAction::Z)) s.button |= PAD_TRIGGER_Z;
  if (down(PadAction::DUp)) s.button |= PAD_BUTTON_UP;
  if (down(PadAction::DDown)) s.button |= PAD_BUTTON_DOWN;
  if (down(PadAction::DLeft)) s.button |= PAD_BUTTON_LEFT;
  if (down(PadAction::DRight)) s.button |= PAD_BUTTON_RIGHT;
  const auto stick = [&](PadAction positive, PadAction negative) {
    return StickValue(PadMagnitude(b, positive, state, true), PadMagnitude(b, negative, state, true));
  };
  s.stickX = stick(PadAction::StickRight, PadAction::StickLeft);
  s.stickY = stick(PadAction::StickUp, PadAction::StickDown);
  s.substickX = stick(PadAction::CRight, PadAction::CLeft);
  s.substickY = stick(PadAction::CUp, PadAction::CDown);
  const auto trigger = [&](PadAction action) {
    // Triggers are analog without a dead zone; a button on L/R is fully pressed.
    int m = 0;
    for (const GamepadInput &input : b.pad[Idx(action)])
      m = std::max(m, Magnitude(input, state, 0, false));
    return static_cast<std::uint8_t>(std::clamp(m * 255 / kAxisMax, 0, 255));
  };
  s.triggerLeft = trigger(PadAction::L);
  s.triggerRight = trigger(PadAction::R);
  if (s.triggerLeft > kTriggerDigital) s.button |= PAD_TRIGGER_L;
  if (s.triggerRight > kTriggerDigital) s.button |= PAD_TRIGGER_R;
  if (s.button & PAD_BUTTON_A) s.analogA = 0xFF;
  if (s.button & PAD_BUTTON_B) s.analogB = 0xFF;
  return s;
}

bool GamepadMicPressed(const ControlBindings &b, const GamepadState &state) {
  for (const GamepadInput &input : b.pad[Idx(PadAction::Mic)])
    if (SlotDown(input, GamepadInput{}, state))
      return true;
  return false;
}

}  // namespace gp7
