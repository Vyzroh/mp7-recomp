#pragma once

#include <cstdint>

namespace gp7 {

// Recomp Achievements (lib/RecompAchievements), the same calls as the runner
// (tools/mp7_run.cpp). Does nothing, and loads nothing, unless RL_SESSION (the launcher)
// or RL_ACH_TEST (the library's test mode) is set. Not used in netplay, as in the runner.
class Achievements {
public:
  Achievements() = default;
  ~Achievements() { Shutdown(); }
  Achievements(const Achievements &) = delete;
  Achievements &operator=(const Achievements &) = delete;

  // `ram`/`size`: the guest's MEM1 buffer. `casual`: a reason that makes the run casual
  // ("start-at"); null for none. `casual2`/`casual3`: extra reasons ("cheats", "randomizer").
  bool Start(const std::uint8_t *ram, std::uint32_t size, const char *casual,
             const char *casual2 = nullptr, const char *casual3 = nullptr);
  // Once per VI field, on the guest thread.
  void Frame();
  void MarkCasual(const char *reason);
  void Shutdown();
  bool Active() const { return m_active; }

private:
  bool m_active = false;
};

}  // namespace gp7
