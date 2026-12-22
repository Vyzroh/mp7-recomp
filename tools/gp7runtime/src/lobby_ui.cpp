// The netplay lobby window (lobby_ui.hpp): SDL3 renderer and Dear ImGui.
#include "lobby_ui.hpp"

#include <SDL3/SDL.h>

#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_sdlrenderer3.h"

#include <algorithm>
#include <cstdio>
#include <string>

#include "local_addresses.hpp"
#include "settings_widgets.hpp"

namespace gp7 {
namespace {

ImU32 Color(const ImVec4 &color) { return ImGui::ColorConvertFloat4ToU32(color); }

ImVec2 Measure(ImFont *font, float size, const std::string &text) {
  return font->CalcTextSizeA(size, FLT_MAX, 0.0f, text.c_str());
}

// Text cut with "..." at `width`.
std::string Fit(ImFont *font, float size, std::string text, float width) {
  if (Measure(font, size, text).x <= width)
    return text;
  while (!text.empty() && Measure(font, size, text + "...").x > width) {
    while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80)
      text.pop_back();  // whole UTF-8 characters
    if (!text.empty())
      text.pop_back();
  }
  return text + "...";
}

// This PC's controllers: the gamepads, or the keyboard as one.
int CountControllers() {
  int count = 0;
  if (SDL_JoystickID *ids = SDL_GetGamepads(&count))
    SDL_free(ids);
  return std::clamp(count, 1, net::kPorts);
}

class LobbyWindow {
public:
  LobbyWindow(Netplay &netplay, const LobbyWindowOptions &options)
      : m_net(netplay), m_options(options) {}
  ~LobbyWindow() {
    if (m_backend_renderer)
      ImGui_ImplSDLRenderer3_Shutdown();
    if (m_backend_sdl)
      ImGui_ImplSDL3_Shutdown();
    if (m_context)
      ImGui::DestroyContext();
    if (m_renderer)
      SDL_DestroyRenderer(m_renderer);
    if (m_window)
      SDL_DestroyWindow(m_window);
    if (m_sdl)
      SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
  }

  bool Open() {
    m_sdl = SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
    if (!m_sdl)
      return Problem("SDL");
    const float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
    s = scale > 0 ? scale : 1.0f;
    m_window = SDL_CreateWindow("Mario Party 7 Recompiled \xE2\x80\x94 Party lobby", static_cast<int>(1080 * s),
                                static_cast<int>(740 * s), SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!m_window)
      return Problem("window");
    SDL_SetWindowMinimumSize(m_window, static_cast<int>(860 * s), static_cast<int>(700 * s));
    m_renderer = SDL_CreateRenderer(m_window, nullptr);
    if (!m_renderer)
      return Problem("renderer");
    SDL_SetRenderVSync(m_renderer, 0);  // Netplay::Poll paces the loop, so pings stay honest
    IMGUI_CHECKVERSION();
    m_context = ImGui::CreateContext() != nullptr;
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.IniFilename = nullptr;
    ui::ApplyStyle(s);
    m_fonts = ui::LoadFonts(io);
    m_backend_sdl = ImGui_ImplSDL3_InitForSDLRenderer(m_window, m_renderer);
    m_backend_renderer = m_backend_sdl && ImGui_ImplSDLRenderer3_Init(m_renderer);
    if (!m_backend_renderer)
      return Problem("ImGui backend");
    if (m_net.IsHost())
      m_addresses = LocalAddresses();
    return true;
  }

