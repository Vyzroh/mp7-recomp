// Control bindings of the native host's window: which keyboard keys and gamepad
// buttons/axes drive which GameCube pad input. Data-driven (window_sdl.cpp looks inputs up
// here), stored in config.ini's [Controls] section and edited on the settings window's
// Controls tab. Local only: it never enters the netplay fingerprint, because netplay
// exchanges finished GameCube pad states.
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "InputCommon/GCPadStatus.h"
#include "settings_config.hpp"

namespace gp7 {

enum class PadAction : int {
  A, B, X, Y, Start, Z, L, R,
  DUp, DDown, DLeft, DRight,
  StickUp, StickDown, StickLeft, StickRight,
  CUp, CDown, CLeft, CRight,
  Mic,
  Count,
};
constexpr int kPadActionCount = static_cast<int>(PadAction::Count);
constexpr int kBindingSlots = 2;  // primary and secondary

// Label shown in the UI ("A Button", "Control Stick Up").
const char *PadActionLabel(PadAction action);
// The ini key stem ("a", "dpad_up", "stick_up", "cstick_up", "mic").
const char *PadActionKey(PadAction action);

// A gamepad input: a button, or one direction of an axis (a stick direction, or a
// trigger, which only has the positive direction).
struct GamepadInput {
  enum class Kind : std::uint8_t { None, Button, Axis };
  Kind kind = Kind::None;
  int index = 0;  // SDL_GamepadButton or SDL_GamepadAxis
  int sign = 1;   // axes: +1 or -1
  bool operator==(const GamepadInput &) const = default;
  bool IsNone() const { return kind == Kind::None; }
};

struct ControlBindings {
  // SDL_Scancode values; 0 (SDL_SCANCODE_UNKNOWN) means unbound.
  std::array<std::array<int, kBindingSlots>, kPadActionCount> keys{};
  std::array<std::array<GamepadInput, kBindingSlots>, kPadActionCount> pad{};
  // Gamepad stick dead zone in SDL axis units (0..32767); today's value, 4000, by default.
  int stick_deadzone = 4000;
  bool operator==(const ControlBindings &) const = default;
};
constexpr int kMaxStickDeadzone = 16000;

ControlBindings DefaultControlBindings();
void ResetKeyboardBindings(ControlBindings &bindings);  // the keyboard half to its defaults
void ResetGamepadBindings(ControlBindings &bindings);   // the gamepad half (and dead zone)

// Names as stored in config.ini. Keyboard: SDL's scancode names ("Z", "Left Shift",
// "Return"). Gamepad: "South", "LeftShoulder", "DPadUp", "LeftX-", "RightTrigger".
// "None" or an empty value is unbound.
std::string KeyName(int scancode);
int KeyFromName(std::string_view name, bool *ok = nullptr);
std::string GamepadInputName(const GamepadInput &input);
GamepadInput GamepadInputFromName(std::string_view name, bool *ok = nullptr);
// Friendlier text for the UI ("Left Stick Left", "D-Pad Up").
std::string GamepadInputDisplayName(const GamepadInput &input);

// Keys the settings window and the host keep for themselves (F10 overlay, F11 fullscreen,
// F12 screenshot) and the ones that cancel or clear while capturing (Esc, Delete, Backspace).
bool IsReservedKey(int scancode);

// Binding edits. A key or gamepad input is bound to one slot only: assigning it takes it
// away from any other slot (the slot is left unbound).
void AssignKey(ControlBindings &bindings, PadAction action, int slot, int scancode);
void AssignGamepad(ControlBindings &bindings, PadAction action, int slot, const GamepadInput &input);

// config.ini [Controls]: kb_<action>[2], pad_<action>[2], stick_deadzone. Missing or invalid
// keys keep what `bindings` holds (the defaults for a fresh one).
void ParseControlsFromText(const std::string &text, ControlBindings &bindings);
ControlBindings LoadControlsFromUserDir(const std::filesystem::path &user_dir);
std::vector<IniUpdate> ControlsToIniUpdates(const ControlBindings &bindings);
bool SaveControlsToUserDir(const std::filesystem::path &user_dir, const ControlBindings &bindings,
                           std::string *error = nullptr);

// Lookup: the pad state a set of pressed keys / one gamepad's state makes. These are what
// window_sdl.cpp calls each frame (it only adds the focus check and SDL reads).
// `keys` is SDL's keyboard state (indexed by scancode, kScancodeCount entries).
constexpr int kScancodeCount = 512;
GCPadStatus PadFromKeyboard(const ControlBindings &bindings, const bool *keys);
bool KeyboardMicPressed(const ControlBindings &bindings, const bool *keys);

struct GamepadState {
  static constexpr int kButtons = 32;
  static constexpr int kAxes = 8;
  std::array<bool, kButtons> buttons{};
  std::array<std::int16_t, kAxes> axes{};
};
GCPadStatus PadFromGamepad(const ControlBindings &bindings, const GamepadState &state);
bool GamepadMicPressed(const ControlBindings &bindings, const GamepadState &state);

}  // namespace gp7
