#include "window_sdl.hpp"

#include "party_input.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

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
    for (auto &[id, pad] : m_all_pads) {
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
             const ControlBindings &controls, bool party_mode, bool party_lobby,
             const std::optional<party::Seats> &initial_party_seats) {
    m_controls = controls;
    m_base_title = title;
    m_party_mode = party_mode;
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
      std::fprintf(stderr, "[window] SDL: %s\n", SDL_GetError());
      return false;
    }

    if (m_party_mode) {
      ScanConnectedGamepads();
      if (initial_party_seats.has_value()) {
        for (int seat = 0; seat < party::kSeats; ++seat) {
          const party::Device dev = initial_party_seats->id[static_cast<std::size_t>(seat)];
          if (dev != 0 && FindTrackedPad(static_cast<SDL_JoystickID>(dev)) != nullptr)
            m_party.Assign(seat, dev);
        }
        std::printf("[8p] using %d pre-assigned seat(s) from settings\n", m_party.Count());
      } else {
        AutoAssignPartySeats();
        if (party_lobby) {
          if (!RunPartyLobby())
            return false;
        }
      }
    }

    const std::string effective_title = CurrentTitle();
    m_window = SDL_CreateWindow(effective_title.c_str(), width, height,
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
        } else if (!event.key.repeat && event.key.scancode == SDL_SCANCODE_F9 && m_party_mode) {
          m_party.ResetOwners();
          std::printf("[8p] all teams restored to split controls\n");
          UpdateTitle();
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
        if (m_party_mode) {
          SDL_Gamepad *pad = OpenAndTrackPad(event.gdevice.which);
          if (pad) {
            const char *name = SDL_GetGamepadName(pad);
            std::printf("[8p] controller connected: id=%u, %s\n",
                        static_cast<unsigned>(event.gdevice.which),
                        (name && *name) ? name : "unknown");
          }
        } else {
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
        }
        break;
      case SDL_EVENT_GAMEPAD_REMOVED:
        if (m_party_mode) {
          const SDL_JoystickID id = event.gdevice.which;
          const int prev_seat = m_party.Find(id);
          if (prev_seat >= 0) {
            std::printf("[8p] controller disconnected: team %d %s (id=%u)\n",
                        prev_seat / 2 + 1, (prev_seat % 2 == 0) ? "LEFT" : "RIGHT",
                        static_cast<unsigned>(id));
            m_party.Remove(id);
            UpdateTitle();
          }
          RemoveTrackedPad(id);
        } else {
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
        }
        break;
      case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        if (m_party_mode) {
          const SDL_JoystickID id = event.gbutton.which;
          if (event.gbutton.button == SDL_GAMEPAD_BUTTON_BACK) {
            const int seat = m_party.Find(id);
            if (seat >= 0) {
              const party::Owner next = m_party.ToggleOwner(seat);
              const char *mode_name =
                  next == party::Owner::Left ? "FULL LEFT"
                  : next == party::Owner::Right ? "FULL RIGHT"
                                                : "SPLIT";
              std::printf("[8p] team %d: %s\n", seat / 2 + 1, mode_name);
              UpdateTitle();
            }
          } else if (event.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH) {
            if (m_party.Find(id) < 0 && m_party.Count() == party::kSeats - 1) {
              const int empty = m_party.FirstEmpty();
              if (empty >= 0) {
                m_party.Assign(empty, id);
                std::printf("[8p] reclaimed team %d %s (id=%u)\n",
                            empty / 2 + 1, (empty % 2 == 0) ? "LEFT" : "RIGHT",
                            static_cast<unsigned>(id));
                UpdateTitle();
              }
            }
          }
        }
        break;
      default:
        break;
      }
    }
    return m_open;
  }

  void Rumble(int port, bool on) override {
    if (port < 0 || port >= party::kTeams)
      return;
    if (on && !(SDL_GetWindowFlags(m_window) & SDL_WINDOW_INPUT_FOCUS))
      on = false;  // as with input: nothing while another window has focus
    if (m_party_mode) {
      const party::Owner owner = m_party.owner[static_cast<std::size_t>(port)];
      SDL_Gamepad *left = FindTrackedPad(m_party.id[static_cast<std::size_t>(port * 2)]);
      SDL_Gamepad *right = FindTrackedPad(m_party.id[static_cast<std::size_t>(port * 2 + 1)]);
      const bool left_on = on && (owner == party::Owner::Split || owner == party::Owner::Left);
      const bool right_on = on && (owner == party::Owner::Split || owner == party::Owner::Right);
      if (left)
        SDL_RumbleGamepad(left, left_on ? 0xFFFF : 0, left_on ? 0xFFFF : 0, left_on ? 2000 : 0);
      if (right)
        SDL_RumbleGamepad(right, right_on ? 0xFFFF : 0, right_on ? 0xFFFF : 0, right_on ? 2000 : 0);
      return;
    }
    if (!m_pads[port])
      return;
    // A long duration, renewed while the game keeps the motor on; off stops it.
    SDL_RumbleGamepad(m_pads[port], on ? 0xFFFF : 0, on ? 0xFFFF : 0, on ? 2000 : 0);
  }

  bool MicButton() override {
    if (m_party_mode)
      return false;  // Back/Select is reserved for full-pad handoff in 8-controller mode.
    for (SDL_Gamepad *pad : m_pads)
      if (pad && GamepadMicPressed(m_controls, ReadGamepad(pad)))
        return true;
    return (SDL_GetWindowFlags(m_window) & SDL_WINDOW_INPUT_FOCUS) &&
           KeyboardMicPressed(m_controls, SDL_GetKeyboardState(nullptr));
  }

  void SetTitle(const std::string &title) override {
    m_base_title = title;
    UpdateTitle();
  }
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
    if (m_party_mode) {
      GCPadStatus empty{};
      empty.isConnected = false;
      if (port < 0 || port >= party::kTeams)
        return empty;
      SDL_Gamepad *left_dev = FindTrackedPad(m_party.id[static_cast<std::size_t>(port * 2)]);
      SDL_Gamepad *right_dev = FindTrackedPad(m_party.id[static_cast<std::size_t>(port * 2 + 1)]);
      if (!left_dev && !right_dev) {
        if (port == 0 && (SDL_GetWindowFlags(m_window) & SDL_WINDOW_INPUT_FOCUS))
          return PadFromKeyboard(m_controls, SDL_GetKeyboardState(nullptr));
        return empty;
      }
      GCPadStatus left = left_dev ? PadFromGamepad(m_controls, ReadGamepad(left_dev)) : empty;
      GCPadStatus right = right_dev ? PadFromGamepad(m_controls, ReadGamepad(right_dev)) : empty;
      return party::Compose(left, right, m_party.owner[static_cast<std::size_t>(port)],
                            PAD_TRIGGER_L, PAD_TRIGGER_R);
    }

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
  SDL_Gamepad *FindTrackedPad(SDL_JoystickID id) const {
    if (id == 0)
      return nullptr;
    for (const auto &[dev_id, pad] : m_all_pads) {
      if (dev_id == id)
        return pad;
    }
    return nullptr;
  }

  SDL_Gamepad *OpenAndTrackPad(SDL_JoystickID id) {
    if (SDL_Gamepad *existing = FindTrackedPad(id))
      return existing;
    SDL_Gamepad *pad = SDL_OpenGamepad(id);
    if (pad)
      m_all_pads.emplace_back(id, pad);
    return pad;
  }

  void RemoveTrackedPad(SDL_JoystickID id) {
    for (auto it = m_all_pads.begin(); it != m_all_pads.end(); ++it) {
      if (it->first == id) {
        if (it->second)
          SDL_CloseGamepad(it->second);
        m_all_pads.erase(it);
        return;
      }
    }
  }

  void ScanConnectedGamepads() {
    int count = 0;
    if (SDL_JoystickID *ids = SDL_GetGamepads(&count)) {
      for (int i = 0; i < count; ++i)
        OpenAndTrackPad(ids[i]);
      SDL_free(ids);
    }
  }

  void AutoAssignPartySeats() {
    for (const auto &[id, pad] : m_all_pads) {
      if (!pad || m_party.Find(id) >= 0)
        continue;
      const int empty = m_party.FirstEmpty();
      if (empty < 0)
        break;
      m_party.Assign(empty, id);
    }
  }

  std::string PadShortName(SDL_JoystickID id) const {
    SDL_Gamepad *pad = FindTrackedPad(id);
    if (!pad)
      return "Empty";
    const char *raw = SDL_GetGamepadName(pad);
    std::string name = (raw && *raw) ? raw : "Gamepad";
    if (name.size() > 24)
      name = name.substr(0, 21) + "...";
    return name;
  }

  std::string CurrentTitle() const {
    if (!m_party_mode)
      return m_base_title;
    std::string suffix;
    for (int t = 0; t < party::kTeams; ++t) {
      const party::Owner owner = m_party.owner[static_cast<std::size_t>(t)];
      if (owner == party::Owner::Split)
        continue;
      suffix += suffix.empty() ? " [8P " : " ";
      suffix += "T" + std::to_string(t + 1) + (owner == party::Owner::Left ? ":L" : ":R");
    }
    if (!suffix.empty())
      suffix += "]";
    return m_base_title + suffix;
  }

  void UpdateTitle() {
    if (!m_window)
      return;
    const std::string title = CurrentTitle();
    SDL_SetWindowTitle(m_window, title.c_str());
  }

  void SwitchToStandard4P() {
    m_party_mode = false;
    m_party.Clear();
    m_pads.fill(nullptr);
    std::size_t dst = 0;
    for (auto &[id, pad] : m_all_pads) {
      if (dst < m_pads.size() && pad) {
        m_pads[dst++] = pad;
        pad = nullptr;
      } else if (pad) {
        SDL_CloseGamepad(pad);
        pad = nullptr;
      }
    }
    m_all_pads.clear();
  }

  bool RunPartyLobby() {
    SDL_Window *lobby_win = SDL_CreateWindow("Mario Party 7 - 8-Controller Team Lobby", 780, 500, 0);
    if (!lobby_win) {
      std::fprintf(stderr, "[8p] could not open team lobby: %s\n", SDL_GetError());
      return false;
    }
    SDL_Renderer *renderer = SDL_CreateRenderer(lobby_win, nullptr);
    if (!renderer) {
      std::fprintf(stderr, "[8p] could not create team lobby renderer: %s\n", SDL_GetError());
      SDL_DestroyWindow(lobby_win);
      return false;
    }
    SDL_SetRenderVSync(renderer, 1);

    int selected_seat = 0;
    bool running = true;
    bool confirmed = false;

    const SDL_FRect btn_auto{28.0f, 424.0f, 130.0f, 42.0f};
    const SDL_FRect btn_clear{172.0f, 424.0f, 110.0f, 42.0f};
    const SDL_FRect btn_4p{296.0f, 424.0f, 150.0f, 42.0f};
    const SDL_FRect btn_play{580.0f, 424.0f, 172.0f, 42.0f};

    const auto seat_rect = [](int seat) -> SDL_FRect {
      const int team = seat / 2;
      const int side = seat % 2;
      const float x = 28.0f + side * 372.0f;
      const float y = 104.0f + team * 74.0f;
      return {x, y, 352.0f, 60.0f};
    };

    const auto point_in = [](float px, float py, const SDL_FRect &r) {
      return px >= r.x && px <= r.x + r.w && py >= r.y && py <= r.y + r.h;
    };

    while (running) {
      SDL_Event event;
      while (SDL_PollEvent(&event)) {
        switch (event.type) {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
          running = false;
          confirmed = false;
          break;
        case SDL_EVENT_GAMEPAD_ADDED:
          OpenAndTrackPad(event.gdevice.which);
          break;
        case SDL_EVENT_GAMEPAD_REMOVED:
          m_party.Remove(event.gdevice.which);
          RemoveTrackedPad(event.gdevice.which);
          break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
          if (event.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH) {
            m_party.Assign(selected_seat, event.gbutton.which);
            const int next_empty = m_party.FirstEmpty();
            if (next_empty >= 0)
              selected_seat = next_empty;
          }
          break;
        case SDL_EVENT_KEY_DOWN:
          if (event.key.repeat)
            break;
          switch (event.key.scancode) {
          case SDL_SCANCODE_ESCAPE:
            running = false;
            confirmed = false;
            break;
          case SDL_SCANCODE_UP:
            selected_seat = (selected_seat + party::kSeats - 2) % party::kSeats;
            break;
          case SDL_SCANCODE_DOWN:
            selected_seat = (selected_seat + 2) % party::kSeats;
            break;
          case SDL_SCANCODE_LEFT:
          case SDL_SCANCODE_RIGHT:
            selected_seat ^= 1;
            break;
          case SDL_SCANCODE_F2:
            AutoAssignPartySeats();
            break;
          case SDL_SCANCODE_RETURN:
          case SDL_SCANCODE_KP_ENTER:
            if (m_party.Count() >= 1) {
              confirmed = true;
              running = false;
            }
            break;
          default:
            break;
          }
          break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
          if (event.button.button == SDL_BUTTON_LEFT) {
            const float mx = event.button.x;
            const float my = event.button.y;
            for (int seat = 0; seat < party::kSeats; ++seat) {
              if (point_in(mx, my, seat_rect(seat)))
                selected_seat = seat;
            }
            if (point_in(mx, my, btn_auto)) {
              AutoAssignPartySeats();
            } else if (point_in(mx, my, btn_clear)) {
              m_party.Clear();
            } else if (point_in(mx, my, btn_4p)) {
              SwitchToStandard4P();
              confirmed = true;
              running = false;
            } else if (point_in(mx, my, btn_play) && m_party.Count() >= 1) {
              confirmed = true;
              running = false;
            }
          }
          break;
        default:
          break;
        }
      }

      SDL_SetRenderDrawColor(renderer, 18, 20, 26, 255);
      SDL_RenderClear(renderer);

      SDL_SetRenderDrawColor(renderer, 235, 240, 250, 255);
      SDL_RenderDebugText(renderer, 28.0f, 24.0f, "8-CONTROLLER SPLIT MODE - TEAM LOBBY");

      char summary[128];
      std::snprintf(summary, sizeof(summary), "%d/8 assigned | %zu detected",
                    m_party.Count(), m_all_pads.size());
      SDL_SetRenderDrawColor(renderer, 160, 175, 198, 255);
      SDL_RenderDebugText(renderer, 28.0f, 46.0f, summary);
      SDL_RenderDebugText(renderer, 28.0f, 66.0f,
                          "Arrows/Click: select seat   Pad A/Cross: claim/swap   Back: full pad   F9: reset split");

      for (int seat = 0; seat < party::kSeats; ++seat) {
        const SDL_FRect r = seat_rect(seat);
        const bool is_sel = (seat == selected_seat);
        const party::Device dev = m_party.id[static_cast<std::size_t>(seat)];

        if (is_sel)
          SDL_SetRenderDrawColor(renderer, 36, 58, 92, 255);
        else if (dev != 0)
          SDL_SetRenderDrawColor(renderer, 28, 34, 46, 255);
        else
          SDL_SetRenderDrawColor(renderer, 22, 24, 30, 255);
        SDL_RenderFillRect(renderer, &r);

        if (is_sel)
          SDL_SetRenderDrawColor(renderer, 90, 160, 255, 255);
        else if (dev != 0)
          SDL_SetRenderDrawColor(renderer, 70, 130, 100, 255);
        else
          SDL_SetRenderDrawColor(renderer, 58, 64, 78, 255);
        SDL_RenderRect(renderer, &r);

        char label[64];
        std::snprintf(label, sizeof(label), "TEAM %d  %s", seat / 2 + 1,
                      (seat % 2 == 0) ? "LEFT (Stick/L)" : "RIGHT (C-Stick/R)");
        SDL_SetRenderDrawColor(renderer, is_sel ? 255 : 200, is_sel ? 255 : 210, is_sel ? 255 : 225, 255);
        SDL_RenderDebugText(renderer, r.x + 12.0f, r.y + 12.0f, label);

        const std::string name = PadShortName(dev);
        SDL_SetRenderDrawColor(renderer, dev != 0 ? 150 : 110, dev != 0 ? 230 : 116, dev != 0 ? 175 : 130, 255);
        SDL_RenderDebugText(renderer, r.x + 12.0f, r.y + 34.0f, name.c_str());
      }

      const auto draw_btn = [&](const SDL_FRect &r, const char *text, bool primary, bool enabled) {
        if (!enabled)
          SDL_SetRenderDrawColor(renderer, 30, 32, 38, 255);
        else if (primary)
          SDL_SetRenderDrawColor(renderer, 45, 110, 220, 255);
        else
          SDL_SetRenderDrawColor(renderer, 42, 46, 56, 255);
        SDL_RenderFillRect(renderer, &r);
        SDL_SetRenderDrawColor(renderer, enabled ? (primary ? 120 : 90) : 55,
                               enabled ? (primary ? 175 : 98) : 58,
                               enabled ? (primary ? 255 : 114) : 65, 255);
        SDL_RenderRect(renderer, &r);
        SDL_SetRenderDrawColor(renderer, enabled ? 245 : 110, enabled ? 248 : 115, enabled ? 255 : 125, 255);
        SDL_RenderDebugText(renderer, r.x + 12.0f, r.y + 16.0f, text);
      };

      draw_btn(btn_auto, "Auto (F2)", false, true);
      draw_btn(btn_clear, "Clear", false, true);
      draw_btn(btn_4p, "Standard 4P", false, true);
      draw_btn(btn_play, "Play (Enter)", true, m_party.Count() >= 1);

      SDL_RenderPresent(renderer);
    }

    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(lobby_win);
    return confirmed;
  }

  void StopRumble() {
    for (SDL_Gamepad *pad : m_pads)
      if (pad)
        SDL_RumbleGamepad(pad, 0, 0, 0);
    for (auto &[id, pad] : m_all_pads)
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
  std::string m_base_title;
  bool m_open = true;
  bool m_screenshot = false;
  bool m_overlay_toggle = false;
  bool m_resized = false;
  bool m_escape = false;
  StateSlotRequest m_state_slot{};
  std::array<SDL_Gamepad *, 4> m_pads{};  // by GameCube port; null: no pad there
  bool m_party_mode = false;
  party::Seats m_party{};
  std::vector<std::pair<SDL_JoystickID, SDL_Gamepad *>> m_all_pads;
  ControlBindings m_controls;
};

} // namespace

std::unique_ptr<Window> Window::Open(const std::string &title, int width, int height,
                                     bool fullscreen, const ControlBindings &controls,
                                     bool party_mode, bool party_lobby,
                                     const std::optional<party::Seats> &initial_party_seats) {
  auto window = std::make_unique<SdlWindow>();
  if (!window->Start(title, width, height, fullscreen, controls, party_mode, party_lobby,
                     initial_party_seats))
    return nullptr;
  return window;
}

} // namespace gp7
