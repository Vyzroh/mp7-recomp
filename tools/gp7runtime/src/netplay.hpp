// Netplay on the native host: two players in lockstep over TCP, without the
// emulator's NetPlay (that one needs the emulator core: its System, serial
// devices, movie and savestates).
//
// Protocol (version 2: save sync added), one TCP connection, messages [type u8][length u32 LE][payload]:
//   tune   before the hello: nickname and delay setting (text), ping/pong round trips
//          (the joiner measures), the joiner's delay decision.
//   card   after the tune messages: the host's memory card and settings memory,
//          one message per save file and an end message (card_sync.hpp); the
//          joiner plays on a session copy of it.
//   hello  the compatibility description (text, one key=value per line); both
//          sides send theirs and compare; a mismatch is refused (exit 12).
//   input  field u64 + 4 pads: the sender's ports' state for that VI field.
//   hash   field u64 + hash u64 of guest RAM (MEM1) after that field.
//   end    field u64 + hash u64 at the end of the run.
//   desync field u64: this side found a RAM difference at that field and stops.
// Each side sends its input for field F + delay at field F and, before the guest
// runs field F, waits for the other side's input for F. Fields 0 to delay are
// neutral on both sides. The host owns ports 1, 3 and 4 (from its local
// ports 1, 2 and 3), the joining player port 2 (from its local port 1).
#pragma once

#include "card_sync.hpp"
#include "exit_codes.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "InputCommon/GCPadStatus.h"

namespace gp7 {

class Core;

namespace netplay_exit {
constexpr int kUnreachable = kExitNetUnreachable;
constexpr int kMismatch = kExitNetMismatch;
constexpr int kDesync = kExitNetDesync;
constexpr int kConnection = kExitNetConnection;
} // namespace netplay_exit

class Netplay {
public:
  struct Options {
    bool host = false;
    std::string address;  // join: the host's address
    int port = 2626;
    int delay = -1;  // fields of input delay; -1 (kNetplayDelayAuto): from the measured round trip
    std::string nickname = "Player";  // told to the other side (title and log; not in the fingerprint)
    int hash_interval = 60;  // fields between RAM checks
    double timeout_seconds = 120;
    // Called about ten times a second while waiting for the other player (a window stays
    // responsive); false gives up (Cancelled()). With it the host waits as long as it takes.
    std::function<bool()> wait;
  };

  explicit Netplay(Options options);
  ~Netplay();

  // Connects (host: waits for one player), swaps nicknames, measures the round trip,
  // settles the input delay, then exchanges the descriptions (`describe(delay)` builds
  // ours once the delay is known). False, with the exit code in *exit_code and a line
  // on stderr, if it fails. The delay: an explicit one on either side wins (two
  // different explicit ones fail the comparison); with both on auto the joiner picks
  // it from the round trip (netplay_config.hpp). The nickname never enters the
  // description, so it can't make two sides incompatible.
  bool Connect(const std::function<std::string(int delay)> &describe, int *exit_code);
  // Save sync, before the hello (card_sync.hpp). The host's `collect` gives its card;
  // the joiner's `apply` installs the received copy (byte-identical, checked by hash).
  // Either returns false, with a line on stderr, to refuse (exit 12). Without them
  // no card is exchanged (both sides must then agree, through the description).
  struct CardExchange {
    std::function<bool(card_sync::Card *card)> collect;
    std::function<bool(const card_sync::Card &card)> apply;
  };
  void SetCardExchange(CardExchange exchange) { m_card = std::move(exchange); }
  // Connect returned false because `wait` said so (exit code 0).
  bool Cancelled() const { return m_cancelled; }
  const std::string &PeerNickname() const { return m_peer_nickname; }
  int Delay() const { return m_options.delay; }
  bool IsHost() const { return m_options.host; }

  // At each VI field, before the guest runs it: sends `local` (this side's ports)
  // for field + delay, the RAM hash every hash_interval fields, and waits for the
  // other side's input for `field`. False on a desync or a lost connection
  // (exit code in ExitCode()).
  bool OnField(std::uint64_t field, const std::array<GCPadStatus, 4> &local, Core &core);
  // The pad at `port` for `field`: the owner's input, neutral up to the delay.
  GCPadStatus Pad(std::uint32_t port, std::uint64_t field) const;
  // Whether this side's local pad goes to `port`.
  bool OwnsPort(std::uint32_t port) const;
  // Local port of this side that feeds `port` (only for owned ports).
  std::uint32_t LocalPortFor(std::uint32_t port) const {
    return m_options.host && port > 1 ? port - 1 : 0;
  }

  // After the run: exchanges the final field and RAM hash. Returns the exit code
  // for the run (0 if both ended at the same field with the same RAM).
  int Finish(std::uint64_t field, Core &core, int run_result);
  int ExitCode() const { return m_exit; }

  static std::uint64_t HashRam(const std::uint8_t *ram, std::size_t size);

private:
  enum Type : std::uint8_t { kHello = 1, kInput = 2, kHash = 3, kEnd = 4, kDesyncFound = 5,
              kTune = 6, kPing = 7, kPong = 8, kDelay = 9, kCardFile = 10, kCardDone = 11 };
  bool ExchangeCard(int *exit_code);
  bool Send(Type type, const std::vector<std::uint8_t> &payload);
  // Reads one message; false on a closed connection or timeout.
  bool Receive(Type *type, std::vector<std::uint8_t> *payload);
  // Handles one received message (input, hash, end).
  bool Handle(Type type, const std::vector<std::uint8_t> &payload);
  bool CheckHashes();
  // `wait`, if there is one; remembers a refusal.
  bool KeepWaiting();
  // One attempt to connect m_socket, without blocking the window; false if it failed.
  bool TryConnect(const void *address, std::size_t size, std::chrono::steady_clock::time_point deadline);
  void Fail(int code) { if (!m_exit) m_exit = code; }
  void Desync(std::uint64_t field);

  Options m_options;
  std::intptr_t m_socket = -1;
  std::intptr_t m_listen = -1;
  int m_exit = 0;
  bool m_cancelled = false;
  // Inputs by field: this side's and the other side's (each only its own ports).
  std::map<std::uint64_t, std::array<GCPadStatus, 4>> m_local, m_peer;
  std::map<std::uint64_t, std::uint64_t> m_own_hashes, m_peer_hashes;
  bool m_peer_ended = false;
  std::uint64_t m_peer_end_field = 0, m_peer_end_hash = 0;
  std::uint64_t m_checks = 0;
  std::string m_peer_nickname;
  double m_rtt = 0;  // seconds, joiner only
  CardExchange m_card;
};

} // namespace gp7
