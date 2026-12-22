// The netplay lobby window, in the settings window's look: players with ping, ports,
// chat, Ready, and Start Party for the host. Opens before the game's own window and
// closes when the party starts.
#pragma once

#include <string>

#include "lobby_script.hpp"

namespace gp7 {

struct LobbyWindowOptions {
  std::string version;  // for the invite
  std::string address;  // joiner: the host, as typed
  int port = 2626;
  LobbyScript *script = nullptr;  // drives it instead of a person
};

// `netplay` is open (Netplay::Open). Closing the window or Leave leaves the party. If it
// ends for another reason, the window shows that until the player closes it.
LobbyResult RunLobbyWindow(Netplay &netplay, const LobbyWindowOptions &options);

} // namespace gp7
