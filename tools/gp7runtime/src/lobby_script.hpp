// Drives the netplay lobby without a person (--netplay-lobby-script <file>), for tests:
// with --window the lobby window shows it, without one there is no window at all.
//
// One command per line ('#' starts a comment); each runs once the one before is done:
//   wait players <n> | wait ready | wait port <1-4> <nickname|nobody> | wait chat <text>
//   wait seconds <s>
//   ready on|off      say <text>      pads <1-4>
//   port <1-4> <nickname|nobody>      start          (host)
//   leave             shot <file.bmp> (the lobby window's picture)
// A wait that takes over 60 s, or a command that fails, ends the lobby with exit code 1.
#pragma once

#include <chrono>
#include <deque>
#include <filesystem>
#include <string>

#include "netplay.hpp"

namespace gp7 {

class LobbyScript {
public:
  bool Load(const std::filesystem::path &path, std::string *error);
  // Runs what can run now. `*shot`: a picture to take before the next call.
  void Step(Netplay &netplay, std::string *shot);
  bool Failed() const { return m_failed; }

private:
  enum class Outcome { Done, Wait, Error };
  Outcome Run(Netplay &netplay, const std::string &line, std::string *shot);
  std::deque<std::string> m_lines;
  std::chrono::steady_clock::time_point m_since{};
  bool m_failed = false;
};

enum class LobbyResult {
  Started,  // the party started: run the game with this Netplay
  Left,     // this player left (exit 0)
  Failed,   // Netplay::ExitCode() says why
  Error,    // no window, or the script failed (exit 1)
};

// The lobby without a window.
LobbyResult RunLobbyHeadless(Netplay &netplay, LobbyScript &script);

} // namespace gp7
