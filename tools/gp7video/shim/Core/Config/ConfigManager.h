// SPDX-License-Identifier: GPL-2.0-or-later
// Stand-in for Dolphin's SConfig: VideoCommon only asks for the game ID (shader cache file
// names, graphics mods, texture packs).
#pragma once

#include <string>
#include <utility>

class SConfig
{
public:
  static SConfig& GetInstance()
  {
    static SConfig config;
    return config;
  }

  const std::string& GetGameID() const { return m_game_id; }
  void SetGameID(std::string game_id) { m_game_id = std::move(game_id); }

private:
  std::string m_game_id = "GP7E01";
};
