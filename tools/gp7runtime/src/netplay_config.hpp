// How config.ini's Netplay/* values and the flags become netplay settings. No SDL, no
// sockets: the host's main and the lobby share it.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

namespace gp7 {

constexpr int kNetplayDelayAuto = -1;     // Netplay::Options::delay: decided at the handshake
constexpr int kNetplayDelayFallback = 2;  // what auto gives with no usable measurement
constexpr int kNetplayDelayMax = 30;      // --netplay-delay's limit
constexpr int kNetplayBufferMax = 20;     // config.ini's Netplay/buffer limit
constexpr double kFieldSeconds = 1.001 / 60.0;  // one VI field, 59.94 Hz (USA, Japan)
constexpr double kPalFieldSeconds = 1.0 / 50.0;  // the European game's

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
inline int DelayFromRtt(double rtt_seconds, double field_seconds = kFieldSeconds) {
  if (!(rtt_seconds > 0))
    return kNetplayDelayFallback;
  const int fields = static_cast<int>(std::ceil(rtt_seconds / 2 / field_seconds)) + 1;
  return std::clamp(fields, kNetplayDelayFallback, 10);
}

// Auto delay for a party: input between two joined players travels through the host, so the
// worst way is half of the two slowest round trips together. The host passes input on
// between its own fields, which can cost one field more; at most kNetplayBufferMax.
inline int DelayForParty(std::vector<double> rtts_seconds, double field_seconds = kFieldSeconds) {
  if (rtts_seconds.size() < 2)
    return DelayFromRtt(rtts_seconds.empty() ? 0 : rtts_seconds[0], field_seconds);
  std::sort(rtts_seconds.rbegin(), rtts_seconds.rend());
  const double worst = std::max(0.0, rtts_seconds[0]) + std::max(0.0, rtts_seconds[1]);
  const int fields = static_cast<int>(std::ceil(std::min(worst, 10.0) / 2 / field_seconds)) + 2;
  return std::clamp(fields, kNetplayDelayFallback, kNetplayBufferMax);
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
