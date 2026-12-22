// The messages of netplay protocol 3 (netplay.hpp explains who sends what): framing,
// encoding and strict decoding, and the rules for who plays which GameCube port. Standard
// library only and no sockets, so tests/netplay_test.cpp can feed it anything.
//
// Everything that comes from the network passes through here: MessageReader refuses a type
// the other side may not send and a length over that type's limit before it stores the
// payload, and every Decode* returns false for a payload of the wrong shape.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace gp7::net {

constexpr int kProtocolVersion = 3;
constexpr int kPorts = 4;
constexpr int kMaxPlayers = 4;
constexpr std::uint8_t kNobody = 0xFF;  // a port without an owner; also a chat line of the lobby itself
constexpr std::size_t kMaxChatBytes = 200;
constexpr std::size_t kMaxNickBytes = 30;
constexpr std::size_t kMaxFingerprint = 8 * 1024;
constexpr std::size_t kMaxReason = 300;
constexpr std::size_t kPadBytes = 12;

using Bytes = std::vector<std::uint8_t>;
using PadBytes = std::array<std::uint8_t, kPadBytes>;

// Types 1 to 11 were protocol 2's; 6 was the first message it sent.
constexpr std::uint8_t kOldTune = 6;
enum class Type : std::uint8_t {
  Hello = 32,   // joiner: magic, version, nickname, controllers, delay, fingerprint
  Refuse,       // host: code, reason, details; the connection ends. These two keep their
                // place and Hello its first 6 bytes in every later version, so that a
                // different release always gets a clear answer.
  Welcome,      // host: the joiner's player number
  CardFile,     // host: card_sync.hpp
  CardDone,     // host: card_sync.hpp
  CardReady,    // joiner: the card it will play with, as text
  Status,       // joiner: controllers, ready
  Lobby,        // host: every player, the ports, the input delay
  Chat,         // both: from (host's copy), text
  Ping,         // host: a token
  Pong,         // joiner: the token back
  Start,        // host: delay, port owners, connected ports
  Input,        // both: player, field, ports, their pads (the host passes it on)
  Hash,         // both: field, RAM hash
  End,          // both: last field, RAM hash
  Done,         // host: everybody ended the same
  Desync,       // both: field, whose game differs
  Lost,         // host: a player is gone, the game ends
  Leave,        // both: the sender leaves
};

struct Message {
  Type type{};
  Bytes payload;
};

// The largest payload of `type` from the host (or from a joiner); -1 if that side never sends it.
long MaxPayload(std::uint8_t type, bool from_host);

Bytes Frame(Type type, const Bytes &payload);

// Cuts a byte stream into messages.
class MessageReader {
public:
  enum class Result { Message, NeedMore, Bad };
  // `from_host`: what arrives here was sent by the host.
  explicit MessageReader(bool from_host = false) : m_from_host(from_host) {}
  void Feed(const std::uint8_t *data, std::size_t size);
  // Bad (with Error()) stays Bad: the stream can't be trusted any more.
  Result Next(Message *message);
  const std::string &Error() const { return m_error; }
  // The other side speaks protocol 2 or older.
  bool OldProtocol() const { return m_old; }

private:
  bool m_from_host;
  bool m_first = true;
  bool m_old = false;
  std::string m_error;
  Bytes m_buffer;
  std::size_t m_at = 0;
};

// Text from the network: printable characters only (UTF-8; no control, direction or
// invisible characters), cut at `max_bytes` on a character boundary, outer spaces removed.
std::string CleanText(std::string_view text, std::size_t max_bytes);
// The same for several lines ('\n' stays), each cut at `max_bytes`.
std::string CleanLines(std::string_view text, std::size_t max_bytes);

struct Hello {
  int version = kProtocolVersion;
  std::string nickname;
  int controllers = 1;
  int delay = -1;  // -1: auto
  std::string fingerprint;
};
Bytes EncodeHello(const Hello &hello);
// True with only `version` filled for another version (its layout isn't known here).
bool DecodeHello(const Bytes &payload, Hello *hello);

