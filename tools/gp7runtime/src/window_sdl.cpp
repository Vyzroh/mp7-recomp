#include "window_sdl.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <utility>
#include <vector>

namespace gp7 {
namespace {

// -32768..32767 to the GameCube's 0..255 around 128, with a small dead zone.
u8 Stick(Sint16 value) {
  const int v = std::abs(value) < 4000 ? 0 : value;
  return static_cast<u8>(std::clamp(128 + v * 127 / 32767, 0, 255));
}
u8 Trigger(Sint16 value) { return static_cast<u8>(std::clamp(value * 255 / 32767, 0, 255)); }

class SdlWindow final : public Window {
public:
  ~SdlWindow() override {
    for (SDL_Gamepad *pad : m_pads) {
      SDL_RumbleGamepad(pad, 0, 0, 0);
      SDL_CloseGamepad(pad);
    }
    if (m_window)
      SDL_DestroyWindow(m_window);
    SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
  }

  bool Start(const std::string &title, int width, int height, bool fullscreen) {
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
      std::fprintf(stderr, "[window] SDL: %s\n", SDL_GetError());
      return false;
    }
    m_window = SDL_CreateWindow(title.c_str(), width, height,
                              SDL_WINDOW_RESIZABLE | (fullscreen ? SDL_WINDOW_FULLSCREEN : 0));
    if (!m_window) {
      std::fprintf(stderr, "[window] %s\n", SDL_GetError());
      return false;
    }
    const SDL_PropertiesID props = SDL_GetWindowProperties(m_window);
#if defined(_WIN32)
    m_kind = "win32";
    m_handle = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
#elif defined(__APPLE__)
    m_kind = "cocoa";
    m_handle = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
#else
    if (void *surface = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr)) {
      m_kind = "wayland";
      m_handle = surface;
      m_display = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr);
    } else {
      m_kind = "x11";
      m_handle = reinterpret_cast<void *>(static_cast<std::uintptr_t>(
          SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0)));
      m_display = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
    }
#endif
    if (!m_handle) {
      std::fprintf(stderr, "[window] no native handle for the renderer\n");
      return false;
    }
    return true;
  }

  void *NativeHandle() override { return m_handle; }
  void *DisplayConnection() override { return m_display; }
  std::string Kind() override { return m_kind; }

  bool Pump() override {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
      switch (event.type) {
      case SDL_EVENT_QUIT:
      case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        m_open = false;
        break;
      case SDL_EVENT_KEY_DOWN:
        if (!event.key.repeat && event.key.scancode == SDL_SCANCODE_F11) {
          SDL_SetWindowFullscreen(m_window, !(SDL_GetWindowFlags(m_window) & SDL_WINDOW_FULLSCREEN));
          m_resized = true;
        } else if (!event.key.repeat && event.key.scancode == SDL_SCANCODE_F12) {
          m_screenshot = true;
        } else if (!event.key.repeat && event.key.scancode == SDL_SCANCODE_F10) {
          m_overlay_toggle = true;
        }
        break;
      case SDL_EVENT_WINDOW_FOCUS_LOST:
        StopRumble();
        break;
      case SDL_EVENT_WINDOW_RESIZED:
      case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
      case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
      case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
        m_resized = true;
        break;
      case SDL_EVENT_GAMEPAD_ADDED:
        if (m_pads.size() < 4)
          if (SDL_Gamepad *pad = SDL_OpenGamepad(event.gdevice.which))
            m_pads.push_back(pad);
        break;
      case SDL_EVENT_GAMEPAD_REMOVED:
        m_pads.erase(std::remove_if(m_pads.begin(), m_pads.end(),
                                    [&](SDL_Gamepad *pad) {
                                      if (SDL_GetGamepadID(pad) != event.gdevice.which)
                                        return false;
                                      SDL_RumbleGamepad(pad, 0, 0, 0);
                                      SDL_CloseGamepad(pad);
                                      return true;
                                    }),
                     m_pads.end());
        break;
      default:
        break;
      }
    }
    return m_open;
  }

  void Rumble(int port, bool on) override {
    if (port < 0 || port >= static_cast<int>(m_pads.size()))
      return;
    if (on && !(SDL_GetWindowFlags(m_window) & SDL_WINDOW_INPUT_FOCUS))
      on = false;  // as with input: nothing while another window has focus
    // A long duration, renewed while the game keeps the motor on; off stops it.
    SDL_RumbleGamepad(m_pads[port], on ? 0xFFFF : 0, on ? 0xFFFF : 0, on ? 2000 : 0);
  }

  bool MicButton() override {
    for (SDL_Gamepad *pad : m_pads)
      if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_BACK) ||
          SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER))
        return true;
    return (SDL_GetWindowFlags(m_window) & SDL_WINDOW_INPUT_FOCUS) &&
           SDL_GetKeyboardState(nullptr)[SDL_SCANCODE_M];
  }

  void SetTitle(const std::string &title) override { SDL_SetWindowTitle(m_window, title.c_str()); }
  bool TakeScreenshotRequest() override { return std::exchange(m_screenshot, false); }
  bool TakeOverlayToggle() override { return std::exchange(m_overlay_toggle, false); }
  bool TakeResized() override { return std::exchange(m_resized, false); }

  GCPadStatus Pad(int port) override {
    GCPadStatus status{};
    if (port < static_cast<int>(m_pads.size()))
      return FromGamepad(m_pads[port]);
    if (port == 0)
      return FromKeyboard();
    status.isConnected = false;
    return status;
  }

