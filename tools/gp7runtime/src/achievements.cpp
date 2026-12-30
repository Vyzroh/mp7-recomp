#include "achievements.hpp"

#include <cstdlib>
#include <cstring>

#include <rl_achievements.h>

#ifndef MP7_RECOMP_VERSION
#define MP7_RECOMP_VERSION "dev"
#endif

namespace gp7 {
namespace {

const std::uint8_t *s_ram = nullptr;
std::uint32_t s_ram_size = 0;

// The runner's ReadGameCubeRam: the address's low 29 bits are the physical address
// (so 0x80xxxxxx and 0xC0xxxxxx both work), MEM1 holds the guest's big-endian bytes
// as they are, and a read that doesn't fit gives 0.
std::uint32_t ReadGuestRam(std::uint32_t address, std::uint8_t *buffer, std::uint32_t num_bytes, void *) {
  if (!buffer || num_bytes == 0 || !s_ram || s_ram_size == 0)
    return 0;
  const std::uint32_t phys = address & 0x1FFFFFFFu;
  if (phys >= s_ram_size || num_bytes > s_ram_size - phys)
    return 0;
  std::memcpy(buffer, s_ram + phys, num_bytes);
  return num_bytes;
}

}  // namespace

bool Achievements::Start(const std::uint8_t *ram, std::uint32_t size, const char *casual,
                         const char *casual2, const char *casual3) {
  const char *session = std::getenv("RL_SESSION");
  const char *test = std::getenv("RL_ACH_TEST");
  if ((!session || !*session) && (!test || !*test))
    return false;  // nothing is initialised: no files, no threads, no output
  s_ram = ram;
  s_ram_size = size;
  rl_ach_set_info("mp7-recomp", MP7_RECOMP_VERSION);
  rl_ach_init("gc", ReadGuestRam, nullptr);
  if (casual)
    rl_ach_casual(casual);
  if (casual2)
    rl_ach_casual(casual2);
  if (casual3)
    rl_ach_casual(casual3);
  m_active = true;
  return true;
}

void Achievements::Frame() {
  if (m_active)
    rl_ach_frame();
}

void Achievements::MarkCasual(const char *reason) {
  if (m_active && reason)
    rl_ach_casual(reason);
}

void Achievements::Shutdown() {
  if (!m_active)
    return;
  m_active = false;
  rl_ach_shutdown();
  s_ram = nullptr;
  s_ram_size = 0;
}

}  // namespace gp7
