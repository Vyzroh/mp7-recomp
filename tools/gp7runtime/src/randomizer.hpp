#pragma once

#include <cstdint>
#include <string>

#include "mp7_region.hpp"

namespace gp7 {

struct RandomizerConfig {
  bool enabled = false;
  std::uint32_t seed = 12345;
  bool shuffle_minigames = true;
  bool shuffle_board_spaces = true;
  bool randomize_orb_prices = true;
  bool randomize_starting_coins = false;
  bool allow_mic_spaces = true;

  // Normalized seed used for PRNG and fingerprinting (0 becomes 1).
  std::uint32_t EffectiveSeed() const { return seed == 0 ? 1u : seed; }

  // Returns "" when disabled so non-randomizer netplay stays 100% compatible with v0.3.12/v0.3.13.
  std::string Fingerprint() const;
};

// Portable deterministic 64-bit SplitMix64 PRNG.
// Avoids std::uniform_int_distribution so shuffles are bit-identical across
// Windows (MSVC STL), Linux (libstdc++), and macOS (libc++).
class SplitMix64 {
public:
  explicit SplitMix64(std::uint64_t seed) : m_state(seed) {}

  std::uint64_t Next() {
    std::uint64_t z = (m_state += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
  }

  // Uniform integer in [0, bound) using unbiased rejection sampling.
  std::uint32_t NextBounded(std::uint32_t bound) {
    if (bound <= 1)
      return 0;
    const std::uint64_t threshold = (0ull - static_cast<std::uint64_t>(bound)) % bound;
    for (;;) {
      const std::uint64_t r = Next();
      if (r >= threshold)
        return static_cast<std::uint32_t>(r % bound);
    }
  }

private:
  std::uint64_t m_state = 0;
};

// Opt-in, deterministic, host-side runtime randomizer operating strictly on guest MEM1.
class Randomizer {
public:
  Randomizer(RandomizerConfig config, mp7::Region::Randomizer addrs);

  const RandomizerConfig &Config() const { return m_config; }
  bool MinigamesPatched() const { return m_minigames_done; }
  bool OrbsPatched() const { return m_orbs_done; }

  // Called once per VI field with guest MEM1 buffer.
  void OnField(std::uint8_t *ram, std::uint32_t ram_size);

private:
  bool TryShuffleMinigames(std::uint8_t *ram, std::uint32_t ram_size);
  bool TryRandomizeOrbPrices(std::uint8_t *ram, std::uint32_t ram_size);
  void CheckBoardLoad(std::uint8_t *ram, std::uint32_t ram_size);
  void ShuffleBoardSpaces(std::uint8_t *ram, std::uint32_t base_phys, std::uint16_t count);
  void RandomizeStartingCoins(std::uint8_t *ram, std::uint32_t ram_size);

  RandomizerConfig m_config;
  mp7::Region::Randomizer m_addrs;
  bool m_minigames_done = false;
  bool m_orbs_done = false;
  std::uint32_t m_last_board_base = 0;
  std::uint16_t m_last_board_count = 0;
};

}  // namespace gp7
