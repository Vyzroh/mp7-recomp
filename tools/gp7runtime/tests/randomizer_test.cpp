#include "randomizer.hpp"

#include "mp7_region.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

namespace {

int g_failures = 0;

void Check(bool cond, const char *msg, int line) {
  if (!cond) {
    std::fprintf(stderr, "FAIL (line %d): %s\n", line, msg);
    ++g_failures;
  }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

constexpr std::uint32_t kMem1Start = 0x80000000u;
constexpr std::uint32_t kMem1Size = 0x01800000u;  // 24 MiB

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

std::uint16_t ReadBE16(const std::uint8_t *p) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

std::uint32_t ReadBE32(const std::uint8_t *p) {
  return (static_cast<std::uint32_t>(p[0]) << 24) |
         (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) |
         static_cast<std::uint32_t>(p[3]);
}

void TestRegionAddresses() {
  const mp7::Region *usa = mp7::FindRegionById("GP7E01");
  const mp7::Region *eur = mp7::FindRegionById("GP7P01");
  const mp7::Region *jpn = mp7::FindRegionById("GP7J01");
  CHECK(usa && eur && jpn);

  CHECK(usa->randomizer.minigame_table == 0x80259DF0u);
  CHECK(usa->randomizer.capsule_table == 0x80274488u);
  CHECK(usa->randomizer.space_array == 0x802F3B70u);
  CHECK(usa->randomizer.space_count == 0x802F3B78u);
  CHECK(usa->randomizer.space_group == 0x802F3B7Cu);
  CHECK(usa->randomizer.gw_player == 0x80290C98u);

  CHECK(eur->randomizer.minigame_table == 0x8025F28Cu);
  CHECK(eur->randomizer.capsule_table == 0x80296F88u);
  CHECK(eur->randomizer.space_array == 0x80316930u);
  CHECK(eur->randomizer.space_count == 0x80316938u);
  CHECK(eur->randomizer.space_group == 0x8031693Cu);
  CHECK(eur->randomizer.gw_player == 0x802B3798u);

  CHECK(jpn->randomizer.minigame_table == 0x8025AB2Cu);
  CHECK(jpn->randomizer.capsule_table == 0x80275228u);
  CHECK(jpn->randomizer.space_array == 0x802F4970u);
  CHECK(jpn->randomizer.space_count == 0x802F4978u);
  CHECK(jpn->randomizer.space_group == 0x802F497Cu);
  CHECK(jpn->randomizer.gw_player == 0x80291A38u);
}

void TestFingerprintAndDisabledNoOp() {
  gp7::RandomizerConfig cfg;
  cfg.enabled = false;
  CHECK(cfg.Fingerprint().empty());

  cfg.enabled = true;
  cfg.seed = 0;
  CHECK(cfg.EffectiveSeed() == 1u);
  CHECK(cfg.Fingerprint() == "rand=1;seed=1;mg=1;sp=1;orb=1;coins=0");

  cfg.seed = 424242u;
  cfg.shuffle_minigames = false;
  cfg.randomize_starting_coins = true;
  CHECK(cfg.Fingerprint() == "rand=1;seed=424242;mg=0;sp=1;orb=1;coins=1");

  // Disabled randomizer must not modify guest RAM.
  std::vector<std::uint8_t> ram(kMem1Size, 0x5Au);
  std::vector<std::uint8_t> before = ram;
  cfg.enabled = false;
  gp7::Randomizer rz(cfg, mp7::FindRegionById("GP7E01")->randomizer);
  rz.OnField(ram.data(), static_cast<std::uint32_t>(ram.size()));
  CHECK(ram == before);
}

void TestSplitMix64Determinism() {
  gp7::SplitMix64 a(12345);
  gp7::SplitMix64 b(12345);
  gp7::SplitMix64 c(12346);
  bool differs = false;
  for (int i = 0; i < 32; ++i) {
    const std::uint64_t va = a.Next();
    const std::uint64_t vb = b.Next();
    const std::uint64_t vc = c.Next();
    CHECK(va == vb);
    if (va != vc)
      differs = true;
  }
  CHECK(differs);

  gp7::SplitMix64 bounded(999);
  for (int i = 0; i < 100; ++i)
    CHECK(bounded.NextBounded(6) < 6);
  CHECK(bounded.NextBounded(0) == 0);
  CHECK(bounded.NextBounded(1) == 0);
}

struct MgSpec {
  std::uint16_t overlay_id;
  std::uint8_t category;
  std::uint16_t flags;
};

void PopulateMinigames(std::uint8_t *ram, std::uint32_t table_addr,
                       const std::vector<MgSpec> &specs) {
  const std::uint32_t phys = table_addr - kMem1Start;
  for (std::size_t i = 0; i < specs.size(); ++i) {
    std::uint8_t *e = ram + phys + i * 0x7Cu;
    std::memset(e, 0, 0x7Cu);
    WriteBE16(e + 0x00, specs[i].overlay_id);
    e[0x02] = specs[i].category;
    WriteBE16(e + 0x04, specs[i].flags);
    // Distinct tag inside the 0x7C entry to verify whole-entry swaps.
    WriteBE32(e + 0x28, 0x10000000u + static_cast<std::uint32_t>(specs[i].overlay_id));
    WriteBE32(e + 0x40, 0x20000000u + static_cast<std::uint32_t>(specs[i].overlay_id));
  }
  WriteBE16(ram + phys + specs.size() * 0x7Cu, 0xFFFFu);
}

void TestMinigameShuffleInvariants() {
  const auto addrs = mp7::FindRegionById("GP7E01")->randomizer;
  std::vector<MgSpec> specs;
  // 8 entries in category 0, non-mic
  for (std::uint16_t i = 0; i < 8; ++i)
    specs.push_back({static_cast<std::uint16_t>(10 + i), 0, 0x001F});
  // 4 entries in category 0, mic (flags & 0x0200)
  for (std::uint16_t i = 0; i < 4; ++i)
    specs.push_back({static_cast<std::uint16_t>(30 + i), 0, 0x021F});
  // 4 entries in category 4, 4P vs 1P (flags & 0x1000)
  specs.push_back({40, 4, 0x001F});
  specs.push_back({41, 4, 0x001F});
  specs.push_back({42, 4, 0x101F});
  specs.push_back({43, 4, 0x101F});
  // Excluded: boss (flags & 0x0080), category 9, category 10
  specs.push_back({50, 4, 0x109F});
  specs.push_back({51, 6, 0x009F});
  specs.push_back({52, 9, 0x0000});
  specs.push_back({53, 10, 0x0000});

  std::vector<std::uint8_t> ram(kMem1Size, 0);
  PopulateMinigames(ram.data(), addrs.minigame_table, specs);

  gp7::RandomizerConfig cfg;
  cfg.enabled = true;
  cfg.seed = 20261230u;
  cfg.shuffle_minigames = true;
  cfg.shuffle_board_spaces = false;
  cfg.randomize_orb_prices = false;
  cfg.randomize_starting_coins = false;

  gp7::Randomizer rz(cfg, addrs);
  rz.OnField(ram.data(), static_cast<std::uint32_t>(ram.size()));
  CHECK(rz.MinigamesPatched());

  const std::uint32_t phys = addrs.minigame_table - kMem1Start;
  bool any_moved = false;
  for (std::size_t i = 0; i < specs.size(); ++i) {
    const std::uint8_t *e = ram.data() + phys + i * 0x7Cu;
    const std::uint16_t ov = ReadBE16(e + 0x00);
    const std::uint8_t cat = e[0x02];
    const std::uint16_t flags = ReadBE16(e + 0x04);
    // Whole 0x7C entry moved together.
    CHECK(ReadBE32(e + 0x28) == 0x10000000u + ov);
    CHECK(ReadBE32(e + 0x40) == 0x20000000u + ov);
    // Bucket invariants preserved.
    CHECK(cat == specs[i].category);
    CHECK((flags & 0x1280u) == (specs[i].flags & 0x1280u));
    // Excluded entries never moved.
    if (specs[i].category == 9 || specs[i].category == 10 || (specs[i].flags & 0x0080u) != 0)
      CHECK(ov == specs[i].overlay_id);
    if (ov != specs[i].overlay_id)
      any_moved = true;
  }
  CHECK(any_moved);
  // Terminator intact.
  CHECK(ReadBE16(ram.data() + phys + specs.size() * 0x7Cu) == 0xFFFFu);

  // Determinism: same seed produces byte-identical RAM.
  std::vector<std::uint8_t> ram2(kMem1Size, 0);
  PopulateMinigames(ram2.data(), addrs.minigame_table, specs);
  gp7::Randomizer rz2(cfg, addrs);
  rz2.OnField(ram2.data(), static_cast<std::uint32_t>(ram2.size()));
  CHECK(ram == ram2);
}

void TestOrbPriceSafety() {
  const auto addrs = mp7::FindRegionById("GP7P01")->randomizer;
  std::vector<std::uint8_t> ram(kMem1Size, 0);
  const std::uint32_t phys = addrs.capsule_table - kMem1Start;

  for (std::size_t i = 0; i < 54; ++i) {
    std::uint8_t *e = ram.data() + phys + i * 0x28u;
    WriteBE32(e + 0x00, 0x001B0001u + static_cast<std::uint32_t>(i));
    WriteBE32(e + 0x18, 10u);
    e[0x24] = 1;
  }
  // Mark slot 3 as unusable to ensure usable==1 is respected.
  ram[phys + 3 * 0x28u + 0x24] = 0;
  WriteBE32(ram.data() + phys + 3 * 0x28u + 0x18, 7u);
  // Mark debug slot 50 price=1.
  WriteBE32(ram.data() + phys + 50 * 0x28u + 0x18, 1u);

  gp7::RandomizerConfig cfg;
  cfg.enabled = true;
  cfg.seed = 77777u;
  cfg.shuffle_minigames = false;
  cfg.shuffle_board_spaces = false;
  cfg.randomize_orb_prices = true;
  cfg.randomize_starting_coins = false;

  gp7::Randomizer rz(cfg, addrs);
  rz.OnField(ram.data(), static_cast<std::uint32_t>(ram.size()));
  CHECK(rz.OrbsPatched());

  bool any_changed = false;
  for (std::size_t i = 0; i < 54; ++i) {
    const std::uint8_t *e = ram.data() + phys + i * 0x28u;
    const std::uint32_t price = ReadBE32(e + 0x18);
    const bool safe_id = (i <= 7) || (i >= 10 && i <= 17) || (i >= 20 && i <= 25);
    if (safe_id && i != 3) {
      CHECK(price >= 5 && price <= 30 && (price % 5 == 0));
      if (price != 10u)
        any_changed = true;
    } else if (i == 3) {
      CHECK(price == 7u);
    } else if (i == 50) {
      CHECK(price == 1u);
    } else {
      CHECK(price == 10u);
    }
  }
  CHECK(any_changed);
}

void TestBoardSpaceShuffleAndMicFlag() {
  const auto addrs = mp7::FindRegionById("GP7J01")->randomizer;
  std::vector<std::uint8_t> ram(kMem1Size, 0);

  constexpr std::uint32_t kBoardBase = 0x80500000u;
  const std::vector<std::pair<std::uint16_t, std::uint16_t>> init_spaces = {
      {0, 0xFFFF},   // path
      {1, 0xFFFF},   // start
      {2, 0xFFFF},   // blue
      {2, 0xFFFF},   // blue
      {3, 0xFFFF},   // red
      {3, 0xFFFF},   // red
      {4, 0xFFFF},   // ? happening
      {5, 0xFFFF},   // event
      {6, 0xFFFF},   // event
      {7, 0xFFFF},   // event
      {8, 0xFFFF},   // turn-gated
      {9, 0xFFFF},   // shop
      {10, 0xFFFF},  // star
      {11, 0xFFFF},  // special
      {12, 0xFFFF},  // mic
      {2, 0x0003},   // blue WITH placed orb trap -> must not move
  };
  const std::uint16_t count = static_cast<std::uint16_t>(init_spaces.size());
  WriteBE32(ram.data() + (addrs.space_group - kMem1Start), 0u);
  WriteBE32(ram.data() + (addrs.space_array - kMem1Start), kBoardBase);
  WriteBE16(ram.data() + (addrs.space_count - kMem1Start), count);

  const std::uint32_t bphys = kBoardBase - kMem1Start;
  for (std::size_t i = 0; i < init_spaces.size(); ++i) {
    std::uint8_t *sp = ram.data() + bphys + i * 0x70u;
    WriteBE16(sp + 0x30, init_spaces[i].first);
    WriteBE16(sp + 0x32, init_spaces[i].second);
  }

  std::map<std::uint16_t, int> before_counts;
  for (const auto &[t, cap] : init_spaces)
    if (cap == 0xFFFF)
      before_counts[t]++;

  gp7::RandomizerConfig cfg;
  cfg.enabled = true;
  cfg.seed = 314159u;
  cfg.shuffle_minigames = false;
  cfg.shuffle_board_spaces = true;
  cfg.randomize_orb_prices = false;
  cfg.randomize_starting_coins = false;
  cfg.allow_mic_spaces = false;

  gp7::Randomizer rz(cfg, addrs);
  rz.OnField(ram.data(), static_cast<std::uint32_t>(ram.size()));

  std::map<std::uint16_t, int> after_counts;
  bool any_changed = false;
  for (std::size_t i = 0; i < init_spaces.size(); ++i) {
    const std::uint8_t *sp = ram.data() + bphys + i * 0x70u;
    const std::uint16_t t = ReadBE16(sp + 0x30);
    const std::uint16_t cap = ReadBE16(sp + 0x32);
    if (cap == 0xFFFF)
      after_counts[t]++;
    // Protected types and orb-occupied spaces never change.
    const std::uint16_t orig = init_spaces[i].first;
    if (orig == 0 || orig == 1 || orig == 4 || orig == 8 || orig == 9 ||
        orig == 10 || orig == 11 || orig == 12 || init_spaces[i].second != 0xFFFF) {
      CHECK(t == orig);
    } else if (t != orig) {
      any_changed = true;
    }
  }
  CHECK(before_counts == after_counts);
  CHECK(any_changed);
}

void TestStartingCoins() {
  const auto addrs = mp7::FindRegionById("GP7E01")->randomizer;
  std::vector<std::uint8_t> ram(kMem1Size, 0);

  constexpr std::uint32_t kBoardBase = 0x80600000u;
  WriteBE32(ram.data() + (addrs.space_group - kMem1Start), 1u);
  WriteBE32(ram.data() + (addrs.space_array - kMem1Start) + 4, kBoardBase);
  WriteBE16(ram.data() + (addrs.space_count - kMem1Start) + 2, 6u);
  for (std::uint16_t i = 0; i < 6; ++i) {
    std::uint8_t *sp = ram.data() + (kBoardBase - kMem1Start) + i * 0x70u;
    WriteBE16(sp + 0x30, 2);
    WriteBE16(sp + 0x32, 0xFFFF);
  }

  const std::uint32_t pphys = addrs.gw_player - kMem1Start;
  for (std::size_t i = 0; i < 8; ++i) {
    std::uint8_t *pl = ram.data() + pphys + i * 0x110u;
    WriteBE16(pl + 0x26, 10);
    WriteBE16(pl + 0x2C, 10);
  }

  gp7::RandomizerConfig cfg;
  cfg.enabled = true;
  cfg.seed = 55555u;
  cfg.shuffle_minigames = false;
  cfg.shuffle_board_spaces = false;
  cfg.randomize_orb_prices = false;
  cfg.randomize_starting_coins = true;

  gp7::Randomizer rz(cfg, addrs);
  rz.OnField(ram.data(), static_cast<std::uint32_t>(ram.size()));

  bool any_changed = false;
  for (std::size_t i = 0; i < 8; ++i) {
    const std::uint8_t *pl = ram.data() + pphys + i * 0x110u;
    const std::uint16_t coins = ReadBE16(pl + 0x26);
    const std::uint16_t max_coins = ReadBE16(pl + 0x2C);
    CHECK(coins >= 5 && coins <= 50 && (coins % 5 == 0));
    CHECK(max_coins >= coins);
    if (coins != 10)
      any_changed = true;
  }
  CHECK(any_changed);

  // Mid-game resume (p0 != 10) must not touch coins.
  std::vector<std::uint8_t> ram_mid(kMem1Size, 0);
  WriteBE32(ram_mid.data() + (addrs.space_group - kMem1Start), 0u);
  WriteBE32(ram_mid.data() + (addrs.space_array - kMem1Start), kBoardBase);
  WriteBE16(ram_mid.data() + (addrs.space_count - kMem1Start), 6u);
  for (std::uint16_t i = 0; i < 6; ++i) {
    std::uint8_t *sp = ram_mid.data() + (kBoardBase - kMem1Start) + i * 0x70u;
    WriteBE16(sp + 0x30, 2);
    WriteBE16(sp + 0x32, 0xFFFF);
  }
  WriteBE16(ram_mid.data() + pphys + 0x26, 23);
  WriteBE16(ram_mid.data() + pphys + 0x110 + 0x26, 10);
  gp7::Randomizer rz2(cfg, addrs);
  rz2.OnField(ram_mid.data(), static_cast<std::uint32_t>(ram_mid.size()));
  CHECK(ReadBE16(ram_mid.data() + pphys + 0x26) == 23);
  CHECK(ReadBE16(ram_mid.data() + pphys + 0x110 + 0x26) == 10);
}

}  // namespace

int main() {
  TestRegionAddresses();
  TestFingerprintAndDisabledNoOp();
  TestSplitMix64Determinism();
  TestMinigameShuffleInvariants();
  TestOrbPriceSafety();
  TestBoardSpaceShuffleAndMicFlag();
  TestStartingCoins();
  if (g_failures == 0) {
    std::printf("PASS: randomizer_test\n");
    return 0;
  }
  std::fprintf(stderr, "FAILED: %d check(s)\n", g_failures);
  return 1;
}
