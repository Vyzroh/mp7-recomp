#include "lobby_sdl.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "netplay_config.hpp"

namespace gp7 {
namespace {

enum Row { kMode, kAddress, kPort, kNickname, kBuffer, kStart, kRows };

constexpr float kScale = 2.0f;  // debug text is 8x8 pixels
constexpr int kWidth = 960, kHeight = 540;

class Lobby {
public:
  explicit Lobby(const LobbyChoice &start)
      : m_host(start.host), m_address(start.address), m_port(std::to_string(start.port)),
        m_nickname(start.nickname), m_buffer(start.buffer) {}

  bool Done() const { return m_done; }
  bool Chosen() const { return m_chosen; }

  void Key(SDL_Keycode key) {
    switch (key) {
    case SDLK_ESCAPE: m_done = true; break;
    case SDLK_UP: Move(-1); break;
    case SDLK_DOWN: Move(1); break;
    case SDLK_TAB: Move(1); break;
    case SDLK_LEFT: Change(-1); break;
    case SDLK_RIGHT: Change(1); break;
    case SDLK_SPACE:
      if (m_row == kMode || m_row == kBuffer)
        Change(1);
      break;
    case SDLK_BACKSPACE:
      if (std::string *text = Text(); text && !text->empty())
        text->pop_back();
      break;
    case SDLK_RETURN:
    case SDLK_KP_ENTER: Start(); break;
    default: break;
    }
  }

  void Pad(SDL_GamepadButton button) {
    switch (button) {
    case SDL_GAMEPAD_BUTTON_DPAD_UP: Move(-1); break;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: Move(1); break;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: Change(-1); break;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: Change(1); break;
    case SDL_GAMEPAD_BUTTON_SOUTH: Start(); break;  // A
    case SDL_GAMEPAD_BUTTON_EAST: m_done = true; break;  // B
    default: break;
    }
  }

  void Typed(const char *utf8) {
    std::string *text = Text();
    if (!text)
      return;
    for (const unsigned char *p = reinterpret_cast<const unsigned char *>(utf8); *p; ++p) {
      if (*p < 0x20 || *p >= 0x7f)
        continue;
      if (m_row == kPort && (*p < '0' || *p > '9'))
        continue;
      const std::size_t limit = m_row == kPort ? 5 : m_row == kAddress ? 100 : 30;
      if (text->size() < limit)
        *text += static_cast<char>(*p);
    }
  }

  void Draw(SDL_Renderer *r, bool cursor_on) const {
    SDL_SetRenderDrawColor(r, 18, 22, 34, 255);
    SDL_RenderClear(r);
    SDL_SetRenderScale(r, kScale, kScale);
    Line(r, 2, 2, "Mario Party 7 - Online Netplay", 255, 255, 255);
    Line(r, 2, 4, "Host a party, or join a friend's. Two players, TCP.", 150, 160, 180);
    float y = 7;
    Field(r, y, kMode, "Mode", m_host ? "< Host a party >" : "< Join a party >", cursor_on);
    y += 3;
    Field(r, y, kAddress, "Host address", m_host ? "(not needed to host)" : m_address, cursor_on,
          !m_host);
    y += 3;
    Field(r, y, kPort, "TCP port", m_port, cursor_on, true);
    y += 3;
    Field(r, y, kNickname, "Nickname", m_nickname, cursor_on, true);
    y += 3;
    Field(r, y, kBuffer, "Input buffer", "< " + m_buffer + (m_buffer == "auto" ? "" : " frames") + " >",
          cursor_on);
    y += 3;
    Field(r, y, kStart, "", m_host ? "[ Host the party ]" : "[ Join the party ]", cursor_on);
    y += 3;
    if (!m_error.empty())
      Line(r, 2, y, m_error, 255, 90, 80);
    Line(r, 2, 27, "Up/Down: pick a row    Left/Right: change a choice", 120, 130, 150);
    Line(r, 2, 28.5f, "Type to edit text    Enter: start    Esc: cancel", 120, 130, 150);
    Line(r, 2, 30, "Pad: D-pad moves and changes, A starts, B cancels", 120, 130, 150);
    SDL_SetRenderScale(r, 1, 1);
    SDL_RenderPresent(r);
  }

  LobbyChoice Result() const {
    LobbyChoice choice;
    choice.host = m_host;
    choice.address = m_address;
    choice.port = std::atoi(m_port.c_str());
    choice.nickname = CleanNickname(m_nickname);
    choice.buffer = m_buffer;
    return choice;
  }

private:
  static void Line(SDL_Renderer *r, float x, float y, const std::string &text, int red, int green,
                   int blue) {
    SDL_SetRenderDrawColor(r, static_cast<Uint8>(red), static_cast<Uint8>(green),
                           static_cast<Uint8>(blue), 255);
    SDL_RenderDebugText(r, x * 8, y * 8, text.c_str());
  }

