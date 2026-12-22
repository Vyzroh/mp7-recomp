// Netplay protocol 3 (netplay_protocol.hpp).
#include "netplay_protocol.hpp"

#include <algorithm>
#include <cstring>
#include <set>

#include "card_sync.hpp"
#include "netplay_config.hpp"

namespace gp7::net {
namespace {

constexpr char kMagic[4] = {'G', 'P', '7', 'N'};

void Put(Bytes *out, std::uint64_t value, int bytes) {
  for (int i = 0; i < bytes; ++i)
    out->push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}

// Length-prefixed text; the length has 2 bytes.
void PutText(Bytes *out, std::string_view text) {
  Put(out, text.size(), 2);
  out->insert(out->end(), text.begin(), text.end());
}

// Reads a payload from the front; any read past the end makes it bad.
class Cursor {
public:
  explicit Cursor(const Bytes &data) : m_data(data) {}
  std::uint64_t Number(int bytes) {
    if (!Have(static_cast<std::size_t>(bytes)))
      return 0;
    std::uint64_t value = 0;
    for (int i = bytes - 1; i >= 0; --i)
      value = value << 8 | m_data[m_at + static_cast<std::size_t>(i)];
    m_at += static_cast<std::size_t>(bytes);
    return value;
  }
  std::string Text(std::size_t max) {
    const std::size_t size = static_cast<std::size_t>(Number(2));
    if (size > max)
      m_ok = false;
    if (!Have(size))
      return {};
    std::string text(m_data.begin() + static_cast<std::ptrdiff_t>(m_at),
                     m_data.begin() + static_cast<std::ptrdiff_t>(m_at + size));
    m_at += size;
    return text;
  }
  void Copy(std::uint8_t *to, std::size_t size) {
    if (!Have(size))
      return;
    std::memcpy(to, m_data.data() + m_at, size);
    m_at += size;
  }
  bool Ok() const { return m_ok; }
  // Everything was there and nothing is left over.
  bool Finished() const { return m_ok && m_at == m_data.size(); }

private:
  bool Have(std::size_t size) {
    if (!m_ok || m_data.size() - m_at < size)
      m_ok = false;
    return m_ok;
  }
  const Bytes &m_data;
  std::size_t m_at = 0;
  bool m_ok = true;
};

bool ValidOwners(const Owners &owners) {
  return std::all_of(owners.begin(), owners.end(),
                     [](std::uint8_t owner) { return owner == kNobody || owner < kMaxPlayers; });
}

// One UTF-8 character at `at`; its length, 0 if it is broken.
std::size_t DecodeUtf8(std::string_view text, std::size_t at, char32_t *out) {
  const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(text[i]); };
  const unsigned char first = byte(at);
  std::size_t size = first < 0x80 ? 1 : first >= 0xC2 && first < 0xE0 ? 2 : (first & 0xF0) == 0xE0 ? 3
                     : first >= 0xF0 && first < 0xF5 ? 4 : 0;
  if (!size || at + size > text.size())
    return 0;
  char32_t value = size == 1 ? first : first & (0x7F >> size);
  for (std::size_t i = 1; i < size; ++i) {
    if ((byte(at + i) & 0xC0) != 0x80)
      return 0;
    value = value << 6 | (byte(at + i) & 0x3F);
  }
  if ((size == 3 && value < 0x800) || (size == 4 && (value < 0x10000 || value > 0x10FFFF)) ||
      (value >= 0xD800 && value < 0xE000))
    return 0;
  *out = value;
  return size;
}

bool Printable(char32_t c) {
  if (c < 0x20 || (c >= 0x7F && c < 0xA0) || c == 0xAD)
    return false;
  // Invisible characters and those that turn the text's direction around.
  if ((c >= 0x200B && c <= 0x200F) || (c >= 0x2028 && c <= 0x202E) || (c >= 0x2060 && c <= 0x206F) ||
      c == 0x061C || c == 0xFEFF || (c >= 0xFFF0 && c <= 0xFFFB) || (c & 0xFFFE) == 0xFFFE ||
      (c >= 0xE000 && c < 0xF900) || c >= 0xE0000)
    return false;
  return true;
}

} // namespace

