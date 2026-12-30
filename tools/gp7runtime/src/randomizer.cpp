#include "randomizer.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <map>
#include <utility>
#include <vector>

namespace gp7 {
namespace {

constexpr std::uint32_t kMem1Start = 0x80000000u;
constexpr std::uint32_t kMem1End = 0x81800000u;

constexpr std::uint32_t kMinigameStride = 0x7Cu;
constexpr std::size_t kMinigameMaxEntries = 128;

constexpr std::uint32_t kCapsuleStride = 0x28u;
constexpr std::size_t kCapsuleCount = 54;

constexpr std::uint32_t kBoardSpaceStride = 0x70u;
constexpr std::uint16_t kMaxBoardSpaces = 256;

constexpr std::uint32_t kPlayerStride = 0x110u;
constexpr std::size_t kPlayerCount = 8;

constexpr std::uint32_t kOrbPrices[] = {5u, 10u, 15u, 20u, 25u, 30u};

constexpr std::uint64_t kSaltMinigames = 0x4D475F5348554646ull;
constexpr std::uint64_t kSaltOrbPrices = 0x4F52425F50524943ull;
constexpr std::uint64_t kSaltBoardSpaces = 0x424F4152445F5350ull;
constexpr std::uint64_t kSaltStartingCoins = 0x434F494E535F5354ull;

bool ToPhys(std::uint32_t guest_addr, std::uint32_t size, std::uint32_t ram_size,
            std::uint32_t *phys_out) {
  if (guest_addr < kMem1Start || guest_addr >= kMem1End)
    return false;
  const std::uint32_t phys = guest_addr - kMem1Start;
  if (phys >= ram_size || size > ram_size - phys)
    return false;
  if (phys_out)
    *phys_out = phys;
  return true;
}

std::uint16_t ReadBE16(const std::uint8_t *p) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

std::uint32_t ReadBE32(const std::uint8_t *p) {
  return (static_cast<std::uint32_t>(p[0]) << 24) |
         (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) |
         static_cast<std::uint32_t>(p[3]);
}

void WriteBE16(std::uint8_t *p, std::uint16_t v) {
  p[0] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
  p[1] = static_cast<std::uint8_t>(v & 0xFFu);
}

void WriteBE32(std::uint8_t *p, std::uint32_t v) {
  p[0] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
  p[1] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
  p[2] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
  p[3] = static_cast<std::uint8_t>(v & 0xFFu);
}

bool IsSafeOrbId(std::size_t id) {
  return (id <= 7) || (id >= 10 && id <= 17) || (id >= 20 && id <= 25);
}

bool IsCoreSafeSpaceType(std::uint16_t type) {
  return type == 2 || type == 3 || type == 5 || type == 6 || type == 7;
}

bool IsShuffleableSpaceType(std::uint16_t type, bool allow_mic) {
  return IsCoreSafeSpaceType(type) || (allow_mic && type == 12);
}

}  // namespace

std::string RandomizerConfig::Fingerprint() const {
  if (!enabled)
    return {};
  char buf[128];
  std::snprintf(buf, sizeof(buf), "rand=1;seed=%u;mg=%d;sp=%d;orb=%d;coins=%d",
                EffectiveSeed(),
                shuffle_minigames ? 1 : 0,
                shuffle_board_spaces ? 1 : 0,
                randomize_orb_prices ? 1 : 0,
                randomize_starting_coins ? 1 : 0);
  return std::string(buf);
}

Randomizer::Randomizer(RandomizerConfig config, mp7::Region::Randomizer addrs)
    : m_config(std::move(config)), m_addrs(addrs) {}

void Randomizer::OnField(std::uint8_t *ram, std::uint32_t ram_size) {
  if (!m_config.enabled || !ram || ram_size == 0)
    return;

  if (m_config.shuffle_minigames && !m_minigames_done)
    m_minigames_done = TryShuffleMinigames(ram, ram_size);

  if (m_config.randomize_orb_prices && !m_orbs_done)
    m_orbs_done = TryRandomizeOrbPrices(ram, ram_size);

  if (m_config.shuffle_board_spaces || m_config.randomize_starting_coins)
    CheckBoardLoad(ram, ram_size);
}

bool Randomizer::TryShuffleMinigames(std::uint8_t *ram, std::uint32_t ram_size) {
  std::uint32_t table_phys = 0;
  if (!ToPhys(m_addrs.minigame_table, 2 * kMinigameStride, ram_size, &table_phys))
    return false;

  const std::uint32_t max_available = (ram_size - table_phys) / kMinigameStride;
  const std::size_t scan_limit = std::min<std::size_t>(kMinigameMaxEntries, max_available);

  bool found_terminator = false;
  std::size_t count = 0;
  for (std::size_t i = 0; i < scan_limit; ++i) {
    const std::uint8_t *entry = ram + table_phys + i * kMinigameStride;
    const std::uint16_t overlay_id = ReadBE16(entry);
    if (overlay_id == 0xFFFFu) {
      found_terminator = true;
      break;
    }
    ++count;
  }

  // Wait until main.dol's minigame_table is populated in MEM1.
  if (!found_terminator || count < 2)
    return false;

  using BucketKey = std::pair<std::uint8_t, std::uint16_t>;
  std::map<BucketKey, std::vector<std::size_t>> buckets;

  for (std::size_t i = 0; i < count; ++i) {
    const std::uint8_t *entry = ram + table_phys + i * kMinigameStride;
    const std::uint8_t category = entry[0x02];
    const std::uint16_t flags = ReadBE16(entry + 0x04);
    if (category == 9 || category == 10 || (flags & 0x0080u) != 0)
      continue;
    buckets[{category, static_cast<std::uint16_t>(flags & 0x1280u)}].push_back(i);
  }

  SplitMix64 rng(static_cast<std::uint64_t>(m_config.EffectiveSeed()) ^ kSaltMinigames);
  std::array<std::uint8_t, kMinigameStride> tmp{};
  std::size_t shuffled_entries = 0;
  std::size_t shuffled_buckets = 0;

  for (const auto &[key, indices] : buckets) {
    (void)key;
    if (indices.size() < 2)
      continue;
    for (std::size_t i = indices.size() - 1; i > 0; --i) {
      const std::size_t j = rng.NextBounded(static_cast<std::uint32_t>(i + 1));
      if (i == j)
        continue;
      std::uint8_t *a = ram + table_phys + indices[i] * kMinigameStride;
      std::uint8_t *b = ram + table_phys + indices[j] * kMinigameStride;
      std::memcpy(tmp.data(), a, kMinigameStride);
      std::memcpy(a, b, kMinigameStride);
      std::memcpy(b, tmp.data(), kMinigameStride);
    }
    shuffled_entries += indices.size();
    ++shuffled_buckets;
  }

  std::fprintf(stderr, "[randomizer] shuffled %zu minigame entries across %zu buckets (seed=%u)\n",
               shuffled_entries, shuffled_buckets, m_config.EffectiveSeed());
  return true;
}

bool Randomizer::TryRandomizeOrbPrices(std::uint8_t *ram, std::uint32_t ram_size) {
  std::uint32_t table_phys = 0;
  if (!ToPhys(m_addrs.capsule_table, static_cast<std::uint32_t>(kCapsuleCount * kCapsuleStride),
              ram_size, &table_phys))
    return false;

  // Wait until main.dol's capsule_table is populated (slot 0 must be usable with non-zero icon/price).
  const std::uint8_t *slot0 = ram + table_phys;
  if (slot0[0x24] != 1 || ReadBE32(slot0 + 0x00) == 0 || ReadBE32(slot0 + 0x18) == 0)
    return false;

  SplitMix64 rng(static_cast<std::uint64_t>(m_config.EffectiveSeed()) ^ kSaltOrbPrices);
  std::size_t modified = 0;
  constexpr std::uint32_t kNumPrices = static_cast<std::uint32_t>(std::size(kOrbPrices));

  for (std::size_t i = 0; i < kCapsuleCount; ++i) {
    if (!IsSafeOrbId(i))
      continue;
    std::uint8_t *entry = ram + table_phys + i * kCapsuleStride;
    if (entry[0x24] != 1)
      continue;
    const std::uint32_t new_price = kOrbPrices[rng.NextBounded(kNumPrices)];
    WriteBE32(entry + 0x18, new_price);
    ++modified;
  }

  std::fprintf(stderr, "[randomizer] randomized %zu orb prices (seed=%u)\n",
               modified, m_config.EffectiveSeed());
  return true;
}

void Randomizer::CheckBoardLoad(std::uint8_t *ram, std::uint32_t ram_size) {
  std::uint32_t group_phys = 0;
  std::uint32_t array_phys = 0;
  std::uint32_t count_phys = 0;
  if (!ToPhys(m_addrs.space_group, 4, ram_size, &group_phys) ||
      !ToPhys(m_addrs.space_array, 8, ram_size, &array_phys) ||
      !ToPhys(m_addrs.space_count, 4, ram_size, &count_phys))
    return;

  const std::uint32_t group = ReadBE32(ram + group_phys);
  if (group >= 2)
    return;

  const std::uint32_t base = ReadBE32(ram + array_phys + group * 4);
  if (base == 0) {
    m_last_board_base = 0;
    m_last_board_count = 0;
    return;
  }

  const std::int16_t signed_count = static_cast<std::int16_t>(ReadBE16(ram + count_phys + group * 2));
  if (signed_count <= 0 || signed_count > kMaxBoardSpaces)
    return;
  const std::uint16_t count = static_cast<std::uint16_t>(signed_count);

  std::uint32_t base_phys = 0;
  if (!ToPhys(base, static_cast<std::uint32_t>(count) * kBoardSpaceStride, ram_size, &base_phys))
    return;

  if (base == m_last_board_base && count == m_last_board_count)
    return;

  // Wait until the board has finished initializing its space types (at least 4 safe spaces).
  std::size_t safe_ready = 0;
  for (std::uint16_t i = 0; i < count; ++i) {
    const std::uint8_t *sp = ram + base_phys + static_cast<std::uint32_t>(i) * kBoardSpaceStride;
    const std::uint16_t type = ReadBE16(sp + 0x30);
    const std::uint16_t capsule_id = ReadBE16(sp + 0x32);
    if (capsule_id == 0xFFFFu && IsCoreSafeSpaceType(type)) {
      if (++safe_ready >= 4)
        break;
    }
  }
  if (safe_ready < 4)
    return;

  m_last_board_base = base;
  m_last_board_count = count;

  if (m_config.shuffle_board_spaces)
    ShuffleBoardSpaces(ram, base_phys, count);

  if (m_config.randomize_starting_coins)
    RandomizeStartingCoins(ram, ram_size);
}

void Randomizer::ShuffleBoardSpaces(std::uint8_t *ram, std::uint32_t base_phys,
                                    std::uint16_t count) {
  std::vector<std::uint16_t> indices;
  std::vector<std::uint16_t> types;
  indices.reserve(count);
  types.reserve(count);

  for (std::uint16_t i = 0; i < count; ++i) {
    const std::uint8_t *sp = ram + base_phys + static_cast<std::uint32_t>(i) * kBoardSpaceStride;
    const std::uint16_t type = ReadBE16(sp + 0x30);
    const std::uint16_t capsule_id = ReadBE16(sp + 0x32);
    if (capsule_id != 0xFFFFu)
      continue;
    if (!IsShuffleableSpaceType(type, m_config.allow_mic_spaces))
      continue;
    indices.push_back(i);
    types.push_back(type);
  }

  if (indices.size() < 2)
    return;

  const std::uint64_t board_mix =
      (static_cast<std::uint64_t>(count) << 32) ^ static_cast<std::uint64_t>(base_phys);
  SplitMix64 rng(static_cast<std::uint64_t>(m_config.EffectiveSeed()) ^ kSaltBoardSpaces ^ board_mix);

  for (std::size_t i = types.size() - 1; i > 0; --i) {
    const std::size_t j = rng.NextBounded(static_cast<std::uint32_t>(i + 1));
    std::swap(types[i], types[j]);
  }

  for (std::size_t i = 0; i < indices.size(); ++i) {
    std::uint8_t *sp = ram + base_phys + static_cast<std::uint32_t>(indices[i]) * kBoardSpaceStride;
    WriteBE16(sp + 0x30, types[i]);
  }

  std::fprintf(stderr, "[randomizer] shuffled %zu board spaces (seed=%u)\n",
               indices.size(), m_config.EffectiveSeed());
}

void Randomizer::RandomizeStartingCoins(std::uint8_t *ram, std::uint32_t ram_size) {
  std::uint32_t players_phys = 0;
  if (!ToPhys(m_addrs.gw_player, static_cast<std::uint32_t>(kPlayerCount * kPlayerStride),
              ram_size, &players_phys))
    return;

  // Only trigger on fresh board start (player 0 starts with 10 coins), not mid-game resume.
  const std::int16_t p0_coins = static_cast<std::int16_t>(ReadBE16(ram + players_phys + 0x26));
  if (p0_coins != 10)
    return;

  SplitMix64 rng(static_cast<std::uint64_t>(m_config.EffectiveSeed()) ^ kSaltStartingCoins);
  for (std::size_t i = 0; i < kPlayerCount; ++i) {
    std::uint8_t *player = ram + players_phys + static_cast<std::uint32_t>(i) * kPlayerStride;
    const std::int16_t coins = static_cast<std::int16_t>(ReadBE16(player + 0x26));
    if (coins != 10)
      continue;
    const std::int16_t new_coins = static_cast<std::int16_t>(5u * (1u + rng.NextBounded(10u)));
    WriteBE16(player + 0x26, static_cast<std::uint16_t>(new_coins));
    const std::int16_t max_coins = static_cast<std::int16_t>(ReadBE16(player + 0x2C));
    if (new_coins > max_coins)
      WriteBE16(player + 0x2C, static_cast<std::uint16_t>(new_coins));
  }

  std::fprintf(stderr, "[randomizer] randomized starting coins (seed=%u)\n",
               m_config.EffectiveSeed());
}

}  // namespace gp7
