// Mario Party 7 (GP7E01) GameCube Online Netplay Lobby & Session Manager.
// Uses Dolphin's ENet UDP NetPlay engine with proper GameCube SI pad mapping
// (m_pad_map / SetPadMapping) for 2-4 online/mixed-local players (and 8-player
// shared-controller mode).

#include "netplay_session.hpp"
#include "netplay_compatibility.hpp"

#include "Common/Crypto/SHA1.h"
#include "Core/Boot/Boot.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/NetplaySettings.h"
#include "Core/HW/SI/SI_Device.h"
#include "Core/NetPlay/NetPlayClient.h"
#include "Core/NetPlay/NetPlayServer.h"
#include "Core/PowerPC/PowerPC.h"
#include "UICommon/GameFile.h"
#include "UICommon/UICommon.h"
#include "runtime/dolphin_runtime_internal.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace moderngekko::frontend {
namespace {

constexpr const char *kKeyboardDevice = "DInput/0/Keyboard Mouse";

struct ControllerOption {
  std::string label;
  std::string device;
};

std::vector<ControllerOption> EnumerateLocalControllers() {
  std::vector<ControllerOption> result;
  std::unordered_map<std::string, int> device_ids;
  int count = 0;
  if (SDL_JoystickID *joystick_ids = SDL_GetJoysticks(&count)) {
    for (int i = 0; i < count; ++i) {
      const SDL_JoystickID joystick_id = joystick_ids[i];
      if (!SDL_IsGamepad(joystick_id))
        continue;
      const char *name_value = SDL_GetGamepadNameForID(joystick_id);
      const std::string name =
          name_value && *name_value ? name_value : "Unknown Controller";
      const int device_id = device_ids[name]++;
      result.push_back({device_id == 0
                            ? name
                            : name + " (" + std::to_string(device_id + 1) + ")",
                        "SDL/" + std::to_string(device_id) + "/" + name});
    }
    SDL_free(joystick_ids);
  }
#if defined(_WIN32)
  result.push_back({"Keyboard (WASD/Arrows + Z/X/Enter)", kKeyboardDevice});
#endif
  return result;
}

bool WriteMultiControllerGCPadIni(const fs::path &user_directory,
                                  std::span<const std::string> controllers,
                                  std::string *error) {
  if (controllers.empty() || controllers.size() > 4) {
    if (error)
      *error = "select between 1 and 4 local controllers";
    return false;
  }
  const fs::path dest = user_directory / "Config" / "GCPadNew.ini";
  std::error_code ec;
  fs::create_directories(dest.parent_path(), ec);
  if (ec) {
    if (error)
      *error = "cannot create Config directory: " + ec.message();
    return false;
  }
  std::ofstream out(dest, std::ios::trunc);
  if (!out) {
    if (error)
      *error = "cannot write " + dest.string();
    return false;
  }
  for (std::size_t i = 0; i < 4; ++i) {
    out << "[GCPad" << (i + 1) << "]\n";
    if (i >= controllers.size())
      continue;
    out << "Device = " << controllers[i] << '\n';
    if (controllers[i] == kKeyboardDevice) {
      out << "Buttons/A = Z\n"
             "Buttons/B = X\n"
             "Buttons/X = C\n"
             "Buttons/Y = V\n"
             "Buttons/Z = LSHIFT\n"
             "Buttons/Start = RETURN\n"
             "Main Stick/Up = W | UP\n"
             "Main Stick/Down = S | DOWN\n"
             "Main Stick/Left = A | LEFT\n"
             "Main Stick/Right = D | RIGHT\n"
             "Main Stick/Calibration = 100.00\n"
             "C-Stick/Up = I\n"
             "C-Stick/Down = K\n"
             "C-Stick/Left = J\n"
             "C-Stick/Right = L\n"
             "C-Stick/Calibration = 100.00\n"
             "Triggers/L = Q\n"
             "Triggers/R = E\n"
             "Triggers/L-Analog = Q\n"
             "Triggers/R-Analog = E\n"
             "D-Pad/Up = T\n"
             "D-Pad/Down = G\n"
             "D-Pad/Left = F\n"
             "D-Pad/Right = H\n"
             "Microphone/Button = M | SPACE\n";
    } else {
      out << "Buttons/A = `Button A`\n"
             "Buttons/B = `Button B`\n"
             "Buttons/X = `Button X`\n"
             "Buttons/Y = `Button Y`\n"
             "Buttons/Z = `Shoulder R`\n"
             "Buttons/Start = Start\n"
             "Main Stick/Up = `Left Y+`\n"
             "Main Stick/Down = `Left Y-`\n"
             "Main Stick/Left = `Left X-`\n"
             "Main Stick/Right = `Left X+`\n"
             "Main Stick/Calibration = 100.00\n"
             "C-Stick/Up = `Right Y+`\n"
             "C-Stick/Down = `Right Y-`\n"
             "C-Stick/Left = `Right X-`\n"
             "C-Stick/Right = `Right X+`\n"
             "C-Stick/Calibration = 100.00\n"
             "Triggers/L = `Trigger L`\n"
             "Triggers/R = `Trigger R`\n"
             "Triggers/L-Analog = `Trigger L`\n"
             "Triggers/R-Analog = `Trigger R`\n"
             "D-Pad/Up = `Pad N`\n"
             "D-Pad/Down = `Pad S`\n"
             "D-Pad/Left = `Pad W`\n"
             "D-Pad/Right = `Pad E`\n"
             "Rumble/Motor = `Motor L` | `Motor R`\n"
             "Microphone/Button = Back | `Shoulder L`\n";
    }
  }
  return true;
}

void SyncGameCubePadMapFromServer(NetPlay::NetPlayServer *server,
                                  NetPlay::PadMappingArray &last_synced) {
  if (!server)
    return;
  // RecompCore's NetPlayServer::SetControllerCount assigns slots into
  // m_wiimote_map. Mirror that assignment into m_pad_map so Dolphin's
  // GameCube SI controller netplay routes all 4 ports cleanly.
  const NetPlay::PadMappingArray desired = server->GetWiimoteMapping();
  if (desired != last_synced) {
    server->SetPadMapping(desired);
    last_synced = desired;
  }
}

class Mp7SessionUI final : public NetPlay::NetPlayUI {
public:
  explicit Mp7SessionUI(std::shared_ptr<UICommon::GameFile> game)
      : m_game(std::move(game)) {}