long MaxPayload(std::uint8_t type, bool from_host) {
  const auto host = [&](long size) { return from_host ? size : -1; };
  const auto joiner = [&](long size) { return from_host ? -1 : size; };
  constexpr long kInput = 1 + 8 + 1 + kPorts * static_cast<long>(kPadBytes);
  switch (static_cast<Type>(type)) {
  case Type::Hello: return joiner(static_cast<long>(64 + kMaxNickBytes + kMaxFingerprint));
  case Type::Refuse: return host(static_cast<long>(16 + kMaxReason + 2 * kMaxFingerprint));
  case Type::Welcome: return host(1);
  case Type::CardFile: return host(static_cast<long>(card_sync::kMaxFile + 512));
  case Type::CardDone: return host(256);
  case Type::CardReady: return joiner(512);
  case Type::Status: return joiner(2);
  case Type::Lobby: return host(256);
  case Type::Chat: return static_cast<long>(8 + kMaxChatBytes);
  case Type::Ping: return host(8);
  case Type::Pong: return joiner(8);
  case Type::Start: return host(6);
  case Type::Input: return kInput;
  case Type::Hash:
  case Type::End: return 16;
  case Type::Done: return host(0);
  case Type::Desync: return static_cast<long>(10 + kMaxReason);
  case Type::Lost: return host(static_cast<long>(10 + kMaxReason));
  case Type::Leave: return 0;
  }
  return -1;
}

Bytes Frame(Type type, const Bytes &payload) {
  Bytes out;
  out.reserve(payload.size() + 5);
  out.push_back(static_cast<std::uint8_t>(type));
  Put(&out, payload.size(), 4);
  out.insert(out.end(), payload.begin(), payload.end());
  return out;
}

void MessageReader::Feed(const std::uint8_t *data, std::size_t size) {
  if (!m_error.empty())
    return;
  if (m_at > 0 && (m_at == m_buffer.size() || m_at > 64 * 1024)) {
    m_buffer.erase(m_buffer.begin(), m_buffer.begin() + static_cast<std::ptrdiff_t>(m_at));
    m_at = 0;
  }
  m_buffer.insert(m_buffer.end(), data, data + size);
}

MessageReader::Result MessageReader::Next(Message *message) {
  if (!m_error.empty())
    return Result::Bad;
  const std::size_t have = m_buffer.size() - m_at;
  if (have < 1)
    return Result::NeedMore;
  const std::uint8_t *p = m_buffer.data() + m_at;
  if (m_first && p[0] == kOldTune) {
    m_old = true;
    m_error = "netplay protocol 2";
    return Result::Bad;
  }
  const long limit = MaxPayload(p[0], m_from_host);
  const auto type = static_cast<Type>(p[0]);
  if (limit < 0 || (m_first && type != Type::Hello && type != Type::Refuse && type != Type::Welcome)) {
    m_error = "unexpected message " + std::to_string(p[0]);
    return Result::Bad;
  }
  if (have < 5)
    return Result::NeedMore;
  const std::uint32_t length = p[1] | p[2] << 8 | p[3] << 16 | std::uint32_t{p[4]} << 24;
  if (length > static_cast<std::uint32_t>(limit)) {
    m_error = "message " + std::to_string(p[0]) + " of " + std::to_string(length) + " bytes is too long";
    return Result::Bad;
  }
  if (have < 5 + std::size_t{length})
    return Result::NeedMore;
  message->type = type;
  message->payload.assign(p + 5, p + 5 + length);
  m_at += 5 + std::size_t{length};
  m_first = false;
  return Result::Message;
}

