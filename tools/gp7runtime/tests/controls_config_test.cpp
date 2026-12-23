// Control bindings: defaults equal the old hard-coded layout, names round-trip, the
// [Controls] section parses and serialises, and the key / gamepad lookup gives the pad
// states window_sdl.cpp used to compute by hand.
#include "controls_config.hpp"

#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_scancode.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

int g_failures = 0;

void Check(bool cond, const char *msg, int line) {
  if (!cond) {
    std::fprintf(stderr, "FAIL (line %d): %s\n", line, msg);
    ++g_failures;
  }
}
#define CHECK(expr) Check((expr), #expr, __LINE__)

using gp7::ControlBindings;
using gp7::GamepadInput;
using gp7::GamepadState;
using gp7::PadAction;

struct Keys {
  bool down[gp7::kScancodeCount] = {};
  Keys &Press(SDL_Scancode code) {
    down[code] = true;
    return *this;
  }
};

GamepadInput Btn(SDL_GamepadButton b) { return {GamepadInput::Kind::Button, static_cast<int>(b), 1}; }
GamepadInput Ax(SDL_GamepadAxis a, int sign) { return {GamepadInput::Kind::Axis, static_cast<int>(a), sign}; }

void TestNames() {
  CHECK(gp7::KeyName(SDL_SCANCODE_Z) == "Z");
  CHECK(gp7::KeyName(SDL_SCANCODE_LSHIFT) == "Left Shift");
  CHECK(gp7::KeyName(0) == "None");
  bool ok = false;
  CHECK(gp7::KeyFromName("z", &ok) == SDL_SCANCODE_Z && ok);
  CHECK(gp7::KeyFromName("Left Shift", &ok) == SDL_SCANCODE_LSHIFT && ok);
  CHECK(gp7::KeyFromName("return", &ok) == SDL_SCANCODE_RETURN && ok);
  CHECK(gp7::KeyFromName("None", &ok) == 0 && ok);
  CHECK(gp7::KeyFromName("", &ok) == 0 && ok);
  CHECK(gp7::KeyFromName("not a key", &ok) == 0 && !ok);
  for (int code = 1; code < SDL_SCANCODE_COUNT; ++code) {
    const std::string name = gp7::KeyName(code);
    if (name == "None")
      continue;
    bool round = false;
    // Every named scancode comes back as itself (a few share a name; those just must map to a named one).
    const int back = gp7::KeyFromName(name, &round);
    CHECK(round);
    CHECK(gp7::KeyName(back) == name);
  }

  CHECK(gp7::GamepadInputName(Btn(SDL_GAMEPAD_BUTTON_SOUTH)) == "South");
  CHECK(gp7::GamepadInputName(Ax(SDL_GAMEPAD_AXIS_LEFTX, -1)) == "LeftX-");
  CHECK(gp7::GamepadInputName(Ax(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 1)) == "RightTrigger");
  CHECK(gp7::GamepadInputName(GamepadInput{}) == "None");
  bool ok2 = false;
  CHECK(gp7::GamepadInputFromName("south", &ok2) == Btn(SDL_GAMEPAD_BUTTON_SOUTH) && ok2);
  CHECK(gp7::GamepadInputFromName("LeftShoulder", &ok2) == Btn(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) && ok2);
  CHECK(gp7::GamepadInputFromName("RightY+", &ok2) == Ax(SDL_GAMEPAD_AXIS_RIGHTY, 1) && ok2);
  CHECK(gp7::GamepadInputFromName("LeftTrigger", &ok2) == Ax(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 1) && ok2);
  CHECK(gp7::GamepadInputFromName("none", &ok2).IsNone() && ok2);
  CHECK(gp7::GamepadInputFromName("LeftTrigger-", &ok2).IsNone() && !ok2);
  CHECK(gp7::GamepadInputFromName("banana", &ok2).IsNone() && !ok2);
  // Every button and direction the table knows round-trips.
  for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; ++b) {
    const GamepadInput in = Btn(static_cast<SDL_GamepadButton>(b));
    const std::string name = gp7::GamepadInputName(in);
    if (name == "None")
      continue;
    CHECK(gp7::GamepadInputFromName(name, &ok2) == in && ok2);
  }
  CHECK(gp7::GamepadInputDisplayName(Ax(SDL_GAMEPAD_AXIS_LEFTY, -1)) == "Left Stick Up");
  CHECK(gp7::GamepadInputDisplayName(Ax(SDL_GAMEPAD_AXIS_RIGHTX, 1)) == "Right Stick Right");
  CHECK(gp7::GamepadInputDisplayName(GamepadInput{}) == "Not set");
}