  LobbyResult Run() {
    for (;;) {
      SDL_Event event;
      while (SDL_PollEvent(&event)) {
        ImGui_ImplSDL3_ProcessEvent(&event);
        if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
          m_leave = true;
      }
      if (!m_options.script)
        m_net.SetControllers(CountControllers());
      // The rest of a 60th of a second belongs to the network.
      const Uint64 due = m_last_frame + 16;
      m_net.Poll(0);
      for (Uint64 now = SDL_GetTicks(); now < due && m_net.GetState() == Netplay::State::Lobby; now = SDL_GetTicks())
        m_net.Poll(static_cast<int>(due - now));
      if (const Uint64 now = SDL_GetTicks(); now < due)
        SDL_Delay(static_cast<Uint32>(due - now));
      m_last_frame = SDL_GetTicks();

      std::string shot;
      if (m_options.script)
        m_options.script->Step(m_net, &shot);
      if (m_leave)
        m_net.Quit();  // (nothing to tell if it ended already)
      if (m_net.GetState() == Netplay::State::Playing)
        return LobbyResult::Started;
      if (m_net.GetState() == Netplay::State::Failed) {
        if (m_options.script && m_options.script->Failed())
          return LobbyResult::Error;
        if (m_net.Cancelled())
          return LobbyResult::Left;
        if (m_leave || (m_options.script && ++m_after_end > 30))  // shows it for a moment
          return LobbyResult::Failed;
      }
      Frame(shot);
    }
  }

private:
  bool Problem(const char *what) {
    std::fprintf(stderr, "[lobby] %s: %s\n", what, SDL_GetError());
    return false;
  }

  void Text(ImFont *font, float size, ImVec2 at, const ImVec4 &color, const std::string &text) {
    ImGui::GetWindowDrawList()->AddText(font, size, at, Color(color), text.c_str());
  }
  void Card(ImVec2 p0, ImVec2 p1) {
    ImGui::GetWindowDrawList()->AddRectFilled(p0, p1, Color(kColBgCard), 10.0f * s);
    ImGui::GetWindowDrawList()->AddRect(p0, p1, Color(kColDivider), 10.0f * s);
  }
  void Label(ImVec2 at, const char *text) { Text(m_fonts.small_semi, 12.5f * s, at, kColTextDim, text); }