  void SetClient(NetPlay::NetPlayClient *client) {
    std::lock_guard lock(m_mutex);
    m_client = client;
  }

  void SetHosting(bool hosting) {
    std::lock_guard lock(m_mutex);
    m_hosting = hosting;
  }

  void SetRuntime(Runtime *runtime) {
    std::lock_guard lock(m_mutex);
    m_runtime = runtime;
  }

  bool TakeStartRequest() { return m_start_requested.exchange(false); }

  std::unique_ptr<BootSessionData> TakeBootData() {
    std::lock_guard lock(m_mutex);
    return std::move(m_boot_data);
  }

  std::string Error() {
    std::lock_guard lock(m_mutex);
    return m_error;
  }

  std::vector<std::string> ChatLog() {
    std::lock_guard lock(m_mutex);
    return m_chat;
  }

  u32 BufferSize() const { return m_buffer_size.load(); }
  bool ConnectionLost() const { return m_connection_lost.load(); }

  void ClearReadyState() {
    if (m_client)
      m_client->SetReady(false);
  }

  void BootGame(const std::string &,
                std::unique_ptr<BootSessionData> boot_session_data) override {
    std::lock_guard lock(m_mutex);
    m_boot_data = std::move(boot_session_data);
  }

  void StopGame() override {
    std::lock_guard lock(m_mutex);
    if (m_runtime)
      m_runtime->RequestStop();
  }

  bool IsHosting() const override { return m_hosting; }
  void Update() override {}

  void AppendChat(const std::string &msg) override {
    std::lock_guard lock(m_mutex);
    m_chat.push_back(msg);
    if (m_chat.size() > 64)
      m_chat.erase(m_chat.begin());
  }

  void OnMsgChangeGame(const NetPlay::SyncIdentifier &,
                       const std::string &name) override {
    AppendChat("Game set to: " + name);
  }

  void OnMsgChangeGBARom(int, const NetPlay::GBAConfig &) override {}
  void OnMsgStartGame() override { m_start_requested = true; }
  void OnMsgStopGame() override { StopGame(); }
  void OnMsgPowerButton() override { StopGame(); }

  void OnPlayerConnect(const std::string &player) override {
    AppendChat(player + " joined the party");
  }

  void OnPlayerDisconnect(const std::string &player) override {
    AppendChat(player + " left the party");
  }

  void OnPadBufferChanged(u32 buffer) override { m_buffer_size = buffer; }
  void OnHostInputAuthorityChanged(bool) override {}
  void OnDesync(u32 frame, const std::string &player) override {
    std::lock_guard lock(m_mutex);
    m_error = "Desync detected at frame " + std::to_string(frame) + " (" +
              player + ")";
    m_chat.push_back(m_error);
    std::cerr << "[mp7-netplay] " << m_error << '\n';
  }

