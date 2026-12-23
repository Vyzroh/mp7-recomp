#include "window_sdl.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <utility>

namespace gp7 {
namespace {

class SdlWindow final : public Window {
public:
  ~SdlWindow() override {
    if (m_watch_installed)
      SDL_RemoveEventWatch(WindowActivityWatch, this);
    for (SDL_Gamepad *pad : m_pads) {
      if (!pad)
        continue;
      SDL_RumbleGamepad(pad, 0, 0, 0);
      SDL_CloseGamepad(pad);
    }
#if defined(__APPLE__)
    if (m_metal_view)
      SDL_Metal_DestroyView(m_metal_view);
#endif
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
#if !defined(__APPLE__)
    const SDL_PropertiesID props = SDL_GetWindowProperties(m_window);
#endif
#if defined(_WIN32)
    m_kind = "win32";
    m_handle = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
#elif defined(__APPLE__)
    m_kind = "cocoa";
    // The renderer draws to a CAMetalLayer. SDL makes it here, on the main thread, and keeps
    // its size in step with the window.
    m_metal_view = SDL_Metal_CreateView(m_window);
    m_handle = m_metal_view ? SDL_Metal_GetLayer(m_metal_view) : nullptr;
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
    m_window_id = SDL_GetWindowID(m_window);
    m_watch_installed = SDL_AddEventWatch(WindowActivityWatch, this);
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
        } else if (!event.key.repeat && event.key.scancode == SDL_SCANCODE_ESCAPE) {
          m_escape = true;
        } else if (!event.key.repeat && event.key.scancode >= SDL_SCANCODE_F1 &&
                   event.key.scancode <= SDL_SCANCODE_F8) {
          m_state_slot.slot = static_cast<int>(event.key.scancode - SDL_SCANCODE_F1) + 1;
          m_state_slot.save = (event.key.mod & SDL_KMOD_SHIFT) != 0;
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
        // The first free port; a pad that comes back gets its old port if only it was gone.
        if (const auto free = std::find(m_pads.begin(), m_pads.end(), nullptr); free != m_pads.end()) {
          *free = SDL_OpenGamepad(event.gdevice.which);
          if (*free) {
            const int port = static_cast<int>(free - m_pads.begin()) + 1;
            const char *name = SDL_GetGamepadName(*free);
            std::printf("[input] controller connected: port %d, %s\n", port,
                        (name && *name) ? name : "unknown");
          }
        }
        break;
      case SDL_EVENT_GAMEPAD_REMOVED:
        // The other pads keep their ports, so nobody ends up playing another player.
        for (std::size_t i = 0; i < m_pads.size(); ++i) {
          SDL_Gamepad *&pad = m_pads[i];
          if (!pad || SDL_GetGamepadID(pad) != event.gdevice.which)
            continue;
          const char *name = SDL_GetGamepadName(pad);
          std::printf("[input] controller disconnected: port %d, %s\n", static_cast<int>(i + 1),
                      (name && *name) ? name : "unknown");
          SDL_CloseGamepad(pad);
          pad = nullptr;
        }
        break;
      default:
        break;
      }
    }
    return m_open;
  }

  void Rumble(int port, bool on) override {
    if (port < 0 || port >= static_cast<int>(m_pads.size()) || !m_pads[port])
      return;
    if (on && !(SDL_GetWindowFlags(m_window) & SDL_WINDOW_INPUT_FOCUS))
      on = false;  // as with input: nothing while another window has focus
    // A long duration, renewed while the game keeps the motor on; off stops it.
    SDL_RumbleGamepad(m_pads[port], on ? 0xFFFF : 0, on ? 0xFFFF : 0, on ? 2000 : 0);
  }

  bool MicButton() override {
    for (SDL_Gamepad *pad : m_pads)
      if (pad && GamepadMicPressed(m_controls, ReadGamepad(pad)))
        return true;
    return (SDL_GetWindowFlags(m_window) & SDL_WINDOW_INPUT_FOCUS) &&
           KeyboardMicPressed(m_controls, SDL_GetKeyboardState(nullptr));
  }

  void SetTitle(const std::string &title) override { SDL_SetWindowTitle(m_window, title.c_str()); }
  bool TakeScreenshotRequest() override { return std::exchange(m_screenshot, false); }
  bool TakeOverlayToggle() override { return std::exchange(m_overlay_toggle, false); }
  bool TakeResized() override { return std::exchange(m_resized, false); }
  bool TakeEscapePressed() override { return std::exchange(m_escape, false); }
  bool IsMinimized() const override {
    return m_window && (SDL_GetWindowFlags(m_window) & SDL_WINDOW_MINIMIZED) != 0;
  }
  bool IsWatchdogSuppressed() const override {
    if (IsMinimized())
      return true;
    const std::uint64_t last = m_last_window_activity_ms.load(std::memory_order_relaxed);
    if (last == 0)
      return false;
    const std::uint64_t now = SDL_GetTicks();
    return now >= last && (now - last) < 2000;
  }
  void ShowErrorMessage(const std::string &title, const std::string &message) override {
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title.c_str(), message.c_str(), m_window);
  }
  StateSlotRequest TakeStateSlotRequest() override {
    return std::exchange(m_state_slot, StateSlotRequest{});
  }

  GCPadStatus Pad(int port) override {
    GCPadStatus status{};
    if (port >= 0 && port < static_cast<int>(m_pads.size()) && m_pads[port])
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
      if (pad)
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

  static bool SDLCALL WindowActivityWatch(void *userdata, SDL_Event *event) {
    auto *self = static_cast<SdlWindow *>(userdata);
    if (!event)
      return true;
    switch (event->type) {
    case SDL_EVENT_WINDOW_MOVED:
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_EXPOSED:
      if (self->m_window_id == 0 || event->window.windowID == self->m_window_id)
        self->m_last_window_activity_ms.store(SDL_GetTicks(), std::memory_order_relaxed);
      break;
    default:
      break;
    }
    return true;
  }

  SDL_Window *m_window = nullptr;
  SDL_WindowID m_window_id = 0;
  bool m_watch_installed = false;
  std::atomic<std::uint64_t> m_last_window_activity_ms{0};
  void *m_handle = nullptr;
#if defined(__APPLE__)
  SDL_MetalView m_metal_view = nullptr;
#endif
  void *m_display = nullptr;
  std::string m_kind;
  bool m_open = true;
  bool m_screenshot = false;
  bool m_overlay_toggle = false;
  bool m_resized = false;
  bool m_escape = false;
  StateSlotRequest m_state_slot{};
  std::array<SDL_Gamepad *, 4> m_pads{};  // by GameCube port; null: no pad there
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
