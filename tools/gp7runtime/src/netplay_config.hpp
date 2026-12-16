// How config.ini's Netplay/* values and the flags become netplay settings. No SDL, no
// sockets: the host's main and the lobby share it.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>

namespace gp7 {

constexpr int kNetplayDelayAuto = -1;     // Netplay::Options::delay: decided at the handshake
constexpr int kNetplayDelayFallback = 2;  // what auto gives with no usable measurement
constexpr int kNetplayDelayMax = 30;      // --netplay-delay's limit
constexpr int kNetplayBufferMax = 20;     // config.ini's Netplay/buffer limit
constexpr double kFieldSeconds = 1.001 / 60.0;  // one VI field, 59.94 Hz

// Netplay/buffer: "auto" is kNetplayDelayAuto, a number of frames (1..20) is that many
// fields of input delay (one frame is one field here). False for anything else.
inline bool BufferToDelay(const std::string &buffer, int *delay) {
  if (buffer == "auto") {
    *delay = kNetplayDelayAuto;
    return true;
  }
  if (buffer.empty() || buffer.size() > 2 ||
      !std::all_of(buffer.begin(), buffer.end(), [](unsigned char c) { return c >= '0' && c <= '9'; }))
    return false;
  const int frames = std::atoi(buffer.c_str());
  if (frames < 1 || frames > kNetplayBufferMax)
    return false;
  *delay = frames;
  return true;
}

// Auto delay from a measured round trip: the input of field F must arrive one way
// (RTT / 2) before field F runs, plus one field of slack for jitter, at least 2 (the
// fixed default) and at most 10. Loopback and a LAN give 2, 100 ms gives 5.
inline int DelayFromRtt(double rtt_seconds) {
  if (!(rtt_seconds > 0))
    return kNetplayDelayFallback;
  const int fields = static_cast<int>(std::ceil(rtt_seconds / 2 / kFieldSeconds)) + 1;
  return std::clamp(fields, kNetplayDelayFallback, 10);
}

// A nickname as sent: printable ASCII only, 1..30 characters, else "Player".
inline std::string CleanNickname(const std::string &nickname) {
  std::string out;
  for (unsigned char c : nickname)
    if (c >= 0x20 && c < 0x7f && out.size() < 30)
      out += static_cast<char>(c);
  return out.empty() ? "Player" : out;
}

} // namespace gp7