  void Field(SDL_Renderer *r, float y, Row row, const std::string &label, const std::string &value,
             bool cursor_on, bool enabled = true) const {
    const bool selected = m_row == row;
    if (selected) {
      SDL_SetRenderDrawColor(r, 40, 52, 86, 255);
      const SDL_FRect box{8, y * 8 - 6, (kWidth / kScale) - 16, 26};
      SDL_RenderFillRect(r, &box);
    }
    const int shade = enabled ? 235 : 110;
    Line(r, 2, y, selected ? ">" : " ", 255, 220, 90);
    Line(r, 4, y, label, 150, 170, 210);
    const bool text_row = row == kAddress || row == kPort || row == kNickname;
    Line(r, 24, y, value + (selected && text_row && enabled && cursor_on ? "_" : ""), shade, shade, shade);
  }

  void Move(int step) {
    m_row = (m_row + step + kRows) % kRows;
    if (m_row == kAddress && m_host)
      m_row = (m_row + (step < 0 ? -1 : 1) + kRows) % kRows;
    m_error.clear();
  }

  std::string *Text() {
    if (m_row == kAddress && !m_host)
      return &m_address;
    if (m_row == kPort)
      return &m_port;
    if (m_row == kNickname)
      return &m_nickname;
    return nullptr;
  }

  void Change(int step) {
    if (m_row == kMode) {
      m_host = !m_host;
    } else if (m_row == kPort) {
      const int port = std::clamp(std::atoi(m_port.c_str()) + step, 1, 65535);
      m_port = std::to_string(port);
    } else if (m_row == kBuffer) {
      std::vector<std::string> choices{"auto"};
      for (int frames = 1; frames <= kNetplayBufferMax; ++frames)
        choices.push_back(std::to_string(frames));
      auto it = std::find(choices.begin(), choices.end(), m_buffer);
      std::size_t index = it == choices.end() ? 0 : static_cast<std::size_t>(it - choices.begin());
      index = (index + choices.size() + step) % choices.size();
      m_buffer = choices[index];
    }
  }

  void Start() {
    const int port = std::atoi(m_port.c_str());
    if (port < 1 || port > 65535) {
      m_error = "The port must be a number from 1 to 65535.";
      return;
    }
    if (!m_host && m_address.empty()) {
      m_error = "Enter the host's address before joining.";
      return;
    }
    if (m_nickname.empty()) {
      m_error = "Enter a nickname.";
      return;
    }
    m_chosen = true;
    m_done = true;
  }

  bool m_host;
  std::string m_address, m_port, m_nickname, m_buffer, m_error;
  int m_row = kMode;
  bool m_done = false, m_chosen = false;
};

} // namespace

bool RunLobby(LobbyChoice *choice, bool *failed) {
  *failed = false;
  if (!SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
    std::fprintf(stderr, "[lobby] SDL: %s\n", SDL_GetError());
    *failed = true;
    return false;
  }
  SDL_Window *window = SDL_CreateWindow("Mario Party 7 - Online Netplay", kWidth, kHeight, 0);
  SDL_Renderer *renderer = window ? SDL_CreateRenderer(window, nullptr) : nullptr;
  if (!renderer) {
    std::fprintf(stderr, "[lobby] %s\n", SDL_GetError());
    if (window)
      SDL_DestroyWindow(window);
    SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
    *failed = true;
    return false;
  }
  SDL_StartTextInput(window);
  std::vector<SDL_Gamepad *> pads;
  int count = 0;
  if (SDL_JoystickID *ids = SDL_GetGamepads(&count)) {
    for (int i = 0; i < count; ++i)
      if (SDL_Gamepad *pad = SDL_OpenGamepad(ids[i]))
        pads.push_back(pad);
    SDL_free(ids);
  }

  Lobby lobby(*choice);
  while (!lobby.Done()) {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
      switch (event.type) {
      case SDL_EVENT_QUIT:
      case SDL_EVENT_WINDOW_CLOSE_REQUESTED: lobby.Key(SDLK_ESCAPE); break;
      case SDL_EVENT_KEY_DOWN: lobby.Key(event.key.key); break;
      case SDL_EVENT_TEXT_INPUT: lobby.Typed(event.text.text); break;
      case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        lobby.Pad(static_cast<SDL_GamepadButton>(event.gbutton.button));
        break;
      case SDL_EVENT_GAMEPAD_ADDED:
        if (SDL_Gamepad *pad = SDL_OpenGamepad(event.gdevice.which))
          pads.push_back(pad);
        break;
      default: break;
      }
    }
    lobby.Draw(renderer, (SDL_GetTicks() / 500) % 2 == 0);
    SDL_Delay(16);
  }
  const bool chosen = lobby.Chosen();
  if (chosen)
    *choice = lobby.Result();
  for (SDL_Gamepad *pad : pads)
    SDL_CloseGamepad(pad);
  SDL_StopTextInput(window);
  SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(window);
  SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
  return chosen;
}

} // namespace gp7
