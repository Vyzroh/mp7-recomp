// Netplay on the native host: 2 to 4 PCs in lockstep over TCP, without the emulator's
// NetPlay (that one needs the emulator core: its System, serial devices, movie and
// savestates).
//
// A star: every joiner has one connection, to the host, and the host passes the joiners'
// input on to the others. Protocol 3; the messages and their limits are in
// netplay_protocol.hpp.
//
//   Joining   Both sides say hello (version); the joiner adds its nickname, controllers,
//             input delay and fingerprint (what both games must share, main.cpp). The host
//             answers with a refusal and its reason, or with the joiner's number and the
//             host's memory card (card_sync.hpp). The joiner installs a session copy and
//             reports the card it will play with; only then is it in the party.
//   Lobby     The host owns the state (players, ports, delay) and sends it to everybody
//             after a change. Joiners send ready, their controllers and chat. The host
//             pings; a joiner that stays silent is dropped.
//   Start     The host sends the delay and the port owners. Without a lobby
//             (Options::players) it does so as soon as that many players are there.
//   Game      At field F each PC sends the pads of its ports for field F + delay, and runs
//             a field only once it has every player's input for it. Fields up to the delay
//             are neutral. Every hash_interval fields each joiner compares its RAM hash
//             with the host's and the host compares all of them, so all players are compared.
//   End       Everybody sends its last field and RAM hash; the host confirms (done).
//
// All sockets are non-blocking and everything happens in Poll(), so a slow or silent
// player holds up nobody else's lobby.
#pragma once

#include "card_sync.hpp"
#include "exit_codes.hpp"
#include "netplay_config.hpp"
#include "netplay_protocol.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "InputCommon/GCPadStatus.h"

namespace gp7 {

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
    int delay = -1;  // fields of input delay; -1 (kNetplayDelayAuto): from the measured round trips
    std::string nickname = "Player";  // told to the others (not in the fingerprint)
    int hash_interval = 60;  // fields between RAM checks
    double field_seconds = kFieldSeconds;  // the game's field length, for the automatic delay
    double timeout_seconds = 120;  // to connect, and for the others' input during the game
    double silence_seconds = 30;   // in the lobby: a player who sends nothing for so long is gone
    double hello_seconds = 10;     // a connection that doesn't say hello
    // Host without a lobby: start as soon as this many players (2-4, the host included) are
    // there. 0: a lobby, StartParty() starts.
    int players = 2;
    int max_players = net::kMaxPlayers;  // lobby
    // How many of this PC's controllers take part (1-4); 0: what `controllers` counts.
    int pads = 0;
    std::function<int()> controllers;
    // Called about ten times a second while waiting for others (a window stays responsive);
    // false gives up (Cancelled()). With it Connect waits for players as long as it takes.
    std::function<bool()> wait;
    // Called with true while OnField is blocked waiting for another player's input, false when done.
    std::function<void(bool)> on_waiting;
  };
  enum class State {
    Connecting,  // joiner: no connection yet
    Joining,     // joiner: hello and save sync
    Lobby,       // in the party
    Playing,     // the party started
    Failed,      // ended; Reason() and ExitCode() say why
  };
  // Save sync (card_sync.hpp). The host's `collect` gives its card; the joiner's `apply`
  // installs the received copy. Either returns false, with `error`, to give up (exit 12).
  // `describe` (both) names the card this side will play with, read back from where it is;
  // the host compares the joiner's text with its own.
  struct CardExchange {
    std::function<bool(card_sync::Card *card, std::string *error)> collect;
    std::function<bool(const card_sync::Card &card, std::string *error)> apply;
    std::function<std::string()> describe;
  };
  struct ChatLine {
    std::string from;  // empty: a line of the lobby itself
    std::string text;
  };

  explicit Netplay(Options options);
  ~Netplay();
  Netplay(const Netplay &) = delete;
  Netplay &operator=(const Netplay &) = delete;

  // Starts listening (host) or connecting (joiner). `fingerprint`: key=value lines that must
  // be the same on every PC. False (State::Failed) if that isn't possible.
  bool Open(std::string fingerprint, CardExchange card);
  // Open, then Poll until the party starts; without a lobby. False if it didn't, with the
  // exit code in *exit_code (0 if `wait` gave up) and the reason on stderr.
  bool Connect(std::string fingerprint, CardExchange card, int *exit_code);
  // Handles what arrived and sends what is due; waits up to `wait_ms` for something to arrive.
  void Poll(int wait_ms);

  // ---- The lobby (State::Lobby; before it only what is there yet) ----
  State GetState() const { return m_state; }
  bool IsHost() const { return m_options.host; }
  int Self() const { return m_self; }
  const net::LobbyState &Lobby() const { return m_lobby; }
  const std::deque<ChatLine> &ChatLog() const { return m_chat; }  // the last kMaxChatLines
  static constexpr std::size_t kMaxChatLines = 100;
  bool Ready() const { return m_ready; }
  void SetReady(bool ready);
  void SetControllers(int count);  // 1-4; ignored with Options::pads
  bool Say(const std::string &text);  // false if nothing printable is left of it
  // Host: gives `port` (0-3) to a player number, or to net::kNobody.
  bool AssignPort(int port, int player);
  // Host: true if StartParty would start; else *why has the reason, for the player.
  bool CanStart(std::string *why = nullptr) const;
  bool StartParty();
  // Tells the others and ends (lobby and game). The run's own exit code stays.
  void Quit();

  // Connect returned false because `wait` said so, or Quit() was called.
  bool Cancelled() const { return m_cancelled; }
  const std::string &Reason() const { return m_reason; }  // State::Failed, for the player
  int ExitCode() const { return m_exit; }
  std::string PeerNames() const;  // "Toad, Luigi"
  int Delay() const { return m_delay; }

  // ---- The game ----
  // At each VI field, before the guest runs it: sends `local` (this PC's controllers) for
  // field + delay, the hash of `ram` every hash_interval fields, and waits for the others'
  // input for `field`. False on a desync, a lost player or after Quit().
  bool OnField(std::uint64_t field, const std::array<GCPadStatus, 4> &local, const std::uint8_t *ram,
               std::size_t ram_size);
  // The pad at `port` for `field`: the owner's input, neutral up to the delay.
  GCPadStatus Pad(std::uint32_t port, std::uint64_t field) const;
  bool OwnsPort(std::uint32_t port) const;
  // This PC's controller (0-3) that plays `port` (only for its own ports).
  std::uint32_t LocalPortFor(std::uint32_t port) const;
  // How many controllers this PC brought.
  int LocalPads() const { return m_pads; }
  // After the run: compares the last field and RAM hash of all players. Returns the exit
  // code for the run (run_result if all ended the same).
  int Finish(std::uint64_t field, const std::uint8_t *ram, std::size_t ram_size, int run_result);

  static std::uint64_t HashRam(const std::uint8_t *ram, std::size_t size);