std::string CleanText(std::string_view text, std::size_t max_bytes) {
  std::string out;
  for (std::size_t at = 0; at < text.size();) {
    char32_t c = 0;
    const std::size_t size = DecodeUtf8(text, at, &c);
    if (!size) {
      ++at;
      continue;
    }
    if (Printable(c) && !(out.empty() && c == ' ')) {
      if (out.size() + size > max_bytes)
        break;
      out.append(text.substr(at, size));
    }
    at += size;
  }
  while (!out.empty() && out.back() == ' ')
    out.pop_back();
  return out;
}

std::string CleanLines(std::string_view text, std::size_t max_bytes) {
  std::string out;
  while (!text.empty()) {
    const std::size_t end = text.find('\n');
    const std::string line = CleanText(text.substr(0, end), max_bytes);
    if (!line.empty())
      out += line + '\n';
    if (end == std::string_view::npos)
      break;
    text.remove_prefix(end + 1);
  }
  return out;
}

Bytes EncodeHello(const Hello &hello) {
  Bytes out(kMagic, kMagic + 4);
  Put(&out, static_cast<std::uint64_t>(hello.version), 2);
  PutText(&out, hello.nickname);
  Put(&out, static_cast<std::uint64_t>(hello.controllers), 1);
  Put(&out, static_cast<std::uint8_t>(hello.delay), 1);
  PutText(&out, hello.fingerprint);
  return out;
}

bool DecodeHello(const Bytes &payload, Hello *hello) {
  Cursor in(payload);
  std::uint8_t magic[4] = {};
  in.Copy(magic, 4);
  hello->version = static_cast<int>(in.Number(2));
  if (!in.Ok() || std::memcmp(magic, kMagic, 4) != 0)
    return false;
  if (hello->version != kProtocolVersion)
    return true;
  hello->nickname = CleanNickname(in.Text(kMaxNickBytes));
  hello->controllers = static_cast<int>(in.Number(1));
  const auto delay = static_cast<std::uint8_t>(in.Number(1));
  hello->delay = delay == 0xFF ? kNetplayDelayAuto : delay;
  hello->fingerprint = CleanLines(in.Text(kMaxFingerprint), kMaxFingerprint);
  return in.Finished() && hello->controllers >= 1 && hello->controllers <= kPorts &&
         hello->delay <= kNetplayDelayMax;
}

Bytes EncodeRefuse(const Refusal &refusal) {
  Bytes out;
  Put(&out, static_cast<std::uint8_t>(refusal.code), 1);
  PutText(&out, std::string_view(refusal.reason).substr(0, kMaxReason));
  PutText(&out, std::string_view(refusal.details).substr(0, 2 * kMaxFingerprint));
  return out;
}

bool DecodeRefuse(const Bytes &payload, Refusal *refusal) {
  Cursor in(payload);
  const auto code = in.Number(1);
  refusal->reason = CleanText(in.Text(kMaxReason), kMaxReason);
  refusal->details = CleanLines(in.Text(2 * kMaxFingerprint), kMaxFingerprint);
  refusal->code = static_cast<RefuseCode>(code);
  return in.Finished() && code >= 1 && code <= 5;
}

Bytes EncodeLobby(const LobbyState &state) {
  Bytes out;
  Put(&out, static_cast<std::uint64_t>(state.delay), 1);
  out.insert(out.end(), state.owners.begin(), state.owners.end());
  Put(&out, state.players.size(), 1);
  for (const Player &player : state.players) {
    Put(&out, static_cast<std::uint64_t>(player.id), 1);
    Put(&out, static_cast<std::uint64_t>(player.controllers), 1);
    Put(&out, player.ready ? 1 : 0, 1);
    Put(&out, static_cast<std::uint64_t>(std::clamp(player.ping_ms, 0, 0xFFFF)), 2);
    PutText(&out, player.nickname);
  }
  return out;
}

