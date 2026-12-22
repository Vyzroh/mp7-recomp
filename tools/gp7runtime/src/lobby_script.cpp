// The scripted netplay lobby (lobby_script.hpp).
#include "lobby_script.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace gp7 {

bool LobbyScript::Load(const std::filesystem::path &path, std::string *error) {
  std::ifstream file(path);
  if (!file) {
    *error = "can't open the lobby script";
    return false;
  }
  for (std::string line; std::getline(file, line);) {
    if (const auto hash = line.find('#'); hash != std::string::npos)
      line.resize(hash);
    while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back())))
      line.pop_back();
    if (!line.empty())
      m_lines.push_back(line);
  }
  return true;
}

void LobbyScript::Step(Netplay &netplay, std::string *shot) {
  if (m_failed || (netplay.GetState() != Netplay::State::Lobby))
    return;
  const auto now = std::chrono::steady_clock::now();
  while (!m_lines.empty() && netplay.GetState() == Netplay::State::Lobby && shot->empty()) {
    if (m_since.time_since_epoch().count() == 0)
      m_since = now;
    Outcome outcome = Run(netplay, m_lines.front(), shot);
    if (outcome == Outcome::Wait) {
      if (now - m_since < std::chrono::seconds(60))
        return;
      outcome = Outcome::Error;
    }
    std::fprintf(stderr, "[lobby] %s: %s\n", outcome == Outcome::Done ? "done" : "FAILED", m_lines.front().c_str());
    m_lines.pop_front();
    m_since = {};
    if (outcome == Outcome::Error) {
      m_failed = true;
      netplay.Quit();
    }
  }
}

LobbyScript::Outcome LobbyScript::Run(Netplay &netplay, const std::string &line, std::string *shot) {
  std::istringstream in(line);
  std::string command, what;
  in >> command;
  const auto rest = [&in] {
    std::string text;
    std::getline(in >> std::ws, text);
    return text;
  };
  const auto result = [](bool ok) { return ok ? Outcome::Done : Outcome::Error; };
  const auto player = [&netplay](const std::string &name) {
    for (const net::Player &p : netplay.Lobby().players)
      if (p.nickname == name)
        return p.id;
    return name == "nobody" ? int{net::kNobody} : -1;
  };
  const auto &lobby = netplay.Lobby();
  if (command == "wait") {
    bool there = false;
    int number = 0;
    in >> what;
    if (what == "players") {
      in >> number;
      there = static_cast<int>(lobby.players.size()) == number;
    } else if (what == "ready") {
      there = std::all_of(lobby.players.begin(), lobby.players.end(), [](const net::Player &p) { return p.ready; });
    } else if (what == "port") {
      in >> number;
      if (number < 1 || number > net::kPorts)
        return Outcome::Error;
      there = lobby.owners[static_cast<std::size_t>(number - 1)] == player(rest());
    } else if (what == "chat") {
      const std::string text = rest();
      there = std::any_of(netplay.ChatLog().begin(), netplay.ChatLog().end(),
                          [&](const Netplay::ChatLine &chat) { return chat.text.find(text) != std::string::npos; });
    } else if (what == "seconds") {
      double seconds = 0;
      in >> seconds;
      there = std::chrono::steady_clock::now() - m_since >= std::chrono::duration<double>(seconds);
    } else {
      return Outcome::Error;
    }
    return there ? Outcome::Done : Outcome::Wait;
  }
  if (command == "ready") {
    in >> what;
    netplay.SetReady(what == "on");
    return result(what == "on" || what == "off");
  }
  if (command == "say")
    return result(netplay.Say(rest()));
  if (command == "pads") {
    int count = 0;
    in >> count;
    netplay.SetControllers(count);
    return result(count >= 1 && count <= net::kPorts);
  }
  if (command == "port") {
    int port = 0;
    in >> port;
    return result(netplay.AssignPort(port - 1, player(rest())));
  }
  if (command == "start")
    return result(netplay.StartParty());
  if (command == "leave") {
    netplay.Quit();
    return Outcome::Done;
  }
  if (command == "shot") {
    *shot = rest();
    return result(!shot->empty());
  }
  return Outcome::Error;
}

LobbyResult RunLobbyHeadless(Netplay &netplay, LobbyScript &script) {
  while (netplay.GetState() != Netplay::State::Playing && netplay.GetState() != Netplay::State::Failed) {
    netplay.Poll(20);
    std::string shot;  // there is no window to take one of
    script.Step(netplay, &shot);
  }
  if (netplay.GetState() == Netplay::State::Playing)
    return LobbyResult::Started;
  if (script.Failed())
    return LobbyResult::Error;
  return netplay.Cancelled() ? LobbyResult::Left : LobbyResult::Failed;
}

} // namespace gp7