void TestDefaults() {
  const ControlBindings b = gp7::DefaultControlBindings();
  const auto key = [&](PadAction a, int slot) { return b.keys[static_cast<std::size_t>(a)][static_cast<std::size_t>(slot)]; };
  CHECK(key(PadAction::A, 0) == SDL_SCANCODE_Z);
  CHECK(key(PadAction::B, 0) == SDL_SCANCODE_X);
  CHECK(key(PadAction::X, 0) == SDL_SCANCODE_C);
  CHECK(key(PadAction::Y, 0) == SDL_SCANCODE_V);
  CHECK(key(PadAction::Start, 0) == SDL_SCANCODE_RETURN);
  CHECK(key(PadAction::Z, 0) == SDL_SCANCODE_LSHIFT);
  CHECK(key(PadAction::L, 0) == SDL_SCANCODE_Q);
  CHECK(key(PadAction::R, 0) == SDL_SCANCODE_E);
  CHECK(key(PadAction::StickUp, 0) == SDL_SCANCODE_W && key(PadAction::StickUp, 1) == SDL_SCANCODE_UP);
  CHECK(key(PadAction::StickLeft, 0) == SDL_SCANCODE_A && key(PadAction::StickLeft, 1) == SDL_SCANCODE_LEFT);
  CHECK(key(PadAction::CUp, 0) == SDL_SCANCODE_I && key(PadAction::CRight, 0) == SDL_SCANCODE_L);
  CHECK(key(PadAction::DUp, 0) == SDL_SCANCODE_T && key(PadAction::DRight, 0) == SDL_SCANCODE_H);
  CHECK(key(PadAction::Mic, 0) == SDL_SCANCODE_M && key(PadAction::Mic, 1) == 0);
  CHECK(b.pad[static_cast<std::size_t>(PadAction::A)][0] == Btn(SDL_GAMEPAD_BUTTON_SOUTH));
  CHECK(b.pad[static_cast<std::size_t>(PadAction::Z)][0] == Btn(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER));
  CHECK(b.pad[static_cast<std::size_t>(PadAction::L)][0] == Ax(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 1));
  CHECK(b.pad[static_cast<std::size_t>(PadAction::Mic)][0] == Btn(SDL_GAMEPAD_BUTTON_BACK));
  CHECK(b.pad[static_cast<std::size_t>(PadAction::Mic)][1] == Btn(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER));
  CHECK(b.stick_deadzone == 4000);
}