private:
  using Clock = std::chrono::steady_clock;
  struct Peer;  // a connection and, once it is in the party, its player
  struct FieldInput {
    std::array<GCPadStatus, 4> pads{};
    std::uint8_t players = 0;  // bit per player whose input is here
  };
  struct Progress {  // of a player during the game
    std::uint64_t input = 0;  // the last field with input
    std::uint64_t hashed = 0;
    std::map<std::uint64_t, std::uint64_t> hashes;  // not compared yet
    bool ended = false;
    std::uint64_t end_field = 0, end_hash = 0;
  };

  bool Listen();
  void StartConnecting();
  void PollConnecting();
  void Accept();
  void Read(Peer &peer);
  void Flush(Peer &peer);
  void Send(Peer &peer, net::Type type, const net::Bytes &payload);
  void Broadcast(net::Type type, const net::Bytes &payload, const Peer *except = nullptr);
  void Handle(Peer &peer, const net::Message &message);
  void HandleAsHost(Peer &peer, const net::Message &message);
  void HandleAsJoiner(Peer &peer, const net::Message &message);
  void HandleHello(Peer &peer, const net::Message &message);
  void HandleGame(Peer &peer, const net::Message &message);
  void Refuse(Peer &peer, net::Refusal refusal, const std::string &who);
  // The connection is over: `why` completes "<name> ...".
  void Gone(Peer &peer, const std::string &why);
  void Protocol(Peer &peer, const std::string &what);  // it sent something it may not
  void SendCard(Peer &peer);
  void Tick();
  void PlayersChanged(int changed);
  void UpdateDelay();
  void BeginGame(const net::Start &start);
  void SystemLine(const std::string &text);
  void AddChat(std::string from, std::string text);
  void Fail(int code, const std::string &reason);
  void EndGame(int code, net::Type type, const net::Notice &notice, const Peer *except);
  bool CheckHashes();
  bool KeepWaiting();
  std::string NameOf(int player) const;
  int CountControllers() const;
  std::uint64_t MaxField() const;

  Options m_options;
  State m_state = State::Connecting;
  int m_exit = 0;
  bool m_cancelled = false;
  std::string m_reason;
  std::string m_fingerprint, m_card_text;
  CardExchange m_exchange;
  card_sync::Card m_card;  // host: what it sends; joiner: what arrives
  std::size_t m_card_bytes = 0;

  std::intptr_t m_listen = -1;
  std::vector<std::unique_ptr<Peer>> m_peers;  // host: every connection; joiner: the host
  struct Target;  // joiner: the host's resolved address
  std::unique_ptr<Target> m_target;
  Clock::time_point m_opened, m_retry, m_last_wait, m_lobby_sent;

  int m_self = 0;
  int m_pads = 1;
  int m_hello_pads = 1;  // joiner: what the hello said
  bool m_ready = false;
  bool m_by_hand = false;  // host: ports were assigned by hand
  bool m_lobby_dirty = false;
  net::LobbyState m_lobby;
  std::deque<ChatLine> m_chat;

  net::Owners m_owners{net::kNobody, net::kNobody, net::kNobody, net::kNobody};
  std::uint8_t m_connected = 0;
  int m_delay = 0;
  std::uint64_t m_field = 0;
  std::map<std::uint64_t, FieldInput> m_inputs;
  std::map<std::uint64_t, std::uint64_t> m_own_hashes;
  std::array<Progress, net::kMaxPlayers> m_progress;
  std::uint8_t m_players = 0;  // bit per player in the game
  bool m_all_done = false;     // joiner: the host's confirmation
  std::uint64_t m_checks = 0;
};

} // namespace gp7