private:
  void StopRumble() {
    for (SDL_Gamepad *pad : m_pads)
      SDL_RumbleGamepad(pad, 0, 0, 0);
  }

  static GCPadStatus FromGamepad(SDL_Gamepad *pad) {
    GCPadStatus s{};
    const auto down = [pad](SDL_GamepadButton button) { return SDL_GetGamepadButton(pad, button); };
    // The runner's layout (its GCPadNew.ini: Dolphin's SDL "Button A".."Button Y"
    // are the Xbox names): A south, B east, X west, Y north.
    if (down(SDL_GAMEPAD_BUTTON_SOUTH)) s.button |= PAD_BUTTON_A;
    if (down(SDL_GAMEPAD_BUTTON_EAST)) s.button |= PAD_BUTTON_B;
    if (down(SDL_GAMEPAD_BUTTON_WEST)) s.button |= PAD_BUTTON_X;
    if (down(SDL_GAMEPAD_BUTTON_NORTH)) s.button |= PAD_BUTTON_Y;
    if (down(SDL_GAMEPAD_BUTTON_START)) s.button |= PAD_BUTTON_START;
    if (down(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)) s.button |= PAD_TRIGGER_Z;
    if (down(SDL_GAMEPAD_BUTTON_DPAD_UP)) s.button |= PAD_BUTTON_UP;
    if (down(SDL_GAMEPAD_BUTTON_DPAD_DOWN)) s.button |= PAD_BUTTON_DOWN;
    if (down(SDL_GAMEPAD_BUTTON_DPAD_LEFT)) s.button |= PAD_BUTTON_LEFT;
    if (down(SDL_GAMEPAD_BUTTON_DPAD_RIGHT)) s.button |= PAD_BUTTON_RIGHT;
    s.stickX = Stick(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX));
    s.stickY = Stick(static_cast<Sint16>(-std::max<int>(-32767, SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY))));
    s.substickX = Stick(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX));
    s.substickY = Stick(static_cast<Sint16>(-std::max<int>(-32767, SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY))));
    s.triggerLeft = Trigger(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER));
    s.triggerRight = Trigger(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
    if (s.triggerLeft > 230) s.button |= PAD_TRIGGER_L;
    if (s.triggerRight > 230) s.button |= PAD_TRIGGER_R;
    if (s.button & PAD_BUTTON_A) s.analogA = 0xFF;
    if (s.button & PAD_BUTTON_B) s.analogB = 0xFF;
    return s;
  }

  // The runner's keyboard layout (mp7_run.cpp WriteFullPadBindings): Z/X/C/V =
  // A/B/X/Y, Left Shift = Z, Enter = Start, WASD or arrows = stick, IJKL =
  // C-stick, Q/E = L/R, T/F/G/H = D-pad (M, the mic button, is MicButton).
  GCPadStatus FromKeyboard() const {
    GCPadStatus s{};
    if (!(SDL_GetWindowFlags(m_window) & SDL_WINDOW_INPUT_FOCUS))
      return s;
    const bool *keys = SDL_GetKeyboardState(nullptr);
    const auto key = [keys](SDL_Scancode code) { return keys[code]; };
    if (key(SDL_SCANCODE_Z)) s.button |= PAD_BUTTON_A;
    if (key(SDL_SCANCODE_X)) s.button |= PAD_BUTTON_B;
    if (key(SDL_SCANCODE_C)) s.button |= PAD_BUTTON_X;
    if (key(SDL_SCANCODE_V)) s.button |= PAD_BUTTON_Y;
    if (key(SDL_SCANCODE_RETURN)) s.button |= PAD_BUTTON_START;
    if (key(SDL_SCANCODE_LSHIFT)) s.button |= PAD_TRIGGER_Z;
    if (key(SDL_SCANCODE_Q)) { s.button |= PAD_TRIGGER_L; s.triggerLeft = 0xFF; }
    if (key(SDL_SCANCODE_E)) { s.button |= PAD_TRIGGER_R; s.triggerRight = 0xFF; }
    if (key(SDL_SCANCODE_T)) s.button |= PAD_BUTTON_UP;
    if (key(SDL_SCANCODE_G)) s.button |= PAD_BUTTON_DOWN;
    if (key(SDL_SCANCODE_F)) s.button |= PAD_BUTTON_LEFT;
    if (key(SDL_SCANCODE_H)) s.button |= PAD_BUTTON_RIGHT;
    const auto both = [&](SDL_Scancode a, SDL_Scancode b) { return key(a) || key(b); };
    const int x = (both(SDL_SCANCODE_D, SDL_SCANCODE_RIGHT) ? 1 : 0) - (both(SDL_SCANCODE_A, SDL_SCANCODE_LEFT) ? 1 : 0);
    const int y = (both(SDL_SCANCODE_W, SDL_SCANCODE_UP) ? 1 : 0) - (both(SDL_SCANCODE_S, SDL_SCANCODE_DOWN) ? 1 : 0);
    s.stickX = static_cast<u8>(128 + x * 100);
    s.stickY = static_cast<u8>(128 + y * 100);
    const int cx = (key(SDL_SCANCODE_L) ? 1 : 0) - (key(SDL_SCANCODE_J) ? 1 : 0);
    const int cy = (key(SDL_SCANCODE_I) ? 1 : 0) - (key(SDL_SCANCODE_K) ? 1 : 0);
    s.substickX = static_cast<u8>(128 + cx * 100);
    s.substickY = static_cast<u8>(128 + cy * 100);
    if (s.button & PAD_BUTTON_A) s.analogA = 0xFF;
    if (s.button & PAD_BUTTON_B) s.analogB = 0xFF;
    return s;
  }

  SDL_Window *m_window = nullptr;
  void *m_handle = nullptr;
  void *m_display = nullptr;
  std::string m_kind;
  bool m_open = true;
  bool m_screenshot = false;
  bool m_overlay_toggle = false;
  bool m_resized = false;
  std::vector<SDL_Gamepad *> m_pads;
};

} // namespace

std::unique_ptr<Window> Window::Open(const std::string &title, int width, int height,
                                       bool fullscreen) {
  auto window = std::make_unique<SdlWindow>();
  if (!window->Start(title, width, height, fullscreen))
    return nullptr;
  return window;
}

} // namespace gp7
