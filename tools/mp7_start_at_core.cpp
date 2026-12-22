#include "mp7_start_at_core.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <string_view>

namespace mp7 {
namespace {
using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using s32 = std::int32_t;

// Guest data of GP7E01 revision 1.
constexpr u32 kOverlayTable = 0x80257264; // name pointer, 0
constexpr s32 kOverlayCount = 129;
constexpr u32 kCurrentOverlay = 0x802F2F3C;
constexpr u32 kModuleList = 0x800030C8; // 0 while no overlay is loaded
constexpr u32 kPreviousOverlay = 0x802F2290; // the menu preselects this one
constexpr u32 kPlayerConfig = 0x80290C48;    // 8 * {character, pad, level, team, computer}

constexpr u32 kMinigameTable = 0x80259DF0;   // overlay (16 bits), type (8 bits), ...
constexpr u32 kMinigameSize = 0x7C;
constexpr u8 kTwoVsTwo = 2;

constexpr s32 kBootOverlay = 3;
constexpr s32 kFileSelectOverlay = 5;
constexpr s32 kMenuOverlay = 118;

// The menu has no entry for these.
constexpr std::array<std::string_view, 9> kNotInMenu = {
    "bdresultdll", "bootdll", "fileseldll", "m787dll", "motchk2dll",
    "safdll", "selmenudll", "sequencedll", "test8dll"};

std::string Lower(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return text;
}

struct Guest {
  u8 *ram;
  u8 *At(u32 address) const { return ram + (address & 0x01FFFFFF); }
  u16 Read16(u32 address) const {
    const u8 *p = At(address);
    return static_cast<u16>(p[0] << 8 | p[1]);
  }
  s32 Read32(u32 address) const {
    const u8 *p = At(address);
    return static_cast<s32>(u32{p[0]} << 24 | u32{p[1]} << 16 | u32{p[2]} << 8 | p[3]);
  }
  void Write32(u32 address, u32 value) const {
    u8 *p = At(address);
    p[0] = static_cast<u8>(value >> 24);
    p[1] = static_cast<u8>(value >> 16);
    p[2] = static_cast<u8>(value >> 8);
    p[3] = static_cast<u8>(value);
  }
  void Write16(u32 address, u16 value) const {
    u8 *p = At(address);
    p[0] = static_cast<u8>(value >> 8);
    p[1] = static_cast<u8>(value);
  }
  std::string OverlayName(s32 number) const {
    const u32 name = static_cast<u32>(Read32(kOverlayTable + number * 8));
    if (name < 0x80000000 || name >= 0x81800000)
      return {};
    const char *text = reinterpret_cast<const char *>(At(name));
    std::string path = Lower(std::string(text, strnlen(text, 32))); // dll/m701dll.rel
    path.erase(0, path.find('/') + 1);
    return path.substr(0, path.find('.'));
  }
};
} // namespace

struct StartAtCore::Impl {
  std::string target;
  int humans = 1;
  s32 number = -1;
  std::uint64_t fields = 0; // since the current step began
  enum class Step { Boot, Title, Menu, Done, Failed } step = Step::Boot;

  bool FindTarget(const Guest &guest);
  void SetPlayers(const Guest &guest) const;
  void Go(Step next) {
    step = next;
    fields = 0;
  }
};

bool StartAtCore::Impl::FindTarget(const Guest &guest) {
  if (target == "menu")
    return true;
  for (s32 i = 0; i < kOverlayCount; ++i) {
    const std::string name = guest.OverlayName(i);
    if (name != target && name != target + "dll")
      continue;
    if (std::find(kNotInMenu.begin(), kNotInMenu.end(), name) != kNotInMenu.end())
      break;
    number = i;
    return true;
  }
  return false;
}

void StartAtCore::Impl::SetPlayers(const Guest &guest) const {
  // Some 2-vs-2 games crash if everybody is in a team of their own. 1-vs-3 games
  // are the other way round: with real teams, their result screen crashes.
  std::array<int, 4> teams = {0, 1, 2, 3};
  for (u32 entry = kMinigameTable; number >= 0; entry += kMinigameSize) {
    const int overlay = guest.Read16(entry);
    if (overlay == 0xFFFF)
      break;
    if (overlay != number)
      continue;
    if (*guest.At(entry + 2) == kTwoVsTwo)
      teams = {0, 0, 1, 1};
    break;
  }
  for (int i = 0; i < 8; ++i) {
    const std::array<int, 5> values = {i, i % 4, 0, teams[i % 4], i >= humans ? 1 : 0};
    for (std::size_t k = 0; k < values.size(); ++k)
      guest.Write16(kPlayerConfig + i * 10 + static_cast<u32>(k) * 2, static_cast<u16>(values[k]));
  }
}

StartAtCore::StartAtCore(std::string target, int humans) : m_impl(std::make_unique<Impl>()) {
  m_impl->target = Lower(std::move(target));
  m_impl->humans = humans;
}
StartAtCore::~StartAtCore() = default;

bool StartAtCore::Reached() const { return m_impl->step == Impl::Step::Done; }

bool StartAtCore::OnField(u8 *ram, const Press &press, const Say &say) {
  Impl &s = *m_impl;
  using Step = Impl::Step;
  if (s.step == Step::Done || s.step == Step::Failed)
    return true;
  ++s.fields;
  const Guest guest{ram};
  const s32 current = guest.Read32(kCurrentOverlay);

  if (s.step == Step::Boot) {
    if (current != kBootOverlay)
      return true;
    if (!s.FindTarget(guest)) {
      say("start-at: '" + s.target + "' can't be started directly");
      s.Go(Step::Failed);
      return false;
    }
    guest.Write32(kOverlayTable + kFileSelectOverlay * 8,
                  static_cast<u32>(guest.Read32(kOverlayTable + kMenuOverlay * 8)));
    s.Go(Step::Title);
  } else if (s.step == Step::Title) {
    if (current == kBootOverlay) {
      press(Button::Start, s.fields % 30 < 4);
      return true;
    }
    press(Button::Start, false);
    if (current != kFileSelectOverlay)
      return true;
    s.Go(Step::Menu);
  } else if (current == kFileSelectOverlay) {
    // The menu reads the overlay to select and the characters when it starts.
    // A player without a character makes the instructions page crash.
    if (guest.Read32(kModuleList) == 0)
      s.fields = 0;
    if (s.fields < 30) {
      s.SetPlayers(guest);
      guest.Write32(kPreviousOverlay, static_cast<u32>(s.number));
      return true;
    }
    if (s.number < 0) {
      say("start-at: menu");
      s.Go(Step::Done);
      return true;
    }
    press(Button::A, s.fields % 120 >= 60 && s.fields % 120 < 64);
  } else if (current >= 0) {
    press(Button::A, false);
    say("start-at: " + guest.OverlayName(s.number));
    s.Go(Step::Done);
  }
  return true;
}

} // namespace mp7