void TestKeyboardLookup() {
  const ControlBindings b = gp7::DefaultControlBindings();
  using gp7::PadFromKeyboard;
  GCPadStatus idle = PadFromKeyboard(b, Keys{}.down);
  CHECK(idle.button == 0 && idle.stickX == 128 && idle.stickY == 128 && idle.substickX == 128 && idle.substickY == 128);

  GCPadStatus s = PadFromKeyboard(b, Keys{}.Press(SDL_SCANCODE_Z).Press(SDL_SCANCODE_LSHIFT).Press(SDL_SCANCODE_RETURN).down);
  CHECK((s.button & PAD_BUTTON_A) && (s.button & PAD_TRIGGER_Z) && (s.button & PAD_BUTTON_START));
  CHECK(s.analogA == 0xFF && s.analogB == 0);

  // W and the Up arrow both push the stick up; both together do not double it.
  s = PadFromKeyboard(b, Keys{}.Press(SDL_SCANCODE_W).down);
  CHECK(s.stickY == 228 && s.stickX == 128);
  s = PadFromKeyboard(b, Keys{}.Press(SDL_SCANCODE_UP).Press(SDL_SCANCODE_W).down);
  CHECK(s.stickY == 228);
  s = PadFromKeyboard(b, Keys{}.Press(SDL_SCANCODE_LEFT).down);
  CHECK(s.stickX == 28);
  s = PadFromKeyboard(b, Keys{}.Press(SDL_SCANCODE_A).Press(SDL_SCANCODE_D).down);
  CHECK(s.stickX == 128);  // opposite directions cancel
  s = PadFromKeyboard(b, Keys{}.Press(SDL_SCANCODE_J).Press(SDL_SCANCODE_I).down);
  CHECK(s.substickX == 28 && s.substickY == 228);
  s = PadFromKeyboard(b, Keys{}.Press(SDL_SCANCODE_Q).Press(SDL_SCANCODE_E).down);
  CHECK((s.button & PAD_TRIGGER_L) && (s.button & PAD_TRIGGER_R) && s.triggerLeft == 255 && s.triggerRight == 255);
  s = PadFromKeyboard(b, Keys{}.Press(SDL_SCANCODE_T).Press(SDL_SCANCODE_G).Press(SDL_SCANCODE_F).Press(SDL_SCANCODE_H).down);
  CHECK((s.button & (PAD_BUTTON_UP | PAD_BUTTON_DOWN | PAD_BUTTON_LEFT | PAD_BUTTON_RIGHT)) ==
        (PAD_BUTTON_UP | PAD_BUTTON_DOWN | PAD_BUTTON_LEFT | PAD_BUTTON_RIGHT));
  CHECK(gp7::KeyboardMicPressed(b, Keys{}.Press(SDL_SCANCODE_M).down));
  CHECK(!gp7::KeyboardMicPressed(b, Keys{}.Press(SDL_SCANCODE_N).down));

  // A remap moves the action: A is now on K, Z does nothing.
  ControlBindings r = b;
  gp7::AssignKey(r, PadAction::A, 0, SDL_SCANCODE_K);
  CHECK(PadFromKeyboard(r, Keys{}.Press(SDL_SCANCODE_K).down).button & PAD_BUTTON_A);
  CHECK(!(PadFromKeyboard(r, Keys{}.Press(SDL_SCANCODE_Z).down).button & PAD_BUTTON_A));
  // K was the C-stick down key: it is taken from there.
  CHECK(r.keys[static_cast<std::size_t>(PadAction::CDown)][0] == 0);
  CHECK(PadFromKeyboard(r, Keys{}.Press(SDL_SCANCODE_K).down).substickY == 128);
  // Clearing the secondary leaves the primary.
  gp7::AssignKey(r, PadAction::StickUp, 1, 0);
  CHECK(r.keys[static_cast<std::size_t>(PadAction::StickUp)][1] == 0);
  CHECK(PadFromKeyboard(r, Keys{}.Press(SDL_SCANCODE_W).down).stickY == 228);
  CHECK(PadFromKeyboard(r, Keys{}.Press(SDL_SCANCODE_UP).down).stickY == 128);
}

GamepadState Pad() { return GamepadState{}; }