  void OnConnectionLost() override {
    m_connection_lost = true;
    std::lock_guard lock(m_mutex);
    m_error = "Connection to Netplay host was lost.";
    if (m_runtime)
      m_runtime->RequestStop();
  }

  void OnConnectionError(const std::string &message) override {
    std::lock_guard lock(m_mutex);
    m_error = message;
  }

  void OnTraversalError(Common::TraversalClient::FailureReason) override {}
  void OnTraversalStateChanged(Common::TraversalClient::State) override {}
  void OnGameStartAborted() override { AppendChat("Game start aborted."); }
  void OnGolferChanged(bool, const std::string &) override {}
  void OnTtlDetermined(u8) override {}
  bool IsRecording() override { return false; }

  std::shared_ptr<const UICommon::GameFile>
  FindGameFile(const NetPlay::SyncIdentifier &sync_identifier,
               NetPlay::SyncIdentifierComparison *found) override {
    if (!m_game) {
      if (found)
        *found = NetPlay::SyncIdentifierComparison::DifferentGame;
      return nullptr;
    }
    const auto comparison = m_game->CompareSyncIdentifier(sync_identifier);
    if (found)
      *found = comparison;
    return comparison == NetPlay::SyncIdentifierComparison::SameGame ? m_game
                                                                     : nullptr;
  }

  std::string FindGBARomPath(const std::array<u8, 20> &, std::string_view,
                             int) override {
    return {};
  }

  void ShowGameDigestDialog(const std::string &) override {}
  void SetGameDigestProgress(int, int) override {}
  void SetGameDigestResult(int, const std::string &) override {}
  void AbortGameDigest() override {}
  void OnIndexAdded(bool, std::string) override {}
  void OnIndexRefreshFailed(std::string) override {}
  void ShowChunkedProgressDialog(const std::string &, u64,
                                 std::span<const int>) override {}
  void HideChunkedProgressDialog() override {}
  void SetChunkedProgress(int, u64) override {}
  void SetHostWiiSyncData(std::vector<u64>, std::string) override {}

private:
  std::shared_ptr<UICommon::GameFile> m_game;
  mutable std::mutex m_mutex;
  NetPlay::NetPlayClient *m_client = nullptr;
  Runtime *m_runtime = nullptr;
  bool m_hosting = false;
  std::atomic<bool> m_start_requested{false};
  std::atomic<bool> m_connection_lost{false};
  std::atomic<u32> m_buffer_size{5};
  std::unique_ptr<BootSessionData> m_boot_data;
  std::string m_error;
  std::vector<std::string> m_chat;
};

class Mp7LobbyWindow {
public:
  bool Open(WindowSystem window_system) {
#if defined(__linux__)
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER,
                window_system == WindowSystem::Wayland ? "wayland" : "x11");
#endif
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | SDL_INIT_JOYSTICK))
      return false;
    const float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
    m_window = SDL_CreateWindow(
        "Mario Party 7 — Online Netplay Lobby", static_cast<int>(860 * scale),
        static_cast<int>(640 * scale),
        SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!m_window)
      return false;
    m_renderer = SDL_CreateRenderer(m_window, "vulkan");
    if (!m_renderer)
      m_renderer = SDL_CreateRenderer(m_window, nullptr);
    if (!m_renderer)
      return false;
    SDL_SetRenderVSync(m_renderer, 1);
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = nullptr;
    ImGui::StyleColorsDark();
    ImGui::GetStyle().ScaleAllSizes(scale);
    ImGui::GetStyle().FontScaleDpi = scale;
    ImGui_ImplSDL3_InitForSDLRenderer(m_window, m_renderer);
    ImGui_ImplSDLRenderer3_Init(m_renderer);
    m_open = true;
    return true;
  }

  ~Mp7LobbyWindow() { Close(); }

  void Close() {
    if (!m_open)
      return;
    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(m_renderer);
    SDL_DestroyWindow(m_window);
    SDL_Quit();
    m_renderer = nullptr;
    m_window = nullptr;
    m_open = false;
  }

  bool Frame() {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
      ImGui_ImplSDL3_ProcessEvent(&event);
      if (event.type == SDL_EVENT_QUIT ||
          event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
        return false;
    }
    ImGui_ImplSDLRenderer3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    return true;
  }

  void Present() {
    ImGui::Render();
    const ImGuiIO &io = ImGui::GetIO();
    SDL_SetRenderScale(m_renderer, io.DisplayFramebufferScale.x,
                       io.DisplayFramebufferScale.y);
    SDL_SetRenderDrawColor(m_renderer, 18, 22, 34, 255);
    SDL_RenderClear(m_renderer);
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), m_renderer);
    SDL_RenderPresent(m_renderer);
  }

