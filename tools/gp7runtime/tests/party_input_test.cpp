// Unit tests for tools/gp7runtime/src/party_input.hpp (no SDL dependency).
#include "party_input.hpp"

#include <cstdint>
#include <cstdio>

namespace {

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const char *what, int line) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAIL line %d: %s\n", line, what);
  }
}

#define CHECK(x) Check((x), #x, __LINE__)

constexpr std::uint16_t kBitA = 0x0100;
constexpr std::uint16_t kBitB = 0x0200;
constexpr std::uint16_t kBitStart = 0x1000;
constexpr std::uint16_t kBitL = 0x0040;
constexpr std::uint16_t kBitR = 0x0020;

struct FakePad {
  std::uint16_t button = 0;
  std::uint8_t stickX = 128;
  std::uint8_t stickY = 128;
  std::uint8_t substickX = 128;
  std::uint8_t substickY = 128;
  std::uint8_t triggerLeft = 0;
  std::uint8_t triggerRight = 0;
  std::uint8_t analogA = 0;
  std::uint8_t analogB = 0;
  bool isConnected = true;
};

}  // namespace

int main() {
  using namespace gp7::party;

  // 1. Seat assignment, duplicate prevention, swapping without dropping, FirstEmpty, Count.
  {
    Seats seats;
    CHECK(seats.Count() == 0);
    CHECK(seats.FirstEmpty() == 0);
    CHECK(seats.Find(10) == -1);
    CHECK(seats.Find(0) == -1);

    seats.Assign(0, 10);
    seats.Assign(1, 20);
    seats.Assign(2, 30);
    CHECK(seats.Count() == 3);
    CHECK(seats.FirstEmpty() == 3);
    CHECK(seats.Find(10) == 0 && seats.Find(20) == 1 && seats.Find(30) == 2);

    // Assigning 10 to seat 1 swaps 10 and 20 without dropping either.
    seats.Assign(1, 10);
    CHECK(seats.Count() == 3);
    CHECK(seats.Find(10) == 1);
    CHECK(seats.Find(20) == 0);
    CHECK(seats.Find(30) == 2);

    // Assigning 30 to an empty seat moves it cleanly.
    seats.Assign(7, 30);
    CHECK(seats.Count() == 3);
    CHECK(seats.Find(30) == 7);
    CHECK(seats.id[2] == 0);
    CHECK(seats.FirstEmpty() == 2);

    // Assigning same device to its own seat is a no-op.
    seats.Assign(1, 10);
    CHECK(seats.Find(10) == 1 && seats.Count() == 3);

    // Out-of-bounds seat is ignored.
    seats.Assign(-1, 99);
    seats.Assign(8, 99);
    CHECK(seats.Find(99) == -1);

    // Remove clears seat and resets owner only if that seat owned the team.
    CHECK(seats.ToggleOwner(0) == Owner::Left);   // seat 0 holds device 20
    CHECK(seats.owner[0] == Owner::Left);
    seats.Remove(10);                             // seat 1 (Right) removed, owner was Left
    CHECK(seats.owner[0] == Owner::Left);
    seats.Remove(20);                             // seat 0 (Left) removed -> resets to Split
    CHECK(seats.owner[0] == Owner::Split);
    CHECK(seats.Count() == 1);

    // Assigning 0 clears a seat.
    seats.Assign(7, 0);
    CHECK(seats.Count() == 0);

    // Clear resets both seats and owners.
    seats.Assign(0, 1);
    seats.Assign(3, 2);
    CHECK(seats.ToggleOwner(3) == Owner::Right);
    CHECK(seats.owner[1] == Owner::Right);
    seats.Clear();
    CHECK(seats.Count() == 0);
    CHECK(seats.owner[0] == Owner::Split && seats.owner[1] == Owner::Split);
  }

  // 2. ToggleOwner and ResetOwners.
  {
    Seats seats;
    CHECK(seats.ToggleOwner(4) == Owner::Left);
    CHECK(seats.owner[2] == Owner::Left);
    CHECK(seats.ToggleOwner(5) == Owner::Right);
    CHECK(seats.owner[2] == Owner::Right);
    CHECK(seats.ToggleOwner(5) == Owner::Split);
    CHECK(seats.owner[2] == Owner::Split);

    seats.ToggleOwner(0);
    seats.ToggleOwner(3);
    seats.ResetOwners();
    for (int t = 0; t < kTeams; ++t)
      CHECK(seats.owner[static_cast<std::size_t>(t)] == Owner::Split);
  }

  // 3. Swapping an owner out of a seat into an empty seat resets old team's owner.
  {
    Seats seats;
    seats.Assign(0, 100);
    seats.ToggleOwner(0);
    CHECK(seats.owner[0] == Owner::Left);
    seats.Assign(4, 100);
    CHECK(seats.id[0] == 0);
    CHECK(seats.id[4] == 100);
    CHECK(seats.owner[0] == Owner::Split);
  }

  // 4. Compose in Split mode: stick/C-stick/L/R isolation, shared buttons, analog max.
  {
    FakePad left;
    left.stickX = 250;
    left.stickY = 10;
    left.substickX = 200;
    left.substickY = 20;
    left.triggerLeft = 100;
    left.triggerRight = 240;
    left.button = static_cast<std::uint16_t>(kBitA | kBitR);  // R on left maps to L!
    left.analogA = 200;
    left.analogB = 0;

    FakePad right;
    right.stickX = 5;
    right.stickY = 250;
    right.substickX = 12;
    right.substickY = 244;
    right.triggerLeft = 220;
    right.triggerRight = 30;
    right.button = static_cast<std::uint16_t>(kBitB | kBitL | kBitStart);  // L on right maps to R!
    right.analogA = 50;
    right.analogB = 255;

    const FakePad out = Compose(left, right, Owner::Split, kBitL, kBitR);
    CHECK(out.isConnected);
    CHECK(out.stickX == 250 && out.stickY == 10);
    CHECK(out.substickX == 12 && out.substickY == 244);
    CHECK(out.triggerLeft == 240);
    CHECK(out.triggerRight == 220);
    CHECK((out.button & kBitA) != 0);
    CHECK((out.button & kBitB) != 0);
    CHECK((out.button & kBitStart) != 0);
    CHECK((out.button & kBitL) != 0);
    CHECK((out.button & kBitR) != 0);
    CHECK(out.analogA == 200);
    CHECK(out.analogB == 255);

    // Full-pad handoff returns the owning side verbatim.
    const FakePad full_l = Compose(left, right, Owner::Left, kBitL, kBitR);
    CHECK(full_l.stickX == 250 && full_l.substickX == 200 && full_l.button == left.button);
    const FakePad full_r = Compose(left, right, Owner::Right, kBitL, kBitR);
    CHECK(full_r.stickX == 5 && full_r.substickX == 12 && full_r.button == right.button);
  }

  // 5. Neutral center (128) when one or both sides are disconnected.
  {
    FakePad left;
    left.isConnected = false;
    left.stickX = 0;
    left.stickY = 0;
    left.button = kBitA;

    FakePad right;
    right.isConnected = true;
    right.substickX = 255;
    right.substickY = 0;
    right.triggerLeft = 180;
    right.button = kBitB;

    const FakePad out = Compose(left, right, Owner::Split, kBitL, kBitR);
    CHECK(out.isConnected);
    CHECK(out.stickX == 128 && out.stickY == 128);
    CHECK(out.substickX == 255 && out.substickY == 0);
    CHECK(out.triggerLeft == 0 && out.triggerRight == 180);
    CHECK((out.button & kBitA) == 0);
    CHECK((out.button & kBitB) != 0);

    FakePad both_off;
    both_off.isConnected = false;
    both_off.stickX = 0;
    both_off.substickX = 0;
    const FakePad off = Compose(both_off, both_off, Owner::Split, kBitL, kBitR);
    CHECK(!off.isConnected);
    CHECK(off.stickX == 128 && off.stickY == 128);
    CHECK(off.substickX == 128 && off.substickY == 128);
  }

  if (g_failed) {
    std::printf("party_input_test: %d of %d checks FAILED\n", g_failed, g_checks);
    return 1;
  }
  std::printf("party_input_test: %d checks OK\n", g_checks);
  return 0;
}