void TestGamepadLookup() {
  const ControlBindings b = gp7::DefaultControlBindings();
  using gp7::PadFromGamepad;
  GCPadStatus idle = PadFromGamepad(b, Pad());
  CHECK(idle.button == 0 && idle.stickX == 128 && idle.stickY == 128 && idle.triggerLeft == 0);

  GamepadState st = Pad();
  st.buttons[SDL_GAMEPAD_BUTTON_SOUTH] = true;
  st.buttons[SDL_GAMEPAD_BUTTON_NORTH] = true;
  st.buttons[SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER] = true;
  st.buttons[SDL_GAMEPAD_BUTTON_START] = true;
  st.buttons[SDL_GAMEPAD_BUTTON_DPAD_LEFT] = true;
  GCPadStatus s = PadFromGamepad(b, st);
  CHECK((s.button & PAD_BUTTON_A) && (s.button & PAD_BUTTON_Y) && (s.button & PAD_TRIGGER_Z) &&
        (s.button & PAD_BUTTON_START) && (s.button & PAD_BUTTON_LEFT));
  CHECK(!(s.button & PAD_BUTTON_B) && s.analogA == 0xFF);

  // The sticks: the same numbers the old code gave (128 + v * 127 / 32767, dead zone 4000).
  st = Pad();
  st.axes[SDL_GAMEPAD_AXIS_LEFTX] = 32767;
  st.axes[SDL_GAMEPAD_AXIS_LEFTY] = -32768;  // up
  s = PadFromGamepad(b, st);
  CHECK(s.stickX == 255 && s.stickY == 255);
  st.axes[SDL_GAMEPAD_AXIS_LEFTX] = -16384;
  st.axes[SDL_GAMEPAD_AXIS_LEFTY] = 16384;  // down
  s = PadFromGamepad(b, st);
  CHECK(s.stickX == 128 + (-16384 * 127 / 32767) && s.stickY == 128 + (-16384 * 127 / 32767));
  st.axes[SDL_GAMEPAD_AXIS_LEFTX] = 3999;
  st.axes[SDL_GAMEPAD_AXIS_LEFTY] = -3999;
  s = PadFromGamepad(b, st);
  CHECK(s.stickX == 128 && s.stickY == 128);  // inside the dead zone
  st.axes[SDL_GAMEPAD_AXIS_LEFTX] = 4000;
  s = PadFromGamepad(b, st);
  CHECK(s.stickX == 128 + (4000 * 127 / 32767));
  st = Pad();
  st.axes[SDL_GAMEPAD_AXIS_RIGHTX] = -20000;
  st.axes[SDL_GAMEPAD_AXIS_RIGHTY] = -20000;
  s = PadFromGamepad(b, st);
  CHECK(s.substickX == 128 + (-20000 * 127 / 32767) && s.substickY == 128 + (20000 * 127 / 32767));

  // Triggers: analog value, and the digital L / R above 230.
  st = Pad();
  st.axes[SDL_GAMEPAD_AXIS_LEFT_TRIGGER] = 16000;
  s = PadFromGamepad(b, st);
  CHECK(s.triggerLeft == 16000 * 255 / 32767 && !(s.button & PAD_TRIGGER_L));
  st.axes[SDL_GAMEPAD_AXIS_RIGHT_TRIGGER] = 32767;
  s = PadFromGamepad(b, st);
  CHECK(s.triggerRight == 255 && (s.button & PAD_TRIGGER_R));

  // Mic: Back or the left bumper.
  st = Pad();
  CHECK(!gp7::GamepadMicPressed(b, st));
  st.buttons[SDL_GAMEPAD_BUTTON_BACK] = true;
  CHECK(gp7::GamepadMicPressed(b, st));
  st = Pad();
  st.buttons[SDL_GAMEPAD_BUTTON_LEFT_SHOULDER] = true;
  CHECK(gp7::GamepadMicPressed(b, st));

  // Remaps: A on the east button; the left stick up on a button (digital, 100 out); R on a button.
  ControlBindings r = b;
  gp7::AssignGamepad(r, PadAction::A, 0, Btn(SDL_GAMEPAD_BUTTON_EAST));
  gp7::AssignGamepad(r, PadAction::StickUp, 1, Btn(SDL_GAMEPAD_BUTTON_MISC1));
  gp7::AssignGamepad(r, PadAction::R, 0, Btn(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER));
  CHECK(r.pad[static_cast<std::size_t>(PadAction::B)][0].IsNone());  // east was B's: taken away
  CHECK(r.pad[static_cast<std::size_t>(PadAction::Mic)][1].IsNone());  // left bumper was mic's secondary
  st = Pad();
  st.buttons[SDL_GAMEPAD_BUTTON_EAST] = true;
  st.buttons[SDL_GAMEPAD_BUTTON_MISC1] = true;
  st.buttons[SDL_GAMEPAD_BUTTON_LEFT_SHOULDER] = true;
  s = PadFromGamepad(r, st);
  CHECK((s.button & PAD_BUTTON_A) && !(s.button & PAD_BUTTON_B));
  CHECK(s.stickY == 228);
  CHECK(s.triggerRight == 255 && (s.button & PAD_TRIGGER_R));

  // A wider dead zone.
  r = b;
  r.stick_deadzone = 10000;
  st = Pad();
  st.axes[SDL_GAMEPAD_AXIS_LEFTX] = 9999;
  CHECK(PadFromGamepad(r, st).stickX == 128);
  st.axes[SDL_GAMEPAD_AXIS_LEFTX] = 10000;
  CHECK(PadFromGamepad(r, st).stickX == 128 + 10000 * 127 / 32767);
}

