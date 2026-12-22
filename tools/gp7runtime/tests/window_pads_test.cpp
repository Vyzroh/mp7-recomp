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
  std::printf(s_failed ? "%d checks failed\n" : "PASS\n", s_failed);
  return s_failed != 0;
}