private:
  SDL_Window *m_window = nullptr;
  SDL_Renderer *m_renderer = nullptr;
  bool m_open = false;
};

bool RunHeadlessAutoStartLobby(RuntimeConfig &runtime_config, Mp7SessionUI &ui,
                               NetPlay::NetPlayClient &client,
                               NetPlay::NetPlayServer *server) {
  NetPlay::PadMappingArray last_synced{};
  bool started = false;
  auto last_log = std::chrono::steady_clock::now() - std::chrono::seconds(5);
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(20);

  while (std::chrono::steady_clock::now() < deadline && !ui.ConnectionLost()) {
    SyncGameCubePadMapFromServer(server, last_synced);
    const auto players = client.GetPlayersSnapshot();
    const auto local_it =
        std::ranges::find_if(players, [&](const NetPlay::Player &p) {
          return client.IsLocalPlayer(p.pid);
        });
    if (local_it != players.end() && !local_it->ready &&
        local_it->game_status == NetPlay::SyncIdentifierComparison::SameGame) {
      client.SetReady(true);
    }

    const auto now = std::chrono::steady_clock::now();
    if (now - last_log >= std::chrono::seconds(2)) {
      last_log = now;
      std::cerr << "[mp7-netplay] lobby players=" << players.size();
      for (const auto &p : players) {
        std::cerr << " [" << p.name << " pid=" << static_cast<int>(p.pid)
                  << " ctrls=" << static_cast<int>(p.controller_count)
                  << " ready=" << (p.ready ? 1 : 0)
                  << " game=" << static_cast<int>(p.game_status) << "]";
      }
      if (server)
        std::cerr << " can_start=" << (server->CanStart() ? 1 : 0);
      std::cerr << '\n';
    }

    if (server && !started && server->CanStart()) {
      SyncGameCubePadMapFromServer(server, last_synced);
      const auto pad_map = server->GetPadMapping();
      std::cerr << "[mp7-netplay] host starting session pad_map="
                << static_cast<int>(pad_map[0]) << ','
                << static_cast<int>(pad_map[1]) << ','
                << static_cast<int>(pad_map[2]) << ','
                << static_cast<int>(pad_map[3]) << '\n';
      server->RequestStartGame();
      started = true;
    }
    if (ui.TakeStartRequest()) {
      const auto pad_map = client.GetPadMapping();
      std::cerr << "[mp7-netplay] client booting lockstep pad_map="
                << static_cast<int>(pad_map[0]) << ','
                << static_cast<int>(pad_map[1]) << ','
                << static_cast<int>(pad_map[2]) << ','
                << static_cast<int>(pad_map[3]) << '\n';
      client.StartGame(runtime_config.game_root.string() + "/sys/main.dol");
    }
    if (auto boot_data = ui.TakeBootData()) {
      detail::SetBootSessionData(std::move(boot_data));
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  return false;
}

bool RunInteractiveLobby(RuntimeConfig &runtime_config,
                         ConfigResult &frontend_config, NetplayOptions &options,
                         Mp7SessionUI &ui, NetPlay::NetPlayClient &client,
                         NetPlay::NetPlayServer *server) {
  Mp7LobbyWindow window;
  if (!window.Open(runtime_config.window_system))
    return false;

  std::vector<ControllerOption> available = EnumerateLocalControllers();
  auto last_refresh = std::chrono::steady_clock::now();
  NetPlay::PadMappingArray last_synced{};
  std::array<char, 256> chat_input{};
  bool running = true;

  while (running) {
    if (!window.Frame())
      break;

    SyncGameCubePadMapFromServer(server, last_synced);

    const auto now = std::chrono::steady_clock::now();
    if (now - last_refresh >= std::chrono::seconds(1)) {
      available = EnumerateLocalControllers();
      last_refresh = now;
    }

    const std::vector<NetPlay::Player> players = client.GetPlayersSnapshot();
    const NetPlay::PadMappingArray pad_mapping = client.GetPadMapping();
    const u8 assigned = client.GetAssignedControllerCount();
    if (assigned > 0 && options.controllers.size() > assigned) {
      options.controllers.resize(assigned);
      frontend_config.controllers = options.controllers;
      frontend_config.controller = options.controllers.front();
      std::string ignored;
      SaveConfig(runtime_config.user_directory, frontend_config, &ignored);
    }

    if (ui.TakeStartRequest())
      client.StartGame(runtime_config.game_root.string() + "/sys/main.dol");
    if (auto boot_data = ui.TakeBootData()) {
      detail::SetBootSessionData(std::move(boot_data));
      window.Close();
      return true;
    }

    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::Begin("Mario Party 7 Netplay", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings);

    ImGui::TextUnformatted(
        server ? "Hosting Mario Party 7 Online Party (Direct-IP UDP)"
               : "Connected to Mario Party 7 Online Party");
    if (server) {
      ImGui::Text("UDP Port: %u  (forward UDP %u or use LAN/Tailscale/ZeroTier)",
                  server->GetPort(), server->GetPort());
      for (const std::string &iface : server->GetInterfaceSet())
        ImGui::Text("  %s: %s", iface.c_str(),
                    server->GetInterfaceHost(iface).c_str());
    } else {
      ImGui::Text("Host: %s:%u", options.address.c_str(), options.port);
    }
    ImGui::Text("Input Buffer: %u frames%s", ui.BufferSize(),
                server && options.buffer == "auto" ? " (auto)" : "");
    ImGui::Separator();

    if (ImGui::BeginTable("players", 5,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
      ImGui::TableSetupColumn("Player");
      ImGui::TableSetupColumn("Ping");
      ImGui::TableSetupColumn("GameCube Ports");
      ImGui::TableSetupColumn("Game");
      ImGui::TableSetupColumn("Ready");
      ImGui::TableHeadersRow();
      for (const NetPlay::Player &player : players) {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextUnformatted(player.name.c_str());
        ImGui::TableSetColumnIndex(1);
        ImGui::Text("%u ms", player.ping);
        ImGui::TableSetColumnIndex(2);
        std::string slots;
        for (std::size_t i = 0; i < pad_mapping.size(); ++i) {
          if (pad_mapping[i] != player.pid)
            continue;
          if (!slots.empty())
            slots += ", ";
          slots += "Port " + std::to_string(i + 1);
        }
        ImGui::TextUnformatted(slots.empty() ? "Pending" : slots.c_str());
        ImGui::TableSetColumnIndex(3);
        ImGui::TextUnformatted(
            player.game_status == NetPlay::SyncIdentifierComparison::SameGame
                ? "Match"
                : "Mismatch");
        ImGui::TableSetColumnIndex(4);
        ImGui::TextUnformatted(player.ready ? "Ready" : "Not ready");
      }
      ImGui::EndTable();
    }

    ImGui::Spacing();
    ImGui::TextUnformatted(
        "Local GameCube Controllers (1-4; supports 8-Player shared mode):");
    std::size_t total_assigned = 0;
    for (const NetPlay::Player &player : players)
      total_assigned += player.controller_count;
    const std::size_t local_limit =
        std::min<std::size_t>(4, assigned + 4 - total_assigned);
    for (const ControllerOption &controller : available) {
      bool selected =
          std::ranges::contains(options.controllers, controller.device);
      ImGui::BeginDisabled(!selected &&
                           options.controllers.size() >= local_limit);
      if (ImGui::Checkbox(controller.label.c_str(), &selected)) {
        if (selected)
          options.controllers.push_back(controller.device);
        else if (options.controllers.size() > 1)
          std::erase(options.controllers, controller.device);
        frontend_config.controllers = options.controllers;
        frontend_config.controller = options.controllers.front();
        std::string err;
        if (WriteMultiControllerGCPadIni(runtime_config.user_directory,
                                         options.controllers, &err) &&
            SaveConfig(runtime_config.user_directory, frontend_config, &err)) {
          client.SetLocalControllerCount(
              static_cast<u8>(options.controllers.size()));
          client.SetReady(false);
        }
      }
      ImGui::EndDisabled();
    }

    ImGui::Spacing();
    const auto local_player =
        std::ranges::find_if(players, [&](const NetPlay::Player &player) {
          return client.IsLocalPlayer(player.pid);
        });
    const bool local_ready =
        local_player != players.end() && local_player->ready;
    if (ImGui::Button(local_ready ? "Not Ready" : "Ready", ImVec2(140, 38)))
      client.SetReady(!local_ready);

    if (server) {
      ImGui::SameLine();
      const bool can_start = server->CanStart();
      ImGui::BeginDisabled(!can_start);
      if (ImGui::Button("Start Party", ImVec2(160, 38))) {
        SyncGameCubePadMapFromServer(server, last_synced);
        server->RequestStartGame();
      }
      ImGui::EndDisabled();
      if (!can_start)
        ImGui::TextDisabled(
            "At least 2 controller ports and all players Ready required");
    }

    ImGui::Separator();
    ImGui::TextUnformatted("Lobby Chat");
    ImGui::BeginChild("chat_log", ImVec2(0, 120), ImGuiChildFlags_Borders);
    for (const std::string &line : ui.ChatLog())
      ImGui::TextWrapped("%s", line.c_str());
    ImGui::EndChild();

    bool send_chat = ImGui::InputText(
        "##chat", chat_input.data(), chat_input.size(),
        ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if (ImGui::Button("Send") || send_chat) {
      if (chat_input[0] != '\0') {
        client.SendChatMessage(chat_input.data());
        chat_input[0] = '\0';
      }
    }

    const std::string error = ui.Error();
    if (!error.empty())
      ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.3f, 1.0f), "%s", error.c_str());

    ImGui::End();
    window.Present();

    if (ui.ConnectionLost())
      running = false;
  }
  return false;
}

} // namespace

int RunNetplayLobby(RuntimeConfig runtime_config, ConfigResult frontend_config,
                    NetplayOptions options) {
  if (options.controllers.empty())
    return static_cast<int>(NetplayExitCode::InvalidConfiguration);

  std::string pad_err;
  if (!WriteMultiControllerGCPadIni(runtime_config.user_directory,
                                    options.controllers, &pad_err)) {
    std::cerr << "netplay: " << pad_err << '\n';
    return static_cast<int>(NetplayExitCode::InvalidConfiguration);
  }

  std::cerr << "netplay: initializing GameCube Netplay services\n";
  UICommon::SetUserDirectory(runtime_config.user_directory.string());
  UICommon::Init();
  detail::SetExternalUICommon(true);

  Config::SetBase(Config::MAIN_CPU_THREAD, true);
  const bool has_static_module =
      runtime_config.module.kind != ModuleSource::Kind::None;
  Config::SetBase(Config::MAIN_CPU_CORE,
                  has_static_module ? PowerPC::CPUCore::StaticRecomp
                                    : PowerPC::CPUCore::JIT64);
  for (int i = 0; i < 4; ++i)
    Config::SetBase(Config::GetInfoForSIDevice(i),
                    SerialInterface::SIDEVICE_GC_CONTROLLER);
  Config::SetBase(Config::NETPLAY_SAVEDATA_LOAD, true);
  Config::SetBase(Config::NETPLAY_SAVEDATA_WRITE, true);
  Config::SetBase(Config::NETPLAY_SAVEDATA_SYNC_ALL_WII, false);
  Config::SetBase(Config::NETPLAY_SYNC_CODES, false);
  Config::SetBase(Config::NETPLAY_STRICT_SETTINGS_SYNC, true);
  Config::SetBase(Config::NETPLAY_NETWORK_MODE, std::string("fixeddelay"));
  Config::SetBase(Config::NETPLAY_USE_INDEX, false);

  auto game = std::make_shared<UICommon::GameFile>(
      (runtime_config.game_root / "sys/main.dol").string());
  if (!game->IsValid()) {
    detail::SetExternalUICommon(false);
    UICommon::Shutdown();
    return static_cast<int>(NetplayExitCode::InvalidConfiguration);
  }

  const GameInspectResult inspected = InspectGame(runtime_config.game_root);
  if (!inspected) {
    detail::SetExternalUICommon(false);
    UICommon::Shutdown();
    return static_cast<int>(NetplayExitCode::InvalidConfiguration);
  }
  const std::string fingerprint =
      CompatibilityFingerprint(runtime_config, *inspected.metadata);
  // Both players print the same value when the handshake can succeed.
  std::cerr << "netplay: compatibility fingerprint "
            << Common::SHA1::DigestToString(Common::SHA1::CalculateDigest(fingerprint))
            << '\n';
  NetPlay::SetCompatibilityFingerprint(fingerprint);

  Mp7SessionUI ui(game);
  const NetPlay::NetTraversalConfig direct{};
  std::unique_ptr<NetPlay::NetPlayServer> server;
  std::unique_ptr<NetPlay::NetPlayClient> client;
  if (options.role == NetplayRole::Host) {
    std::cerr << "netplay: hosting Mario Party 7 on UDP port " << options.port
              << '\n';
    ui.SetHosting(true);
    server = std::make_unique<NetPlay::NetPlayServer>(options.port, false, &ui,
                                                      direct);
    if (!server->is_connected) {
      server.reset();
      detail::SetExternalUICommon(false);
      UICommon::Shutdown();
      return static_cast<int>(NetplayExitCode::Failed);
    }
    server->SetHostInputAuthority(false);
    server->SetAdaptiveBuffer(options.buffer == "auto");
    if (options.buffer != "auto")
      server->AdjustPadBufferSize(
          static_cast<unsigned int>(std::stoul(options.buffer)));
    server->ChangeGame(game->GetSyncIdentifier(),
                       inspected.metadata->game_name);
    client = std::make_unique<NetPlay::NetPlayClient>(
        "127.0.0.1", server->GetPort(), &ui, options.nickname, direct,
        static_cast<u8>(options.controllers.size()));
  } else {
    std::cerr << "netplay: connecting to " << options.address << ':'
              << options.port << '\n';
    client = std::make_unique<NetPlay::NetPlayClient>(
        options.address, options.port, &ui, options.nickname, direct,
        static_cast<u8>(options.controllers.size()));
  }

  if (!client->IsConnected()) {
    const NetPlay::ConnectionError connection_error =
        client->GetConnectionError();
    const std::string error = ui.Error();
    if (!error.empty())
      std::cerr << "netplay: " << error << '\n';
    client.reset();
    server.reset();
    detail::SetExternalUICommon(false);
    UICommon::Shutdown();
    switch (connection_error) {
    case NetPlay::ConnectionError::VersionMismatch:
      return static_cast<int>(NetplayExitCode::VersionMismatch);
    case NetPlay::ConnectionError::CompatibilityMismatch:
      return static_cast<int>(NetplayExitCode::CompatibilityMismatch);
    case NetPlay::ConnectionError::RoomFull:
      return static_cast<int>(NetplayExitCode::RoomFull);
    case NetPlay::ConnectionError::GameRunning:
      return static_cast<int>(NetplayExitCode::GameRunning);
    case NetPlay::ConnectionError::ServerFull:
      return static_cast<int>(NetplayExitCode::ServerFull);
    case NetPlay::ConnectionError::NameTooLong:
      return static_cast<int>(NetplayExitCode::NicknameRejected);
    case NetPlay::ConnectionError::NoError:
      return static_cast<int>(NetplayExitCode::HostUnavailable);
    }
  }
  ui.SetClient(client.get());

  const bool auto_start = std::getenv("MP7_NETPLAY_AUTO_START") != nullptr;
  int result = 0;
  bool remain = true;
  while (remain) {
    const bool boot =
        auto_start
            ? RunHeadlessAutoStartLobby(runtime_config, ui, *client,
                                        server.get())
            : RunInteractiveLobby(runtime_config, frontend_config, options, ui,
                                  *client, server.get());
    if (!boot)
      break;

    auto created = Runtime::Create(runtime_config);
    if (!created) {
      std::cerr << "netplay: runtime init failed: " << created.error->message
                << '\n';
      result = 1;
      break;
    }
    ui.SetRuntime(created.runtime.get());
    if (options.on_runtime_created)
      options.on_runtime_created();
    const RuntimeRunResult run_result = created.runtime->Run();
    ui.SetRuntime(nullptr);
    client->Stop();
    client->StopGame();
    created.runtime.reset();
    ui.ClearReadyState();
    if (run_result.error)
      result = 1;
    if (auto_start)
      break;
    remain = !ui.ConnectionLost();
  }

  client.reset();
  server.reset();
  detail::SetExternalUICommon(false);
  UICommon::Shutdown();
  return result;
}

int RunNetplayMenu(RuntimeConfig runtime_config, ConfigResult frontend_config) {
  std::array<char, 64> nickname_buf{};
  std::array<char, 128> address_buf{};
  std::snprintf(nickname_buf.data(), nickname_buf.size(), "%s",
                frontend_config.netplay_nickname.empty()
                    ? "Player"
                    : frontend_config.netplay_nickname.c_str());
  std::snprintf(address_buf.data(), address_buf.size(), "%s",
                frontend_config.netplay_address.empty()
                    ? "127.0.0.1"
                    : frontend_config.netplay_address.c_str());
  int port = frontend_config.netplay_port > 0 ? frontend_config.netplay_port
                                              : 2626;
  const char *buffer_choices[] = {"auto", "2", "4", "6", "8", "10", "12"};
  int buffer_idx = 0;
  for (int i = 0; i < 7; ++i) {
    if (frontend_config.netplay_buffer == buffer_choices[i]) {
      buffer_idx = i;
      break;
    }
  }

  std::optional<NetplayRole> chosen_role;
  std::vector<std::string> chosen_controllers;
  std::string status_error;

  {
    Mp7LobbyWindow window;
    if (!window.Open(runtime_config.window_system)) {
      std::cerr << "netplay: failed to open multiplayer menu window\n";
      return 1;
    }

    std::vector<ControllerOption> available = EnumerateLocalControllers();
    if (!available.empty())
      chosen_controllers.push_back(available.front().device);
    else
      chosen_controllers.push_back(kKeyboardDevice);

    auto last_refresh = std::chrono::steady_clock::now();
    while (window.Frame()) {
      const auto now = std::chrono::steady_clock::now();
      if (now - last_refresh >= std::chrono::seconds(1)) {
        available = EnumerateLocalControllers();
        last_refresh = now;
      }

      const ImGuiViewport *viewport = ImGui::GetMainViewport();
      ImGui::SetNextWindowPos(viewport->WorkPos);
      ImGui::SetNextWindowSize(viewport->WorkSize);
      ImGui::Begin("Mario Party 7 — Online Multiplayer", nullptr,
                   ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                       ImGuiWindowFlags_NoSavedSettings);

      ImGui::TextUnformatted("Mario Party 7 — Online Netplay (Direct-IP UDP)");
      ImGui::TextDisabled(
          "Host or join a 2-4 port party (supports up to 8 players in shared-controller mode).");
      ImGui::Separator();
      ImGui::Spacing();

      ImGui::InputText("Nickname", nickname_buf.data(), nickname_buf.size());
      ImGui::InputInt("UDP Port", &port);
      port = std::clamp(port, 1, 65535);
      ImGui::Combo("Input Buffer", &buffer_idx, buffer_choices, 7);

      ImGui::Spacing();
      ImGui::Separator();
      ImGui::TextUnformatted("Local Controllers to Bring Into Party (1-4):");
      for (const ControllerOption &opt : available) {
        bool selected =
            std::ranges::contains(chosen_controllers, opt.device);
        ImGui::BeginDisabled(!selected && chosen_controllers.size() >= 4);
        if (ImGui::Checkbox(opt.label.c_str(), &selected)) {
          if (selected)
            chosen_controllers.push_back(opt.device);
          else if (chosen_controllers.size() > 1)
            std::erase(chosen_controllers, opt.device);
        }
        ImGui::EndDisabled();
      }

      ImGui::Spacing();
      ImGui::Separator();
      ImGui::TextUnformatted("Host a New Online Party");
      ImGui::TextDisabled(
          "Forward UDP port %d on your router, or connect with friends over LAN / Tailscale / ZeroTier.",
          port);
      if (ImGui::Button("Host Online Party", ImVec2(220, 42))) {
        chosen_role = NetplayRole::Host;
        break;
      }

      ImGui::Spacing();
      ImGui::Separator();
      ImGui::TextUnformatted("Join a Friend's Party");
      ImGui::InputText("Host IP / Address", address_buf.data(),
                       address_buf.size());
      if (ImGui::Button("Join Online Party", ImVec2(220, 42))) {
        if (address_buf[0] == '\0') {
          status_error = "Enter the host's IP address before joining.";
        } else {
          chosen_role = NetplayRole::Join;
          break;
        }
      }

      if (!status_error.empty()) {
        ImGui::Spacing();
        ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.3f, 1.0f), "%s",
                           status_error.c_str());
      }

      ImGui::End();
      window.Present();
    }
    window.Close();
  }

  if (!chosen_role)
    return 0;

  NetplayOptions options;
  options.role = *chosen_role;
  options.address =
      address_buf[0] != '\0' ? std::string(address_buf.data()) : "127.0.0.1";
  options.port = static_cast<std::uint16_t>(port);
  options.nickname =
      nickname_buf[0] != '\0' ? std::string(nickname_buf.data()) : "Player";
  options.buffer = buffer_choices[buffer_idx];
  options.controllers = std::move(chosen_controllers);

  frontend_config.netplay_address = options.address;
  frontend_config.netplay_port = options.port;
  frontend_config.netplay_nickname = options.nickname;
  frontend_config.netplay_buffer = options.buffer;
  frontend_config.controllers = options.controllers;
  frontend_config.controller = options.controllers.front();
  std::string save_err;
  SaveConfig(runtime_config.user_directory, frontend_config, &save_err);

  return RunNetplayLobby(std::move(runtime_config), std::move(frontend_config),
                         std::move(options));
}

} // namespace moderngekko::frontend
