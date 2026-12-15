// How long the console's disc drive needs, for GameCube discs. The model and its
// constants are the emulator's (Source/Core/Core/HW/DVD/DVDMath.cpp, Copyright
// 2017 Dolphin Emulator Project, GPL-2.0-or-later), with the Wii parts and the
// logging left out, so that both hosts compute the same times.
#pragma once

#include <cmath>
#include <cstdint>

namespace mp7::dvd_math {

// The size of the first Wii disc layer in bytes; GameCube discs have the same density.
constexpr std::uint64_t kLayerSize = 0x118240000;
constexpr double kInnerRadius = 0.024;       // 24 mm
constexpr double kWiiOuterRadius = 0.058;    // 58 mm
constexpr double kOuterRadius = 0.038;       // 38 mm
constexpr double kTrackPitch = 0.00000074;   // 0.74 um
constexpr double kInnerReadSpeed = 1024 * 1024 * 2.1;    // bytes/s
constexpr double kOuterReadSpeed = 1024 * 1024 * 3.325;  // bytes/s
constexpr double kRotationsPerSecond = 28.5;
constexpr double kShortSeekMaxDistance = 0.001;  // 1 mm
constexpr double kShortSeekConstant = 0.035;     // seconds
constexpr double kShortSeekVelocityInverse = 50;  // s/m
constexpr double kLongSeekConstant = 0.075;      // seconds
constexpr double kLongSeekVelocityInverse = 4.5;  // s/m

// Radius of a byte offset, from the area of the rolled-up track.
inline double PhysicalPosition(std::uint64_t offset) {
  offset %= kLayerSize * 2;
  if (offset > kLayerSize)
    offset = kLayerSize * 2 - offset;
  return std::sqrt(static_cast<double>(offset) / kLayerSize *
                       (kWiiOuterRadius * kWiiOuterRadius - kInnerRadius * kInnerRadius) +
                   kInnerRadius * kInnerRadius);
}

// Seconds to move the head from one offset to another.
inline double SeekTime(std::uint64_t from, std::uint64_t to) {
  const double distance = std::fabs(PhysicalPosition(from) - PhysicalPosition(to));
  if (distance < kShortSeekMaxDistance)
    return distance * kShortSeekVelocityInverse + kShortSeekConstant;
  return distance * kLongSeekVelocityInverse + kLongSeekConstant;
}

// Seconds until the disc has turned to `offset`, starting at `time` seconds.
inline double RotationalLatency(std::uint64_t offset, double time) {
  constexpr double kMaxAngle = 1;
  const double target = std::fmod(PhysicalPosition(offset) / kTrackPitch * kMaxAngle, kMaxAngle);
  const double start = std::fmod(time * kRotationsPerSecond * kMaxAngle, kMaxAngle);
  const double difference = std::fmod(target + kMaxAngle - start, kMaxAngle);
  return difference / kMaxAngle / kRotationsPerSecond;
}

// Seconds to stream `length` bytes, without seeking.
inline double RawReadTime(std::uint64_t offset, std::uint64_t length) {
  const double position = PhysicalPosition(offset + length / 2);
  const double speed = (position - kInnerRadius) / (kOuterRadius - kInnerRadius) *
                           (kOuterReadSpeed - kInnerReadSpeed) +
                       kInnerReadSpeed;
  return length / speed;
}

} // namespace mp7::dvd_math