void TestIni() {
  namespace fs = std::filesystem;
  const ControlBindings def = gp7::DefaultControlBindings();

  // Serialise -> parse is the identity, for the defaults and for edits.
  ControlBindings edited = def;
  gp7::AssignKey(edited, PadAction::A, 0, SDL_SCANCODE_SPACE);
  gp7::AssignKey(edited, PadAction::StickUp, 1, 0);
  gp7::AssignGamepad(edited, PadAction::Z, 0, Ax(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 1));
  gp7::AssignGamepad(edited, PadAction::CUp, 0, Btn(SDL_GAMEPAD_BUTTON_NORTH));
  edited.stick_deadzone = 7000;
  for (const ControlBindings &original : {def, edited}) {
    std::string text = "[Controls]\n";
    for (const gp7::IniUpdate &u : gp7::ControlsToIniUpdates(original)) {
      CHECK(u.section == "Controls");
      text += u.key + "=" + u.value + "\n";
    }
    ControlBindings parsed = gp7::DefaultControlBindings();
    // Parse over something different to prove every key is read.
    for (auto &slots : parsed.keys)
      slots = {SDL_SCANCODE_F1, SDL_SCANCODE_F2};
    for (auto &slots : parsed.pad)
      slots = {Btn(SDL_GAMEPAD_BUTTON_GUIDE), Btn(SDL_GAMEPAD_BUTTON_GUIDE)};
    gp7::ParseControlsFromText(text, parsed);
    CHECK(parsed == original);
  }

  // The documented key names.
  bool found_kb_a = false, found_pad_a = false, found_kb_up2 = false;
  for (const gp7::IniUpdate &u : gp7::ControlsToIniUpdates(def)) {
    if (u.key == "kb_a" && u.value == "Z") found_kb_a = true;
    if (u.key == "pad_a" && u.value == "South") found_pad_a = true;
    if (u.key == "kb_stick_up2" && u.value == "Up") found_kb_up2 = true;
  }
  CHECK(found_kb_a && found_pad_a && found_kb_up2);

  // Missing and invalid keys keep the defaults; other sections' keys are ignored.
  ControlBindings p = def;
  gp7::ParseControlsFromText(
      "[Video]\nkb_a=Q\n[Controls]\n# a comment\nkb_b=Space\nkb_x=not a key\npad_y=banana\n"
      "pad_start=Back\nkb_nonsense=Z\nstick_deadzone=99999\nkb_stick_down2=None\n",
      p);
  CHECK(p.keys[static_cast<std::size_t>(PadAction::A)][0] == SDL_SCANCODE_Z);  // [Video] ignored
  CHECK(p.keys[static_cast<std::size_t>(PadAction::B)][0] == SDL_SCANCODE_SPACE);
  CHECK(p.keys[static_cast<std::size_t>(PadAction::X)][0] == SDL_SCANCODE_C);  // invalid: default
  CHECK(p.pad[static_cast<std::size_t>(PadAction::Y)][0] == Btn(SDL_GAMEPAD_BUTTON_NORTH));
  CHECK(p.pad[static_cast<std::size_t>(PadAction::Start)][0] == Btn(SDL_GAMEPAD_BUTTON_BACK));
  CHECK(p.stick_deadzone == gp7::kMaxStickDeadzone);  // clamped
  CHECK(p.keys[static_cast<std::size_t>(PadAction::StickDown)][1] == 0);  // explicit None
  CHECK(p.keys[static_cast<std::size_t>(PadAction::StickUp)][1] == SDL_SCANCODE_UP);  // untouched

  // A leading UTF-8 BOM must not hide the [Controls] section.
  ControlBindings bom_parsed = def;
  gp7::ParseControlsFromText("\xEF\xBB\xBF[Controls]\nkb_a=Space\n", bom_parsed);
  CHECK(bom_parsed.keys[static_cast<std::size_t>(PadAction::A)][0] == SDL_SCANCODE_SPACE);

  // An empty file is the defaults.
  ControlBindings q = def;
  gp7::ParseControlsFromText("", q);
  CHECK(q == def);

  // Save and load through config.ini, keeping the rest of the file.
  const fs::path dir = fs::temp_directory_path() / "gp7_controls_test";
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir, ec);
  {
    std::ofstream out(dir / "config.ini");
    out << "[Video]\nresolution=1280x720\n\n[Netplay]\nnickname=Test\nport=2626\n";
  }
  CHECK(gp7::LoadControlsFromUserDir(dir) == def);
  std::string err;
  CHECK(gp7::SaveControlsToUserDir(dir, edited, &err));
  CHECK(gp7::LoadControlsFromUserDir(dir) == edited);
  std::ifstream in(dir / "config.ini");
  const std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  CHECK(raw.find("[Video]\nresolution=1280x720") != std::string::npos);
  CHECK(raw.find("nickname=Test") != std::string::npos);
  CHECK(raw.find("[Controls]") != std::string::npos);
  CHECK(raw.find("kb_a=Space") != std::string::npos);
  CHECK(raw.find("pad_z=RightTrigger") != std::string::npos);
  // The settings loader and the controls don't disturb each other.
  CHECK(gp7::LoadSettingsFromUserDir(dir).resolution == "1280x720");
  CHECK(gp7::LoadControlsFromUserDir(dir / "missing") == def);

  // Reset restores one device only.
  ControlBindings m = edited;
  gp7::ResetKeyboardBindings(m);
  CHECK(m.keys == def.keys && m.pad == edited.pad);
  m = edited;
  gp7::ResetGamepadBindings(m);
  CHECK(m.pad == def.pad && m.keys == edited.keys && m.stick_deadzone == 4000);
  fs::remove_all(dir, ec);
}

void TestReservedKeys() {
  for (int sc = SDL_SCANCODE_F1; sc <= SDL_SCANCODE_F8; ++sc)
    CHECK(gp7::IsReservedKey(sc));
  CHECK(gp7::IsReservedKey(SDL_SCANCODE_F10));
  CHECK(gp7::IsReservedKey(SDL_SCANCODE_F11));
  CHECK(gp7::IsReservedKey(SDL_SCANCODE_F12));
  CHECK(gp7::IsReservedKey(SDL_SCANCODE_ESCAPE));
  CHECK(gp7::IsReservedKey(SDL_SCANCODE_DELETE));
  CHECK(!gp7::IsReservedKey(SDL_SCANCODE_RETURN));
  CHECK(!gp7::IsReservedKey(SDL_SCANCODE_Z));
}

}  // namespace

int main() {
  TestNames();
  TestDefaults();
  TestKeyboardLookup();
  TestGamepadLookup();
  TestIni();
  TestReservedKeys();
  if (g_failures == 0) {
    std::printf("PASS: controls_config_test\n");
    return 0;
  }
  std::fprintf(stderr, "FAILED: %d check(s)\n", g_failures);
  return 1;
}
