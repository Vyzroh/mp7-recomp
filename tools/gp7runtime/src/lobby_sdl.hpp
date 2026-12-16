// The netplay lobby of the native host (--netplay-menu): a small SDL3 window where the
// player picks host or join, the address, the port, a nickname and the input buffer.
// Keyboard: Up/Down (or Tab) pick a row, Left/Right change a choice, type into text rows
// (Backspace deletes), Enter starts, Esc cancels. Gamepad: D-pad, A starts, B cancels.
// It only chooses; the host then runs the same netplay path as --netplay-host/--netplay-join.
#pragma once

#include <string>

namespace gp7 {

struct LobbyChoice {
  bool host = false;
  std::string address = "127.0.0.1";  // join: the host's address
  int port = 2626;
  std::string nickname = "Player";
  std::string buffer = "auto";  // "auto" or frames (netplay_config.hpp)
};

// Shows the lobby, starting from `choice`. True once the player chose (the answer is in
// `choice`); false if they cancelled or closed the window, or SDL can't open one (then a
// line on stderr and *failed is true).
bool RunLobby(LobbyChoice *choice, bool *failed);

} // namespace gp7
