// The game window's pads, with SDL's virtual controllers in place of real ones: ports,
// disconnects, sticks and buttons, rumble, and the F10/F11/F12 keys.
#include <SDL3/SDL.h>

#include <cstdio>

#include "window_sdl.hpp"

namespace {
int s_failed = 0;
#define CHECK(condition)                                                    \
  do {                                                                      \
    if (!(condition)) {                                                     \
      std::printf("FAILED line %d: %s\n", __LINE__, #condition);            \
      ++s_failed;                                                           \
    }                                                                       \
  } while (0)

struct Motor {
  int low = 0, high = 0;
};

bool SDLCALL OnRumble(void *user, Uint16 low, Uint16 high) {
  *static_cast<Motor *>(user) = {low, high};
  return true;
}

SDL_JoystickID Attach(Motor *motor) {
  SDL_VirtualJoystickDesc desc;
  SDL_INIT_INTERFACE(&desc);
  desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
  desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
  desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
  desc.name = "MP7 test pad";
  desc.userdata = motor;
  desc.Rumble = OnRumble;
  return SDL_AttachVirtualJoystick(&desc);
}

void Press(SDL_JoystickID id, SDL_GamepadButton button, bool down) {
  SDL_Joystick *joystick = SDL_OpenJoystick(id);
  SDL_SetJoystickVirtualButton(joystick, button, down);
  SDL_CloseJoystick(joystick);
}

void Stick(SDL_JoystickID id, SDL_GamepadAxis axis, Sint16 value) {
  SDL_Joystick *joystick = SDL_OpenJoystick(id);
  SDL_SetJoystickVirtualAxis(joystick, axis, value);
  SDL_CloseJoystick(joystick);
}

void PumpAll(gp7::Window &window) {
  for (int i = 0; i < 5; ++i) {
    SDL_UpdateJoysticks();
    window.Pump();
  }
}

void Key(SDL_Scancode code) {
  SDL_Event event{};
  event.type = SDL_EVENT_KEY_DOWN;
  event.key.scancode = code;
  event.key.down = true;
  SDL_PushEvent(&event);
}
} // namespace

int main(int argc, char **) {
  // The window may not get the focus; real pads on this PC are left out.
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
  for (const char *hint : {SDL_HINT_JOYSTICK_HIDAPI, SDL_HINT_XINPUT_ENABLED, SDL_HINT_JOYSTICK_RAWINPUT,
                           SDL_HINT_JOYSTICK_WGI, SDL_HINT_JOYSTICK_DIRECTINPUT, SDL_HINT_JOYSTICK_GAMEINPUT})
    SDL_SetHint(hint, "0");
  auto window = gp7::Window::Open("MP7 pad test", 320, 240, false, gp7::DefaultControlBindings());
  if (!window) {
    std::printf("no window\n");
    return 2;
  }
  PumpAll(*window);
  CHECK(window->Pad(0).isConnected);   // the keyboard
  CHECK(!window->Pad(1).isConnected);

  Motor motors[4];
  SDL_JoystickID ids[4];
  for (int i = 0; i < 3; ++i) {
    ids[i] = Attach(&motors[i]);
    CHECK(ids[i] != 0);
    PumpAll(*window);
  }
  CHECK(window->Pad(0).isConnected && window->Pad(1).isConnected && window->Pad(2).isConnected);
  CHECK(!window->Pad(3).isConnected);

  Press(ids[1], SDL_GAMEPAD_BUTTON_SOUTH, true);
  Stick(ids[2], SDL_GAMEPAD_AXIS_LEFTX, 32767);
  PumpAll(*window);
  CHECK(window->Pad(0).button == 0);
  CHECK(window->Pad(1).button == PAD_BUTTON_A);
  CHECK(window->Pad(2).stickX == 255 && window->Pad(1).stickX == 128);

  // Pad 1 goes away: players 2 and 3 keep their ports.
  SDL_DetachVirtualJoystick(ids[0]);
  PumpAll(*window);
  CHECK(window->Pad(1).button == PAD_BUTTON_A);
  CHECK(window->Pad(2).stickX == 255);
  CHECK(window->Pad(0).button == 0);
  window->Rumble(3, true);  // no pad there
  // Pad 2 as well; then a pad comes back: the first free port.
  SDL_DetachVirtualJoystick(ids[1]);
  PumpAll(*window);
  CHECK(!window->Pad(1).isConnected && window->Pad(2).stickX == 255);
  window->Rumble(1, true);
  ids[0] = Attach(&motors[0]);
  PumpAll(*window);
  Press(ids[0], SDL_GAMEPAD_BUTTON_START, true);
  PumpAll(*window);
  CHECK(window->Pad(0).button == PAD_BUTTON_START);
  CHECK(!window->Pad(1).isConnected);

  // Talk button: Back on any pad.
  CHECK(!window->MicButton());
  Press(ids[2], SDL_GAMEPAD_BUTTON_BACK, true);
  PumpAll(*window);
  CHECK(window->MicButton());

  // Rumble reaches the pad at that port only, and stops. It needs the window focus.
  // Any argument (--raise) takes the focus for a moment.
  if (argc > 1) {
    int count = 0;
    if (SDL_Window **windows = SDL_GetWindows(&count); windows && count)
      SDL_MinimizeWindow(windows[0]), SDL_RestoreWindow(windows[0]), SDL_RaiseWindow(windows[0]);
    SDL_Delay(300);
    PumpAll(*window);
  }
  if (SDL_GetKeyboardFocus()) {
    window->Rumble(2, true);
    CHECK(motors[2].low == 0xFFFF && motors[2].high == 0xFFFF && motors[0].low == 0);
    window->Rumble(2, false);
    CHECK(motors[2].low == 0 && motors[2].high == 0);
    std::printf("rumble checked\n");
  } else {
    window->Rumble(2, true);
    CHECK(motors[2].low == 0);
    std::printf("no focus: only checked that rumble stays off\n");
  }

  CHECK(!window->TakeOverlayToggle() && !window->TakeScreenshotRequest());
  Key(SDL_SCANCODE_F10);
  Key(SDL_SCANCODE_F12);
  PumpAll(*window);
  CHECK(window->TakeOverlayToggle() && !window->TakeOverlayToggle());
  CHECK(window->TakeScreenshotRequest());

  SDL_Event close{};
  close.type = SDL_EVENT_QUIT;
  SDL_PushEvent(&close);
  CHECK(!window->Pump());
  window.reset();

  // 8-controller split mode test (no lobby UI).
  {
    Motor p8_motors[8];
    SDL_JoystickID p8_ids[8];
    for (int i = 0; i < 8; ++i) {
      p8_ids[i] = Attach(&p8_motors[i]);
      CHECK(p8_ids[i] != 0);
    }
    auto w8 = gp7::Window::Open("MP7 8P pad test", 320, 240, false,
                                gp7::DefaultControlBindings(), /*party_mode=*/true,
                                /*party_lobby=*/false);
    if (!w8) {
      std::printf("no 8p window\n");
      return 2;
    }
    PumpAll(*w8);
    for (int port = 0; port < 4; ++port)
      CHECK(w8->Pad(port).isConnected);

    // Team 1 (port 0): left stick X=255, right C-stick X=255, shared face buttons A/B, L/R.
    Stick(p8_ids[0], SDL_GAMEPAD_AXIS_LEFTX, 32767);
    Stick(p8_ids[0], SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 32767);
    Press(p8_ids[0], SDL_GAMEPAD_BUTTON_SOUTH, true);
    Stick(p8_ids[1], SDL_GAMEPAD_AXIS_RIGHTX, 32767);
    Stick(p8_ids[1], SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 32767);
    Press(p8_ids[1], SDL_GAMEPAD_BUTTON_EAST, true);
    PumpAll(*w8);

    const GCPadStatus t1 = w8->Pad(0);
    CHECK(t1.stickX == 255);
    CHECK(t1.substickX == 255);
    CHECK(t1.triggerLeft == 255 && t1.triggerRight == 255);
    CHECK((t1.button & PAD_BUTTON_A) != 0 && (t1.button & PAD_BUTTON_B) != 0);
    CHECK((t1.button & PAD_TRIGGER_L) != 0 && (t1.button & PAD_TRIGGER_R) != 0);
    // MicButton stays disabled in 8-controller mode.
    CHECK(!w8->MicButton());

    // Team 1 Left presses Back -> full-pad ownership for Left.
    Press(p8_ids[0], SDL_GAMEPAD_BUTTON_BACK, true);
    PumpAll(*w8);
    const GCPadStatus t1_full = w8->Pad(0);
    CHECK(t1_full.stickX == 255 && t1_full.substickX == 128);
    CHECK((t1_full.button & PAD_BUTTON_A) != 0 && (t1_full.button & PAD_BUTTON_B) == 0);
    Press(p8_ids[0], SDL_GAMEPAD_BUTTON_BACK, false);

    // F9 restores split controls.
    Key(SDL_SCANCODE_F9);
    PumpAll(*w8);
    const GCPadStatus t1_split = w8->Pad(0);
    CHECK(t1_split.stickX == 255 && t1_split.substickX == 255);
    CHECK((t1_split.button & PAD_BUTTON_B) != 0);

    // Disconnect Team 1 Right: stick stays centered (128), Team 1 stays connected via Left.
    SDL_DetachVirtualJoystick(p8_ids[1]);
    PumpAll(*w8);
    const GCPadStatus t1_half = w8->Pad(0);
    CHECK(t1_half.isConnected);
    CHECK(t1_half.stickX == 255 && t1_half.substickX == 128);

    // Reconnect a new pad and press South -> reclaims the single empty seat.
    p8_ids[1] = Attach(&p8_motors[1]);
    PumpAll(*w8);
    Press(p8_ids[1], SDL_GAMEPAD_BUTTON_SOUTH, true);
    PumpAll(*w8);
    Stick(p8_ids[1], SDL_GAMEPAD_AXIS_RIGHTX, -32767);
    PumpAll(*w8);
    CHECK(w8->Pad(0).substickX < 10);

    for (int i = 0; i < 8; ++i)
      SDL_DetachVirtualJoystick(p8_ids[i]);
    w8.reset();
  }

  std::printf(s_failed ? "%d checks failed\n" : "PASS\n", s_failed);
  return s_failed != 0;
}
