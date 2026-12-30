// SPDX-License-Identifier: GPL-3.0-or-later
// Header-only 8-controller multiplexer for Mario Party 7's 8-player modes.
// Pure C++20 with no SDL dependency so unit tests run everywhere.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace gp7::party {

using Device = std::uint32_t;

inline constexpr int kSeats = 8;
inline constexpr int kTeams = 4;

enum class Owner {
  Split,
  Left,
  Right,
};

struct Seats {
  // Seat 2*team is Left (control stick / L), seat 2*team+1 is Right (C-stick / R).
  // 0 means empty.
  std::array<Device, kSeats> id{};
  std::array<Owner, kTeams> owner{};

  int Find(Device device) const {
    if (device == 0)
      return -1;
    for (int i = 0; i < kSeats; ++i) {
      if (id[static_cast<std::size_t>(i)] == device)
        return i;
    }
    return -1;
  }

  // Assigns `device` to `seat`. If `device` already occupies another seat, swaps the two
  // seats so neither controller is dropped. Resets team ownership if a seat becomes empty.
  void Assign(int seat, Device device) {
    if (seat < 0 || seat >= kSeats)
      return;
    const auto s = static_cast<std::size_t>(seat);
    if (device == 0) {
      const Device prev = id[s];
      if (prev != 0)
        Remove(prev);
      return;
    }
    const int old_seat = Find(device);
    if (old_seat == seat)
      return;
    if (old_seat >= 0) {
      const auto o = static_cast<std::size_t>(old_seat);
      std::swap(id[o], id[s]);
      if (id[o] == 0) {
        const Owner side = (old_seat % 2 == 0) ? Owner::Left : Owner::Right;
        if (owner[static_cast<std::size_t>(old_seat / 2)] == side)
          owner[static_cast<std::size_t>(old_seat / 2)] = Owner::Split;
      }
      if (id[s] == 0) {
        const Owner side = (seat % 2 == 0) ? Owner::Left : Owner::Right;
        if (owner[static_cast<std::size_t>(seat / 2)] == side)
          owner[static_cast<std::size_t>(seat / 2)] = Owner::Split;
      }
    } else {
      id[s] = device;
    }
  }

  // Clears the seat holding `device` and resets that team's ownership if that seat held it.
  void Remove(Device device) {
    const int seat = Find(device);
    if (seat < 0)
      return;
    id[static_cast<std::size_t>(seat)] = 0;
    const int team = seat / 2;
    const Owner side = (seat % 2 == 0) ? Owner::Left : Owner::Right;
    if (owner[static_cast<std::size_t>(team)] == side)
      owner[static_cast<std::size_t>(team)] = Owner::Split;
  }

  int Count() const {
    int count = 0;
    for (Device d : id) {
      if (d != 0)
        ++count;
    }
    return count;
  }

  int FirstEmpty() const {
    for (int i = 0; i < kSeats; ++i) {
      if (id[static_cast<std::size_t>(i)] == 0)
        return i;
    }
    return -1;
  }

  void Clear() {
    id.fill(0);
    owner.fill(Owner::Split);
  }

  void ResetOwners() { owner.fill(Owner::Split); }

  // Toggles full-pad ownership for the team containing `seat` between that seat's side
  // and Split mode. Returns the new owner for that team.
  Owner ToggleOwner(int seat) {
    if (seat < 0 || seat >= kSeats)
      return Owner::Split;
    const auto team = static_cast<std::size_t>(seat / 2);
    const Owner side = (seat % 2 == 0) ? Owner::Left : Owner::Right;
    owner[team] = (owner[team] == side) ? Owner::Split : side;
    return owner[team];
  }
};

// Combines a left and right pad into a single GameCube port state.
// In Left/Right mode, returns that side directly.
// In Split mode, left drives stickX/Y + triggerLeft (and bit_l), right drives substickX/Y +
// triggerRight (and bit_r), and non-trigger buttons are ORed together. A disconnected side
// leaves its stick centered at 128.
template <class Pad>
Pad Compose(const Pad &left, const Pad &right, Owner owner, std::uint16_t bit_l,
            std::uint16_t bit_r) {
  if (owner == Owner::Left)
    return left;
  if (owner == Owner::Right)
    return right;

  Pad result{};
  result.isConnected = left.isConnected || right.isConnected;
  result.stickX = 128;
  result.stickY = 128;
  result.substickX = 128;
  result.substickY = 128;
  result.triggerLeft = 0;
  result.triggerRight = 0;
  result.analogA = 0;
  result.analogB = 0;
  result.button = 0;

  const std::uint16_t trigger_mask = static_cast<std::uint16_t>(bit_l | bit_r);
  if (left.isConnected) {
    result.stickX = left.stickX;
    result.stickY = left.stickY;
    result.triggerLeft = std::max(left.triggerLeft, left.triggerRight);
    result.button = static_cast<std::uint16_t>(result.button | (left.button & ~trigger_mask));
    if ((left.button & trigger_mask) != 0)
      result.button = static_cast<std::uint16_t>(result.button | bit_l);
    result.analogA = left.analogA;
    result.analogB = left.analogB;
  }
  if (right.isConnected) {
    result.substickX = right.substickX;
    result.substickY = right.substickY;
    result.triggerRight = std::max(right.triggerLeft, right.triggerRight);
    result.button = static_cast<std::uint16_t>(result.button | (right.button & ~trigger_mask));
    if ((right.button & trigger_mask) != 0)
      result.button = static_cast<std::uint16_t>(result.button | bit_r);
    result.analogA = std::max(result.analogA, right.analogA);
    result.analogB = std::max(result.analogB, right.analogB);
  }
  return result;
}

}  // namespace gp7::party