bool DecodeLobby(const Bytes &payload, LobbyState *state) {
  Cursor in(payload);
  state->delay = static_cast<int>(in.Number(1));
  in.Copy(state->owners.data(), state->owners.size());
  const auto count = in.Number(1);
  if (!in.Ok() || count < 1 || count > kMaxPlayers || state->delay > kNetplayDelayMax)
    return false;
  state->players.clear();
  for (std::uint64_t i = 0; i < count; ++i) {
    Player player;
    player.id = static_cast<int>(in.Number(1));
    player.controllers = static_cast<int>(in.Number(1));
    const auto ready = in.Number(1);
    player.ready = ready == 1;
    player.ping_ms = static_cast<int>(in.Number(2));
    player.nickname = CleanNickname(in.Text(kMaxNickBytes));
    if (!in.Ok() || ready > 1 || player.id >= kMaxPlayers || player.controllers < 1 ||
        player.controllers > kPorts || (state->players.empty() ? player.id != 0 : player.id <= state->players.back().id))
      return false;
    state->players.push_back(std::move(player));
  }
  for (const std::uint8_t owner : state->owners)
    if (owner != kNobody && std::none_of(state->players.begin(), state->players.end(),
                                         [&](const Player &player) { return player.id == owner; }))
      return false;
  return in.Finished();
}

Bytes EncodeStatus(const Status &status) {
  return {static_cast<std::uint8_t>(status.controllers), static_cast<std::uint8_t>(status.ready ? 1 : 0)};
}

bool DecodeStatus(const Bytes &payload, Status *status) {
  if (payload.size() != 2 || payload[0] < 1 || payload[0] > kPorts || payload[1] > 1)
    return false;
  status->controllers = payload[0];
  status->ready = payload[1] == 1;
  return true;
}

Bytes EncodeChat(const Chat &chat) {
  Bytes out;
  Put(&out, static_cast<std::uint64_t>(chat.from), 1);
  PutText(&out, std::string_view(chat.text).substr(0, kMaxChatBytes));
  return out;
}

bool DecodeChat(const Bytes &payload, Chat *chat) {
  Cursor in(payload);
  chat->from = static_cast<int>(in.Number(1));
  chat->text = CleanText(in.Text(kMaxChatBytes), kMaxChatBytes);
  return in.Finished() && (chat->from == kNobody || chat->from < kMaxPlayers);
}

Bytes EncodeStart(const Start &start) {
  Bytes out;
  Put(&out, static_cast<std::uint64_t>(start.delay), 1);
  out.insert(out.end(), start.owners.begin(), start.owners.end());
  Put(&out, start.connected, 1);
  return out;
}

bool DecodeStart(const Bytes &payload, Start *start) {
  Cursor in(payload);
  start->delay = static_cast<int>(in.Number(1));
  in.Copy(start->owners.data(), start->owners.size());
  start->connected = static_cast<std::uint8_t>(in.Number(1));
  if (!in.Finished() || start->delay > kNetplayDelayMax || !ValidOwners(start->owners) ||
      UsedPorts(start->owners) < 1)
    return false;
  for (int port = 0; port < kPorts; ++port)  // a controller only where somebody plays
    if ((start->connected >> port & 1) && start->owners[static_cast<std::size_t>(port)] == kNobody)
      return false;
  return start->connected < 16;
}

Bytes EncodeInput(const Input &input) {
  Bytes out;
  out.reserve(10 + kPorts * kPadBytes);
  Put(&out, static_cast<std::uint64_t>(input.player), 1);
  Put(&out, input.field, 8);
  Put(&out, input.ports, 1);
  for (std::size_t port = 0; port < kPorts; ++port)
    if (input.ports >> port & 1)
      out.insert(out.end(), input.pads[port].begin(), input.pads[port].end());
  return out;
}

bool DecodeInput(const Bytes &payload, Input *input) {
  Cursor in(payload);
  *input = Input{};
  input->player = static_cast<int>(in.Number(1));
  input->field = in.Number(8);
  input->ports = static_cast<std::uint8_t>(in.Number(1));
  if (!in.Ok() || input->player >= kMaxPlayers || input->ports >= 16)
    return false;
  for (std::size_t port = 0; port < kPorts; ++port) {
    if (!(input->ports >> port & 1))
      continue;
    in.Copy(input->pads[port].data(), kPadBytes);
    if (input->pads[port][kPadBytes - 1] > 1)  // "is a controller there"
      return false;
  }
  return in.Finished();
}