  void Frame(const std::string &shot) {
    ImGui_ImplSDLRenderer3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    const ImGuiViewport *vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    const float pad = 34.0f * s, footer = 68.0f * s;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, 20.0f * s));  // ends the header's line
    ImGui::Begin("##lobby_root", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    ImGui::SetCursorScreenPos(ImVec2(vp->Pos.x + pad, vp->Pos.y + 20.0f * s));
    const ImVec2 body(vp->Size.x - 2 * pad, vp->Size.y - footer);
    Header(body.x);
    const ImVec2 top(vp->Pos.x + pad, ImGui::GetCursorScreenPos().y + 14.0f * s);
    const float height = vp->Pos.y + body.y - top.y - 18.0f * s;
    const auto state = m_net.GetState();
    if (state == Netplay::State::Lobby) {
      const float left = std::max(420.0f * s, body.x * 0.54f), gap = 24.0f * s;
      Players(top, left);
      ChatPanel(ImVec2(top.x + left + gap, top.y), ImVec2(body.x - left - gap, height));
    } else {
      Notice(top, ImVec2(body.x, height), state);
    }
    Footer(ImVec2(vp->Pos.x, vp->Pos.y + vp->Size.y - footer), ImVec2(vp->Size.x, footer));
    ImGui::End();
    ImGui::Render();
    SDL_SetRenderDrawColor(m_renderer, 18, 19, 22, 255);
    SDL_RenderClear(m_renderer);
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), m_renderer);
    if (!shot.empty())
      ui::SaveScreenshot(m_renderer, shot);
    SDL_RenderPresent(m_renderer);
  }

  void Header(float width) {
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const std::string eyebrow = m_net.IsHost() ? "HOSTING // TCP PORT " + std::to_string(m_options.port)
                                               : "JOINING // " + m_options.address;
    ui::SectionHeader("Party lobby", eyebrow.c_str(),
                      m_net.IsHost() ? "Send your friends the invite. Up to 4 PCs share the 4 controller ports."
                                     : "The host gives out the ports and starts the party.",
                      m_fonts, s);
    const ImVec2 below = ImGui::GetCursorScreenPos();
    if (m_net.IsHost()) {
      const bool copied = SDL_GetTicks() < m_copied_until;
      ImGui::SetCursorScreenPos(ImVec2(at.x + width - 122.0f * s, at.y + 8.0f * s));
      if (ui::PillButton(copied ? "Copied!" : "Copy invite", ImVec2(122.0f * s, 36.0f * s), false, m_fonts, s)) {
        SDL_SetClipboardText(FormatNetplayInvite(m_addresses, m_options.port, m_options.version).c_str());
        m_copied_until = SDL_GetTicks() + 2500;
      }
      ImGui::SetCursorScreenPos(below);
    }
  }

  // Before the party (connecting, save sync) and after it (why it ended).
  void Notice(ImVec2 at, ImVec2 size, Netplay::State state) {
    const bool ended = state == Netplay::State::Failed;
    const std::string title = ended ? "You're not in the party" :
                              state == Netplay::State::Connecting ? "Connecting to " + m_options.address + "..."
                                                                  : "Joining the party...";
    const std::string text = ended ? m_net.Reason() :
                             state == Netplay::State::Connecting ? "The host must be in its lobby. This PC keeps trying for two minutes."
                                                                 : "Comparing the games and copying the host's saves.";
    const float title_size = 18.5f * s, text_size = 15.0f * s;
    const float x = at.x + 28.0f * s, width = size.x - 56.0f * s;
    const ImVec2 text_box = m_fonts.regular->CalcTextSizeA(text_size, width, width, text.c_str());
    Card(at, ImVec2(at.x + size.x, at.y + text_box.y + 90.0f * s));
    Text(m_fonts.bold, title_size, ImVec2(x, at.y + 26.0f * s), ended ? kColError : kColText, title);
    ImGui::GetWindowDrawList()->AddText(m_fonts.regular, text_size, ImVec2(x, at.y + 60.0f * s),
                                        Color(ended ? kColText : kColTextMuted), text.c_str(), nullptr, width);
  }

  void Players(ImVec2 at, float width) {
    const auto &lobby = m_net.Lobby();
    const float size = 15.0f * s, small = 13.0f * s, row = 50.0f * s, gap = 8.0f * s;
    Label(at, "PLAYERS");
    float y = at.y + 22.0f * s;
    for (std::size_t i = 0; i < net::kMaxPlayers; ++i, y += row + gap) {
      const ImVec2 p0(at.x, y), p1(at.x + width, y + row);
      Card(p0, p1);
      const float middle = y + row * 0.5f, inner = 16.0f * s;
      if (i >= lobby.players.size()) {
        Text(m_fonts.regular, size, ImVec2(p0.x + inner, middle - size * 0.6f), kColTextDim, "Open");
        continue;
      }
      const net::Player &player = lobby.players[i];
      const std::string status = player.ready ? "Ready" : "Not ready";
      const float status_w = Measure(m_fonts.semibold, small, status).x;
      Text(m_fonts.semibold, small, ImVec2(p1.x - inner - status_w, middle - small * 0.6f),
           player.ready ? kColGreen : kColTextDim, status);
      std::string about = player.controllers == 1 ? "1 controller" : std::to_string(player.controllers) + " controllers";
      about += player.id == 0 ? "  \xE2\x80\xA2  host" : "  \xE2\x80\xA2  " + std::to_string(player.ping_ms) + " ms";
      const float name_w = p1.x - inner - 80.0f * s - (p0.x + inner);
      std::string name = Fit(m_fonts.semibold, size, player.nickname, name_w - 40.0f * s);
      if (player.id == m_net.Self())
        name += " (you)";
      Text(m_fonts.semibold, size, ImVec2(p0.x + inner, y + 7.0f * s), kColText, name);
      Text(m_fonts.regular, small, ImVec2(p0.x + inner, y + 27.0f * s), kColTextMuted, about);
    }
    y += 12.0f * s;
    Label(ImVec2(at.x, y), "CONTROLLER PORTS");
    y += 22.0f * s;
    const float port_w = (width - gap) * 0.5f, port_h = 48.0f * s;
    for (int port = 0; port < net::kPorts; ++port) {
      const ImVec2 p0(at.x + (port_w + gap) * static_cast<float>(port % 2), y + (port_h + gap) * static_cast<float>(port / 2));
      Card(p0, ImVec2(p0.x + port_w, p0.y + port_h));
      Text(m_fonts.semibold, size, ImVec2(p0.x + 16.0f * s, p0.y + (port_h - size * 1.3f) * 0.5f), kColTextMuted,
           "Port " + std::to_string(port + 1));
      Port(port, ImVec2(p0.x + 76.0f * s, p0.y), ImVec2(port_w - 86.0f * s, port_h));
    }
  }

  void Port(int port, ImVec2 at, ImVec2 size) {
    const auto &lobby = m_net.Lobby();
    const int owner = lobby.owners[static_cast<std::size_t>(port)];
    const auto name = [&](int player) {
      for (const net::Player &p : lobby.players)
        if (p.id == player)
          return p.nickname;
      return std::string("Nobody");
    };
    const float font = 15.0f * s;
    if (!m_net.IsHost()) {
      Text(m_fonts.semibold, font, ImVec2(at.x + 14.0f * s, at.y + (size.y - font * 1.3f) * 0.5f),
           owner == net::kNobody ? kColTextDim : owner == m_net.Self() ? kColAccentHover : kColText,
           Fit(m_fonts.semibold, font, name(owner), size.x - 20.0f * s));
      return;
    }
    const float h = 32.0f * s;
    ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + (size.y - h) * 0.5f));
    ImGui::PushID(port);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, h * 0.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(14.0f * s, (h - ImGui::GetFontSize()) * 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f * s, 6.0f * s));
    ImGui::PushStyleColor(ImGuiCol_Border, kColBorder);
    ImGui::PushStyleColor(ImGuiCol_Button, kColBgCard);
    ImGui::PushStyleColor(ImGuiCol_NavCursor, kColAccent);
    ImGui::SetNextItemWidth(size.x);
    const std::string preview = Fit(ImGui::GetFont(), ImGui::GetFontSize(), name(owner), size.x - 56.0f * s);
    int chosen = -1;
    if (ImGui::BeginCombo("##owner", preview.c_str())) {
      const auto item = [&](int player) {
        ImGui::PushID(player);
        if (ImGui::Selectable(name(player).c_str(), player == owner, 0, ImVec2(0, 28.0f * s)))
          chosen = player;
        ImGui::PopID();
      };
      for (const net::Player &player : lobby.players)
        item(player.id);
      item(net::kNobody);
      ImGui::EndCombo();
    }
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(3);
    ImGui::PopID();
    if (chosen >= 0)
      m_net.AssignPort(port, chosen);
  }

  void ChatPanel(ImVec2 at, ImVec2 size) {
    Label(at, "CHAT");
    const float input_h = 32.0f * s, send_w = 72.0f * s, gap = 10.0f * s;
    const ImVec2 p0(at.x, at.y + 22.0f * s), p1(at.x + size.x, at.y + size.y - input_h - gap);
    Card(p0, p1);
    ImGui::SetCursorScreenPos(ImVec2(p0.x + 1, p0.y + 1));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * s, 12.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 5.0f * s));
    ImGui::BeginChild("##chat_log", ImVec2(p1.x - p0.x - 2, p1.y - p0.y - 2), ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PushTextWrapPos(0);
    for (const Netplay::ChatLine &line : m_net.ChatLog()) {
      const std::string text = line.from.empty() ? line.text : line.from + ": " + line.text;
      ImGui::PushStyleColor(ImGuiCol_Text, line.from.empty() ? kColTextMuted : kColText);
      ImGui::TextUnformatted(text.c_str());
      ImGui::PopStyleColor();
    }
    ImGui::PopTextWrapPos();
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 2.0f)
      ImGui::SetScrollHereY(1.0f);  // follows new lines unless the player scrolled up
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();

    ImGui::SetCursorScreenPos(ImVec2(at.x, p1.y + gap));
    if (m_focus_chat) {
      ImGui::SetKeyboardFocusHere();
      m_focus_chat = false;
    }
    bool send = ui::PillInput("##chat", m_chat, sizeof(m_chat), size.x - send_w - gap, "Say something", s);
    ImGui::SetCursorScreenPos(ImVec2(at.x + size.x - send_w, p1.y + gap));
    send |= ui::PillButton("Send", ImVec2(send_w, input_h), false, m_fonts, s);
    if (send && m_chat[0]) {
      m_net.Say(m_chat);
      m_chat[0] = '\0';
      m_focus_chat = true;
    }
  }

  void Footer(ImVec2 at, ImVec2 size) {
    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(at, ImVec2(at.x + size.x, at.y + size.y), Color(kColBgSidebar));
    dl->AddLine(at, ImVec2(at.x + size.x, at.y), Color(kColDivider));
    const bool lobby = m_net.GetState() == Netplay::State::Lobby;
    const bool ended = m_net.GetState() == Netplay::State::Failed;
    const float h = 36.0f * s, y = at.y + (size.y - h) * 0.5f, gap = 10.0f * s;
    float x = at.x + size.x - 34.0f * s;
    std::string hint;
    bool can_start = false;
    if (lobby && m_net.IsHost()) {
      can_start = m_net.CanStart(&hint);
      const ImVec2 button(124.0f * s, h);
      x -= button.x;
      ImGui::SetCursorScreenPos(ImVec2(x, y));
      ImGui::BeginDisabled(!can_start);
      if (ui::PillButton("Start Party", button, true, m_fonts, s))
        m_net.StartParty();
      ImGui::EndDisabled();
      if (!can_start) {  // the pill draws itself in full colour: dim it
        ImVec4 dim = kColBgSidebar;
        dim.w = 0.65f;
        dl->AddRectFilled(ImVec2(x - 1, y - 1), ImVec2(x + button.x + 1, y + h + 1), Color(dim), h * 0.5f);
      }
      x -= gap;
      if (can_start)
        hint = "Everybody is ready.";
    } else if (lobby) {
      hint = m_net.Ready() ? "Waiting for the host to start the party." : "Press Ready when you are.";
    }
    if (lobby) {
      hint += "   Input delay: " + std::to_string(m_net.Lobby().delay) + " frames.";
      x -= 104.0f * s;
      ImGui::SetCursorScreenPos(ImVec2(x, y));
      if (ui::PillButton(m_net.Ready() ? "Not ready" : "Ready", ImVec2(104.0f * s, h), !m_net.Ready(), m_fonts, s))
        m_net.SetReady(!m_net.Ready());
      x -= gap;
    }
    x -= 88.0f * s;
    ImGui::SetCursorScreenPos(ImVec2(x, y));
    if (ui::PillButton(ended ? "Close" : lobby ? "Leave" : "Cancel", ImVec2(88.0f * s, h), false, m_fonts, s))
      m_leave = true;
    const float font = 13.0f * s;
    Text(m_fonts.regular, font, ImVec2(at.x + 34.0f * s, at.y + (size.y - font * 1.3f) * 0.5f), kColTextMuted,
         Fit(m_fonts.regular, font, hint, x - at.x - 50.0f * s));
  }

  Netplay &m_net;
  const LobbyWindowOptions &m_options;
  SDL_Window *m_window = nullptr;
  SDL_Renderer *m_renderer = nullptr;
  UiFonts m_fonts;
  std::vector<LocalAddress> m_addresses;
  float s = 1.0f;
  bool m_sdl = false, m_context = false, m_backend_sdl = false, m_backend_renderer = false;
  bool m_leave = false, m_focus_chat = false;
  char m_chat[net::kMaxChatBytes + 1] = {};
  Uint64 m_last_frame = 0, m_copied_until = 0;
  int m_after_end = 0;
};

} // namespace

LobbyResult RunLobbyWindow(Netplay &netplay, const LobbyWindowOptions &options) {
  LobbyWindow window(netplay, options);
  return window.Open() ? window.Run() : LobbyResult::Error;
}

} // namespace gp7
