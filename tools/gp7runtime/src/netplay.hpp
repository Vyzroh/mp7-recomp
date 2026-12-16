// Netplay on the native host: two players in lockstep over TCP, without the
// emulator's NetPlay (that one needs the emulator core: its System, serial
// devices, movie and savestates).
//
// Protocol (version 1), one TCP connection, messages [type u8][length u32 LE][payload]:
//   hello  the compatibility description (text, one key=value per line); both
//          sides send theirs and compare; a mismatch is refused (exit 12).
//   input  field u64 + 4 pads: the sender's ports' state for that VI field.
//   hash   field u64 + hash u64 of guest RAM (MEM1) after that field.
//   end    field u64 + hash u64 at the end of the run.
//   desync field u64: this side found a RAM difference at that field and stops.
// Each side sends its input for field F + delay at field F and, before the guest
// runs field F, waits for the other side's input for F. Fields 0 to delay are
// neutral on both sides. The host owns ports 1, 3 and 4 (its local ports 1,
// 3, 4), the joining player port 2 (from its local port 1).
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "InputCommon/GCPadStatus.h"

namespace gp7 {

class Core;

namespace netplay_exit {
// The same numbers as the launcher's exit_codes in recomplauncher.json.
constexpr int kUnreachable = 10;  // couldn't connect, or the handshake didn't come
constexpr int kMismatch = 12;  // the other side's game, module, overlays or settings differ
constexpr int kDesync = 17;    // guest RAM differs (netplay: desync at field N)
constexpr int kConnection = 18;  // the other side left or stopped answering during the game
} // namespace netplay_exit

class Netplay {
public:
  struct Options {
    bool host = false;
    std::string address;  // join: the host's address
    int port = 2626;
    int delay = 2;  // fields of input delay
    int hash_interval = 60;  // fields between RAM checks
    double timeout_seconds = 120;
  };

  explicit Netplay(Options options);
  ~Netplay();

  // Connects (host: waits for one player) and exchanges the descriptions. False,
  // with the exit code in *exit_code and a line on stderr, if it fails.
  bool Connect(const std::string &description, int *exit_code);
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
  std::uint32_t LocalPortFor(std::uint32_t port) const { return m_options.host ? port : 0; }

  // After the run: exchanges the final field and RAM hash. Returns the exit code
  // for the run (0 if both ended at the same field with the same RAM).
  int Finish(std::uint64_t field, Core &core, int run_result);
  int ExitCode() const { return m_exit; }

  static std::uint64_t HashRam(const std::uint8_t *ram, std::size_t size);

private:
  enum Type : std::uint8_t { kHello = 1, kInput = 2, kHash = 3, kEnd = 4, kDesyncFound = 5 };
  bool Send(Type type, const std::vector<std::uint8_t> &payload);
  // Reads one message; false on a closed connection or timeout.
  bool Receive(Type *type, std::vector<std::uint8_t> *payload);
  // Handles one received message (input, hash, end).
  bool Handle(Type type, const std::vector<std::uint8_t> &payload);
  bool CheckHashes();
  void Fail(int code) { if (!m_exit) m_exit = code; }
  void Desync(std::uint64_t field);

  Options m_options;
  std::intptr_t m_socket = -1;
  std::intptr_t m_listen = -1;
  int m_exit = 0;
  // Inputs by field: this side's and the other side's (each only its own ports).
  std::map<std::uint64_t, std::array<GCPadStatus, 4>> m_local, m_peer;
  std::map<std::uint64_t, std::uint64_t> m_own_hashes, m_peer_hashes;
  bool m_peer_ended = false;
  std::uint64_t m_peer_end_field = 0, m_peer_end_hash = 0;
  std::uint64_t m_checks = 0;
};

} // namespace gp7