Bytes EncodeFieldHash(const FieldHash &value) {
  Bytes out;
  Put(&out, value.field, 8);
  Put(&out, value.hash, 8);
  return out;
}

bool DecodeFieldHash(const Bytes &payload, FieldHash *value) {
  Cursor in(payload);
  value->field = in.Number(8);
  value->hash = in.Number(8);
  return in.Finished();
}

Bytes EncodeNotice(const Notice &notice) {
  Bytes out;
  Put(&out, notice.field, 8);
  PutText(&out, std::string_view(notice.text).substr(0, kMaxReason));
  return out;
}

bool DecodeNotice(const Bytes &payload, Notice *notice) {
  Cursor in(payload);
  notice->field = in.Number(8);
  notice->text = CleanText(in.Text(kMaxReason), kMaxReason);
  return in.Finished();
}

Bytes EncodeNumber(std::uint64_t value, int bytes) {
  Bytes out;
  Put(&out, value, bytes);
  return out;
}

bool DecodeNumber(const Bytes &payload, int bytes, std::uint64_t *value) {
  Cursor in(payload);
  *value = in.Number(bytes);
  return in.Finished();
}

Bytes EncodeText(std::string_view text) { return Bytes(text.begin(), text.end()); }

std::string DecodeText(const Bytes &payload) {
  return CleanLines(std::string_view(reinterpret_cast<const char *>(payload.data()), payload.size()), 512);
}

Refusal CompareFingerprints(const std::string &host, const std::string &joiner) {
  Refusal result;
  result.code = RefuseCode::Mismatch;
  if (host == joiner)
    return result;
  const auto lines = [](const std::string &text) {
    std::vector<std::string> out;
    for (std::size_t at = 0; at < text.size();) {
      const std::size_t end = std::min(text.find('\n', at), text.size());
      if (end > at)
        out.push_back(text.substr(at, end - at));
      at = end + 1;
    }
    return out;
  };
  // What a player can do something about, in this order.
  static constexpr std::pair<const char *, const char *> kNames[] = {
      {"protocol", "a different release"},    {"region", "a different region's disc (USA, Europe or Japan)"},
      {"module", "a different release"},
      {"overlays", "a different release"},    {"game_id", "a different game copy"},
      {"game_sys", "a different game copy"},  {"game_files", "a different game copy"},
      {"codes", "different cheat codes"},     {"patch_set", "a different widescreen setting"},
      {"aspect", "a different widescreen setting"}, {"video", "a different kind of renderer"},
      {"card", "a different memory card"},    {"sram", "different console settings"}};
  const auto mine = lines(host), theirs = lines(joiner);
  std::set<std::string> keys;
  const auto differing = [&](const std::vector<std::string> &from, const std::vector<std::string> &in,
                             const char *where) {
    for (const std::string &line : from) {
      if (std::find(in.begin(), in.end(), line) != in.end())
        continue;
      keys.insert(line.substr(0, line.find('=')));
      result.details += std::string(where) + line + '\n';
    }
  };
  differing(mine, theirs, "host:   ");
  differing(theirs, mine, "joined: ");
  // Another region's disc also changes the module, the overlays and every game file: say only
  // that. A release from before the regions has no such line: that is a different release.
  const auto names_region = [](const std::vector<std::string> &in) {
    return std::any_of(in.begin(), in.end(), [](const std::string &line) { return line.rfind("region=", 0) == 0; });
  };
  if (keys.count("region") && !(names_region(mine) && names_region(theirs))) {
    keys.erase("region");
    keys.insert("module");
  }
  if (keys.count("region"))
    for (const char *follows : {"module", "overlays", "game_id", "game_sys", "game_files"})
      keys.erase(follows);
  std::vector<std::string> causes;
  for (const auto &[key, name] : kNames)
    if (keys.erase(key) && std::find(causes.begin(), causes.end(), name) == causes.end())
      causes.push_back(name);
  if (!keys.empty())
    causes.push_back("different start options");
  if (causes.empty())
    causes.push_back("different settings");  // the same lines in another order
  for (std::size_t i = 0; i < causes.size(); ++i)
    result.reason += (i == 0 ? "" : i + 1 == causes.size() ? " and " : ", ") + causes[i];
  return result;
}