enum class RefuseCode : std::uint8_t { Version = 1, Mismatch = 2, Full = 3, Broken = 4, Closed = 5 };
struct Refusal {
  RefuseCode code = RefuseCode::Broken;
  std::string reason;   // one line for the player
  std::string details;  // lines for the log
};
Bytes EncodeRefuse(const Refusal &refusal);
bool DecodeRefuse(const Bytes &payload, Refusal *refusal);

struct Player {
  int id = 0;  // 0: the host
  std::string nickname;
  int controllers = 1;
  bool ready = false;
  int ping_ms = 0;
};
using Owners = std::array<std::uint8_t, kPorts>;  // player number per port, or kNobody
struct LobbyState {
  std::vector<Player> players;  // by number
  Owners owners{kNobody, kNobody, kNobody, kNobody};
  int delay = 0;
};
Bytes EncodeLobby(const LobbyState &state);
bool DecodeLobby(const Bytes &payload, LobbyState *state);

struct Status {
  int controllers = 1;
  bool ready = false;
};
Bytes EncodeStatus(const Status &status);
bool DecodeStatus(const Bytes &payload, Status *status);

struct Chat {
  int from = kNobody;
  std::string text;
};
Bytes EncodeChat(const Chat &chat);
bool DecodeChat(const Bytes &payload, Chat *chat);

struct Start {
  int delay = 0;
  Owners owners{kNobody, kNobody, kNobody, kNobody};
  std::uint8_t connected = 0;  // bit per port: a controller is there from the first field
};
Bytes EncodeStart(const Start &start);
bool DecodeStart(const Bytes &payload, Start *start);

struct Input {
  int player = 0;
  std::uint64_t field = 0;
  std::uint8_t ports = 0;  // bit per port
  std::array<PadBytes, kPorts> pads{};  // only those in `ports`
};
Bytes EncodeInput(const Input &input);
bool DecodeInput(const Bytes &payload, Input *input);

struct FieldHash {
  std::uint64_t field = 0, hash = 0;
};
Bytes EncodeFieldHash(const FieldHash &value);
bool DecodeFieldHash(const Bytes &payload, FieldHash *value);

struct Notice {  // Desync, Lost
  std::uint64_t field = 0;
  std::string text;
};
Bytes EncodeNotice(const Notice &notice);
bool DecodeNotice(const Bytes &payload, Notice *notice);

Bytes EncodeNumber(std::uint64_t value, int bytes);  // Welcome (1), Ping and Pong (8)
bool DecodeNumber(const Bytes &payload, int bytes, std::uint64_t *value);
Bytes EncodeText(std::string_view text);  // CardReady
std::string DecodeText(const Bytes &payload);

// Why two fingerprints (key=value lines) differ: a sentence for players, and the lines
// that differ for the log. Empty reason if they are equal.
Refusal CompareFingerprints(const std::string &host, const std::string &joiner);

// ---- Ports ----

// Everybody gets one port in player order, then the free ports go to the players'
// further controllers, again in player order: a host with three pads and one joiner play
// 1, 3, 4 and 2.
Owners AutoPorts(const std::vector<Player> &players);
int CountPorts(const Owners &owners, int player);
int UsedPorts(const Owners &owners);
std::uint8_t PortMask(const Owners &owners, int player);
// Gives `port` to `player` (or to kNobody). A player whose controllers are all in use
// swaps: the last port they had goes to the port's old owner. False if nothing changed.
bool AssignPort(Owners *owners, const std::vector<Player> &players, int port, int player);
// After player `changed` joined, left or changed their controllers, with ports set by hand:
// takes back what can't be played and gives that player's controllers the free ports.
void RepairPorts(Owners *owners, const std::vector<Player> &players, int changed);

} // namespace gp7::net
