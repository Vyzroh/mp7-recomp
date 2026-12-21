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

  bool Start(const std::string &title, int width, int height, bool fullscreen,
             const ControlBindings &controls) {
    m_controls = controls;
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
      if (GamepadMicPressed(m_controls, ReadGamepad(pad)))
        return true;
    return (SDL_GetWindowFlags(m_window) & SDL_WINDOW_INPUT_FOCUS) &&
           KeyboardMicPressed(m_controls, SDL_GetKeyboardState(nullptr));
  }

  void SetTitle(const std::string &title) override { SDL_SetWindowTitle(m_window, title.c_str()); }
  bool TakeScreenshotRequest() override { return std::exchange(m_screenshot, false); }
  bool TakeOverlayToggle() override { return std::exchange(m_overlay_toggle, false); }
  bool TakeResized() override { return std::exchange(m_resized, false); }

  GCPadStatus Pad(int port) override {
    GCPadStatus status{};
    if (port < static_cast<int>(m_pads.size()))
      return PadFromGamepad(m_controls, ReadGamepad(m_pads[port]));
    if (port == 0) {
      if (!(SDL_GetWindowFlags(m_window) & SDL_WINDOW_INPUT_FOCUS))
        return status;
      return PadFromKeyboard(m_controls, SDL_GetKeyboardState(nullptr));
    }
    status.isConnected = false;
    return status;
  }

private:
  void StopRumble() {
    for (SDL_Gamepad *pad : m_pads)
      SDL_RumbleGamepad(pad, 0, 0, 0);
  }

  static GamepadState ReadGamepad(SDL_Gamepad *pad) {
    GamepadState state;
    for (int i = 0; i < GamepadState::kButtons && i < SDL_GAMEPAD_BUTTON_COUNT; ++i)
      state.buttons[static_cast<std::size_t>(i)] = SDL_GetGamepadButton(pad, static_cast<SDL_GamepadButton>(i));
    for (int i = 0; i < GamepadState::kAxes && i < SDL_GAMEPAD_AXIS_COUNT; ++i)
      state.axes[static_cast<std::size_t>(i)] = SDL_GetGamepadAxis(pad, static_cast<SDL_GamepadAxis>(i));
    return state;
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
  ControlBindings m_controls;
};

} // namespace

std::unique_ptr<Window> Window::Open(const std::string &title, int width, int height,
                                       bool fullscreen, const ControlBindings &controls) {
  auto window = std::make_unique<SdlWindow>();
  if (!window->Start(title, width, height, fullscreen, controls))
    return nullptr;
  return window;
}

} // namespace gp7