// ---- Ports ----

int CountPorts(const Owners &owners, int player) {
  return static_cast<int>(std::count(owners.begin(), owners.end(), static_cast<std::uint8_t>(player)));
}

int UsedPorts(const Owners &owners) { return kPorts - CountPorts(owners, kNobody); }

std::uint8_t PortMask(const Owners &owners, int player) {
  int mask = 0;
  for (int port = 0; port < kPorts; ++port)
    if (owners[static_cast<std::size_t>(port)] == player)
      mask |= 1 << port;
  return static_cast<std::uint8_t>(mask);
}

namespace {

// The free ports: first everybody's first port, then the further controllers player by player.
void FillPorts(Owners *owners, const std::vector<Player> &players) {
  for (const bool first : {true, false}) {
    for (const Player &player : players) {
      while (CountPorts(*owners, player.id) < (first ? 1 : player.controllers)) {
        const auto free = std::find(owners->begin(), owners->end(), kNobody);
        if (free == owners->end())
          return;
        *free = static_cast<std::uint8_t>(player.id);
      }
    }
  }
}

} // namespace

Owners AutoPorts(const std::vector<Player> &players) {
  Owners owners;
  owners.fill(kNobody);
  FillPorts(&owners, players);
  return owners;
}

bool AssignPort(Owners *owners, const std::vector<Player> &players, int port, int player) {
  if (port < 0 || port >= kPorts)
    return false;
  std::uint8_t &slot = (*owners)[static_cast<std::size_t>(port)];
  if (slot == player)
    return false;
  if (player == kNobody) {
    slot = kNobody;
    return true;
  }
  const auto who = std::find_if(players.begin(), players.end(), [&](const Player &p) { return p.id == player; });
  if (who == players.end())
    return false;
  const std::uint8_t before = slot;
  if (CountPorts(*owners, player) >= who->controllers) {
    for (int other = kPorts - 1; other >= 0; --other) {
      if ((*owners)[static_cast<std::size_t>(other)] == player) {
        (*owners)[static_cast<std::size_t>(other)] = before;
        break;
      }
    }
  }
  slot = static_cast<std::uint8_t>(player);
  return true;
}

void RepairPorts(Owners *owners, const std::vector<Player> &players, int changed) {
  for (int port = kPorts - 1; port >= 0; --port) {
    std::uint8_t &owner = (*owners)[static_cast<std::size_t>(port)];
    if (owner == kNobody)
      continue;
    const auto who = std::find_if(players.begin(), players.end(), [&](const Player &p) { return p.id == owner; });
    if (who == players.end() || CountPorts(*owners, owner) > who->controllers)
      owner = kNobody;
  }
  const auto player = std::find_if(players.begin(), players.end(), [&](const Player &p) { return p.id == changed; });
  if (player == players.end())
    return;
  // Without a free port, a newcomer takes one from the player with the most.
  if (CountPorts(*owners, changed) == 0 && UsedPorts(*owners) == kPorts) {
    int most = kNobody, count = 1;
    for (const Player &other : players)
      if (CountPorts(*owners, other.id) > count) {
        most = other.id;
        count = CountPorts(*owners, other.id);
      }
    for (int port = kPorts - 1; port >= 0 && most != kNobody; --port)
      if ((*owners)[static_cast<std::size_t>(port)] == most) {
        (*owners)[static_cast<std::size_t>(port)] = kNobody;
        break;
      }
  }
  FillPorts(owners, {*player});
}

} // namespace gp7::net
