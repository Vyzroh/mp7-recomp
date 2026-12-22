// Tests of netplay without game files, sound or a window (run by tests/test_netplay.py):
//   gp7-netplay-test protocol   framing and decoding of good, broken, cut and oversized
//                               messages, text cleaning, port rules, the automatic delay
// Netplay objects and raw sockets on 127.0.0.1:
//   gp7-netplay-test lobby      chat, ready, ports, late join, leave, the card sync, start
//   gp7-netplay-test refusal    other releases and cards, silent and rude peers, a full party
//   gp7-netplay-test game       lockstep of 2 to 4 PCs on a made-up RAM
//   gp7-netplay-test faults     desyncs, players who leave, hang or cheat
// The parts are independent (a second argument sets the first TCP port).
// Prints "<part>: N checks OK"; exit code 0 only if all pass.
#include "netplay.hpp"
#include "netplay_config.hpp"
#include "netplay_protocol.hpp"

#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

using namespace gp7;
using namespace gp7::net;
using Clock = std::chrono::steady_clock;

namespace {

int g_checks = 0, g_failed = 0;
void Check(bool ok, const char *what, int line) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAIL line %d: %s\n", line, what);
  }
}
#define CHECK(x) Check(static_cast<bool>(x), #x, __LINE__)

// ---- protocol ----

MessageReader::Result ReadOne(const Bytes &bytes, bool from_host, Message *message, bool greeted = true) {
  MessageReader reader(from_host);
  if (greeted) {
    const Bytes first = from_host ? Frame(Type::Welcome, {1}) : Frame(Type::Hello, {});
    reader.Feed(first.data(), first.size());
    if (reader.Next(message) != MessageReader::Result::Message)
      return MessageReader::Result::Bad;
  }
  reader.Feed(bytes.data(), bytes.size());
  return reader.Next(message);
}

Bytes Header(std::uint8_t type, std::uint32_t length) {
  Bytes out{type};
  for (int i = 0; i < 4; ++i)
    out.push_back(static_cast<std::uint8_t>(length >> (8 * i)));
  return out;
}

// Every shorter payload and one with a byte too many must be refused.
template <typename T>
void CheckLengths(const Bytes &good, bool (*decode)(const Bytes &, T *), int line) {
  T value;
  Check(decode(good, &value), "the whole message decodes", line);
  bool all = true;
  for (std::size_t size = 0; size < good.size(); ++size)
    all &= !decode(Bytes(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(size)), &value);
  Check(all, "no cut message decodes", line);
  Bytes longer = good;
  longer.push_back(0);
  Check(!decode(longer, &value), "a message with something after it doesn't decode", line);
}

void ProtocolTest() {
  using R = MessageReader::Result;
  Message message;
  // Framing: byte by byte, two in one piece, and what follows stays.
  {
    MessageReader reader(true);
    Bytes stream = Frame(Type::Welcome, {2});
    const Bytes second = Frame(Type::Ping, EncodeNumber(77, 8));
    stream.insert(stream.end(), second.begin(), second.end());
    int got = 0;
    for (const std::uint8_t byte : stream) {
      reader.Feed(&byte, 1);
      while (reader.Next(&message) == R::Message)
        ++got;
    }
    CHECK(got == 2 && message.type == Type::Ping && message.payload == EncodeNumber(77, 8));
    CHECK(reader.Next(&message) == R::NeedMore);
    reader.Feed(stream.data() + 6, second.size());
    CHECK(reader.Next(&message) == R::Message && reader.Next(&message) == R::NeedMore);
  }
  // Too long: refused from the header, before the payload arrives.
  for (int type = 0; type < 256; ++type) {
    for (const bool from_host : {false, true}) {
      const long limit = MaxPayload(static_cast<std::uint8_t>(type), from_host);
      const R over = ReadOne(Header(static_cast<std::uint8_t>(type), static_cast<std::uint32_t>(limit + 1)), from_host, &message);
      const R huge = ReadOne(Header(static_cast<std::uint8_t>(type), 0xFFFFFFFFu), from_host, &message);
      if (over != R::Bad || huge != R::Bad)
        Check(false, "an oversized or unknown message is refused", __LINE__);
      if (limit > 0 && ReadOne(Header(static_cast<std::uint8_t>(type), static_cast<std::uint32_t>(limit)), from_host, &message) != R::NeedMore)
        Check(false, "the largest message is waited for", __LINE__);
    }
  }
  CHECK(MaxPayload(static_cast<std::uint8_t>(Type::CardFile), false) == -1);  // only the host sends cards
  CHECK(MaxPayload(static_cast<std::uint8_t>(Type::Start), false) == -1);
  CHECK(MaxPayload(static_cast<std::uint8_t>(Type::Status), true) == -1);
  // Only a hello (joiner) or its answer (host) can come first; protocol 2 is recognized.
  CHECK(ReadOne(Frame(Type::Chat, EncodeChat({1, "x"})), false, &message, false) == R::Bad);
  CHECK(ReadOne(Frame(Type::Ping, EncodeNumber(1, 8)), true, &message, false) == R::Bad);
  for (const bool from_host : {false, true}) {
    MessageReader reader(from_host);
    const std::string old = std::string("\x06\x13\0\0\0", 5) + "nick=Toad\ndelay=-1\n";
    reader.Feed(reinterpret_cast<const std::uint8_t *>(old.data()), old.size());
    CHECK(reader.Next(&message) == R::Bad && reader.OldProtocol());
    CHECK(reader.Next(&message) == R::Bad);  // and stays so
  }
  {
    MessageReader reader(false);
    reader.Feed(reinterpret_cast<const std::uint8_t *>("GET / HTTP/1.1\r\n"), 16);
    CHECK(reader.Next(&message) == R::Bad && !reader.OldProtocol());
  }

  // Hello.
  Hello hello;
  hello.nickname = "Toad";
  hello.controllers = 2;
  hello.delay = 7;
  hello.fingerprint = "a=1\nb=2\n";
  CheckLengths(EncodeHello(hello), DecodeHello, __LINE__);
  Hello back;
  CHECK(DecodeHello(EncodeHello(hello), &back) && back.nickname == "Toad" && back.controllers == 2 && back.delay == 7 &&
        back.fingerprint == hello.fingerprint);
  hello.delay = kNetplayDelayAuto;
  CHECK(DecodeHello(EncodeHello(hello), &back) && back.delay == kNetplayDelayAuto);
  for (const int controllers : {0, 5, 200}) {
    hello.controllers = controllers;
    CHECK(!DecodeHello(EncodeHello(hello), &back));
  }
  hello.controllers = 1;
  hello.delay = kNetplayDelayMax + 1;
  CHECK(!DecodeHello(EncodeHello(hello), &back));
  hello.delay = -1;
  hello.nickname = std::string(kMaxNickBytes + 1, 'x');
  CHECK(!DecodeHello(EncodeHello(hello), &back));
  hello.nickname = "a\x01\x1b[31mb";
  CHECK(DecodeHello(EncodeHello(hello), &back) && back.nickname == "a[31mb");
  hello.version = 9;  // another version: only the number counts
  Bytes other = EncodeHello(hello);
  other.resize(8);
  CHECK(DecodeHello(other, &back) && back.version == 9);
  other[0] = 'X';
  CHECK(!DecodeHello(other, &back));

  // Refusal.
  Refusal refusal{RefuseCode::Mismatch, "a different release", "host: x\njoined: y\n"}, refused;
  CheckLengths(EncodeRefuse(refusal), DecodeRefuse, __LINE__);
  CHECK(DecodeRefuse(EncodeRefuse(refusal), &refused) && refused.reason == refusal.reason && refused.details == refusal.details);
  refusal.code = static_cast<RefuseCode>(99);
  CHECK(!DecodeRefuse(EncodeRefuse(refusal), &refused));

  // Lobby.
  LobbyState lobby, seen;
  lobby.players = {{0, "Mario", 2, true, 0}, {2, "Toad", 1, false, 35}};
  lobby.owners = {0, 2, 0, kNobody};
  lobby.delay = 3;
  CheckLengths(EncodeLobby(lobby), DecodeLobby, __LINE__);
  CHECK(DecodeLobby(EncodeLobby(lobby), &seen) && seen.players.size() == 2 && seen.players[1].nickname == "Toad" &&
        seen.players[1].ping_ms == 35 && seen.players[0].ready && seen.owners == lobby.owners && seen.delay == 3);
  auto broken = lobby;
  broken.owners[3] = 1;  // nobody has that number
  CHECK(!DecodeLobby(EncodeLobby(broken), &seen));
  broken = lobby;
  broken.players[1].id = 0;
  CHECK(!DecodeLobby(EncodeLobby(broken), &seen));
  broken = lobby;
  broken.players[1].id = 4;
  CHECK(!DecodeLobby(EncodeLobby(broken), &seen));
  broken = lobby;
  broken.players[1].controllers = 5;
  CHECK(!DecodeLobby(EncodeLobby(broken), &seen));
  broken = lobby;
  broken.players.clear();
  CHECK(!DecodeLobby(EncodeLobby(broken), &seen));
  broken = lobby;
  broken.delay = 31;
  CHECK(!DecodeLobby(EncodeLobby(broken), &seen));

  // Status, chat, start.
  Status status;
  CheckLengths(EncodeStatus({3, true}), DecodeStatus, __LINE__);
  CHECK(!DecodeStatus({0, 0}, &status) && !DecodeStatus({5, 0}, &status) && !DecodeStatus({1, 2}, &status));
  Chat chat;
  CheckLengths(EncodeChat({2, "hello"}), DecodeChat, __LINE__);
  CHECK(!DecodeChat(EncodeChat({4, "hello"}), &chat) && DecodeChat(EncodeChat({kNobody, "x"}), &chat));
  CHECK(DecodeChat(EncodeChat({1, std::string(500, 'x')}), &chat) && chat.text.size() == kMaxChatBytes);
  Bytes long_chat{1, 0xFF, 0xFF};
  long_chat.resize(3 + 0xFFFF, 'x');
  CHECK(!DecodeChat(long_chat, &chat));
  Start start{4, {0, 1, 2, kNobody}, 0b0111}, started;
  CheckLengths(EncodeStart(start), DecodeStart, __LINE__);
  CHECK(DecodeStart(EncodeStart(start), &started) && started.owners == start.owners && started.connected == 7 && started.delay == 4);
  CHECK(!DecodeStart(EncodeStart({31, {0, 1, 2, 3}, 15}), &started));
  CHECK(!DecodeStart(EncodeStart({2, {0, 7, 2, 3}, 15}), &started));
  CHECK(!DecodeStart(EncodeStart({2, {0, 1, kNobody, kNobody}, 7}), &started));
  CHECK(!DecodeStart(EncodeStart({2, {kNobody, kNobody, kNobody, kNobody}, 0}), &started));
  CHECK(!DecodeStart(EncodeStart({2, {0, 1, 2, 3}, 16}), &started));

  // Input.
  Input input;
  input.player = 1;
  input.field = 0x1234567890ull;
  input.ports = 0b1010;
  for (std::size_t i = 0; i < kPadBytes; ++i) {
    input.pads[1][i] = static_cast<std::uint8_t>(i);
    input.pads[3][i] = static_cast<std::uint8_t>(i * 2);
  }
  input.pads[1][11] = input.pads[3][11] = 1;
  CheckLengths(EncodeInput(input), DecodeInput, __LINE__);
  Input in;
  CHECK(DecodeInput(EncodeInput(input), &in) && in.field == input.field && in.ports == input.ports && in.pads == input.pads);
  auto bad = input;
  bad.pads[1][11] = 2;
  CHECK(!DecodeInput(EncodeInput(bad), &in));
  bad = input;
  bad.player = 4;
  CHECK(!DecodeInput(EncodeInput(bad), &in));
  Bytes mask = EncodeInput(input);
  mask[9] = 0b11010;  // a fifth port
  CHECK(!DecodeInput(mask, &in));
  mask[9] = 0b1110;  // more ports than pads
  CHECK(!DecodeInput(mask, &in));

  FieldHash hash;
  CheckLengths(EncodeFieldHash({60, ~0ull}), DecodeFieldHash, __LINE__);
  CHECK(DecodeFieldHash(EncodeFieldHash({60, ~0ull}), &hash) && hash.field == 60 && hash.hash == ~0ull);
  CheckLengths(EncodeNotice({60, "Toad left"}), DecodeNotice, __LINE__);

  // Random bytes: no crash, and nothing out of range gets through (fixed seed).
  std::mt19937 random(7);
  for (int round = 0; round < 200000; ++round) {
    Bytes noise(random() % 80);
    for (auto &byte : noise)
      byte = static_cast<std::uint8_t>(random() % (round % 2 ? 256 : 5));
    Hello h;
    Refusal r;
    Notice n;
    if (DecodeLobby(noise, &seen) && (seen.players.empty() || seen.players.size() > 4))
      CHECK(false);
    if (DecodeStart(noise, &started) && started.delay > kNetplayDelayMax)
      CHECK(false);
    if (DecodeInput(noise, &in) && in.ports >= 16)
      CHECK(false);
    if (DecodeChat(noise, &chat) && chat.text.size() > kMaxChatBytes)
      CHECK(false);
    DecodeHello(noise, &h);
    DecodeRefuse(noise, &r);
    DecodeNotice(noise, &n);
    DecodeStatus(noise, &status);
    MessageReader reader(round % 2 == 0);
    reader.Feed(noise.data(), noise.size());
    while (reader.Next(&message) == R::Message) {
    }
  }

  // Text.
  CHECK(CleanText("  hi\tthere\r\n ", 100) == "hithere");
  CHECK(CleanText("Pok\xC3\xA9mon \xD0\x96 \xE2\x9C\x93", 100) == "Pok\xC3\xA9mon \xD0\x96 \xE2\x9C\x93");
  CHECK(CleanText("a\xE2\x80\xAE" "b\xE2\x80\x8B" "c\xC2\x85" "d", 100) == "abcd");  // direction, zero width, C1
  CHECK(CleanText("a\xC0\x80\xFF\xED\xA0\x80" "b\xE2\x82", 100) == "ab");              // broken UTF-8
  CHECK(CleanText("\xC3\xA9\xC3\xA9\xC3\xA9", 5) == "\xC3\xA9\xC3\xA9");               // cut between characters
  CHECK(CleanText("\x7f\x1b", 100).empty());
  CHECK(CleanLines("a\n\n b\x01 \nc", 100) == "a\nb\nc\n");

  // What differs, for the player.
  CHECK(CompareFingerprints("a=1\n", "a=1\n").reason.empty());
  CHECK(CompareFingerprints("module=x\ncodes=none\n", "module=y\ncodes=none\n").reason == "a different release");
  CHECK(CompareFingerprints("module=x\noverlays=1\ncodes=none\n", "module=y\noverlays=2\ncodes=5\n").reason ==
        "a different release and different cheat codes");
  CHECK(CompareFingerprints("seconds=1\n", "seconds=2\n").reason == "different start options");
  CHECK(CompareFingerprints("codes=1\n", "codes=2\n").details == "host:   codes=1\njoined: codes=2\n");
  CHECK(!CompareFingerprints("a=1\nb=2\n", "b=2\na=1\n").reason.empty());
  // Another region's disc: named once, not as a different release or game copy.
  CHECK(CompareFingerprints("region=GP7E01 rev 1 tv=60\nmodule=x\ngame_sys=1\n",
                            "region=GP7P01 rev 0 tv=50\nmodule=y\ngame_sys=2\n").reason ==
        "a different region's disc (USA, Europe or Japan)");
  CHECK(CompareFingerprints("region=GP7E01 rev 1 tv=60\nmodule=x\n", "module=x\n").reason == "a different release");

  // Ports.
  const auto owners = [](int a, int b, int c, int d) {
    return Owners{static_cast<std::uint8_t>(a), static_cast<std::uint8_t>(b), static_cast<std::uint8_t>(c), static_cast<std::uint8_t>(d)};
  };
  constexpr int none = kNobody;
  const auto party = [](std::vector<int> controllers) {
    std::vector<Player> players;
    for (const int count : controllers)
      players.push_back({static_cast<int>(players.size()), "x", count, false, 0});
    return players;
  };
  CHECK(AutoPorts(party({1, 1})) == owners(0, 1, none, none));
  CHECK(AutoPorts(party({3, 1})) == owners(0, 1, 0, 0));  // as protocol 2: the host plays 1, 3 and 4
  CHECK(AutoPorts(party({1, 2, 4})) == owners(0, 1, 2, 1));
  CHECK(AutoPorts(party({4, 4, 4, 4})) == owners(0, 1, 2, 3));
  CHECK(AutoPorts(party({4})) == owners(0, 0, 0, 0));
  auto ports = owners(0, 1, none, none);
  CHECK(AssignPort(&ports, party({1, 1}), 0, 1) && ports == owners(1, 0, none, none));  // swap
  CHECK(AssignPort(&ports, party({1, 1}), 3, 1) && ports == owners(none, 0, none, 1));  // move
  CHECK(AssignPort(&ports, party({2, 1}), 2, 0) && ports == owners(none, 0, 0, 1));     // a second controller
  CHECK(AssignPort(&ports, party({2, 1}), 3, none) && ports == owners(none, 0, 0, none));
  CHECK(!AssignPort(&ports, party({2, 1}), 3, none) && !AssignPort(&ports, party({2, 1}), 0, 3) &&
        !AssignPort(&ports, party({2, 1}), 4, 1) && !AssignPort(&ports, party({2, 1}), -1, 1));
  ports = owners(0, 0, 0, 0);
  RepairPorts(&ports, party({4, 1}), 1);  // a newcomer to a full board
  CHECK(ports == owners(0, 0, 0, 1));
  RepairPorts(&ports, party({2, 1}), 0);  // two pads unplugged
  CHECK(ports == owners(0, 0, none, 1));
  RepairPorts(&ports, party({2}), 1);  // that player left
  CHECK(ports == owners(0, 0, none, none));

  // The automatic delay.
  CHECK(DelayForParty({}) == 2 && DelayForParty({0.0002}) == 2);
  CHECK(DelayForParty({0.100}) == DelayFromRtt(0.100) && DelayForParty({0.100}) == 4);
  CHECK(DelayForParty({0.0002, 0.0002}) == 3);         // two joiners at home: one more for the relay
  CHECK(DelayForParty({0.010, 0.100, 0.060}) == 7);    // the two slowest: 80 ms one way = 5 fields, + 2
  CHECK(DelayFromRtt(0.100, kPalFieldSeconds) == 4 && DelayFromRtt(0.114) == 5 &&
        DelayFromRtt(0.114, kPalFieldSeconds) == 4);  // longer fields at 50 Hz: fewer of them
  CHECK(DelayForParty({5, 5}) == kNetplayBufferMax && DelayForParty({1e9, 1e9, 1e9}) == kNetplayBufferMax);

  // Names of card files from the network.
  CHECK(card_sync::IsCardFile("01-GP7E-MarioParty7.gci") && card_sync::IsCardFile("MC_SYSTEM_AREA"));
  for (const char *name : {"", "NUL.gci", "con.gci", "com1.gci", "a.exe", "..", "a/b.gci", "a\\b.gci", "a:b.gci", "a?.gci", ".gci", "a.gci "})
    CHECK(!card_sync::IsCardFile(name));
}

// ---- party ----

int g_port = 27700;
const std::string kFingerprint = "module=x\ncodes=none\n";

// A connection that sends whatever the test wants.
class Raw {
public:
  explicit Raw(int port) {
    m_socket = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<std::uint16_t>(port));
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    connected = connect(m_socket, reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0;
#ifdef _WIN32
    u_long on = 1;
    ioctlsocket(m_socket, FIONBIO, &on);
#else
    timeval tv{0, 1000};
    setsockopt(m_socket, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
  }
  ~Raw() { Close(); }
  void Close() {
    if (!m_open)
      return;
    m_open = false;
#ifdef _WIN32
    closesocket(m_socket);
#else
    close(m_socket);
#endif
  }
  void Send(const Bytes &bytes) {
    send(m_socket, reinterpret_cast<const char *>(bytes.data()), static_cast<int>(bytes.size()), 0);
  }
  // Reads what is there; answers pings unless `mute`. True if a message of `type` came.
  bool Got(Type type, bool mute = false) {
    std::uint8_t data[4096];
    int n;
    while ((n = static_cast<int>(recv(m_socket, reinterpret_cast<char *>(data), sizeof(data), 0))) > 0)
      m_reader.Feed(data, static_cast<std::size_t>(n));
    closed |= n == 0;
    Message message;
    bool found = false;
    while (m_reader.Next(&message) == MessageReader::Result::Message) {
      if (message.type == Type::Ping && !mute)
        Send(Frame(Type::Pong, message.payload));
      if (message.type == type) {
        last = message;
        found = true;
      }
    }
    return found;
  }
  bool connected = false, closed = false;
  Message last;

private:
  decltype(socket(0, 0, 0)) m_socket;
  bool m_open = true;
  MessageReader m_reader{true};
};

Netplay::Options Host(int players = 0) {
  Netplay::Options options;
  options.host = true;
  options.port = g_port;
  options.nickname = "Mario";
  options.players = players;
  return options;
}
Netplay::Options Joiner(const char *nickname) {
  Netplay::Options options;
  options.address = "127.0.0.1";
  options.port = g_port;
  options.nickname = nickname;
  options.players = 0;
  options.timeout_seconds = 5;
  return options;
}

struct FakeCard {
  card_sync::Card card;
  bool lie = false;
  Netplay::CardExchange Exchange() {
    return {[this](card_sync::Card *out, std::string *) { *out = card; return true; },
            [this](const card_sync::Card &in, std::string *) { card = in; return true; },
            [this] { return "card=" + std::to_string(card_sync::Hash(card) + (lie ? 1 : 0)) + "\n"; }};
  }
};

// Polls everybody until `done` or the time is up.
template <typename F>
bool Until(std::vector<Netplay *> all, F done, double seconds = 5) {
  const auto end = Clock::now() + std::chrono::duration<double>(seconds);
  while (!done()) {
    if (Clock::now() > end)
      return false;
    for (Netplay *one : all)
      one->Poll(1);
  }
  return true;
}
bool Said(const Netplay &who, const std::string &from, const std::string &part) {
  for (const auto &line : who.ChatLog())
    if (line.from == from && line.text.find(part) != std::string::npos)
      return true;
  return false;
}
Owners Ports(const Netplay &who) { return who.Lobby().owners; }

void LobbyTest() {
  using State = Netplay::State;
  FakeCard host_card, toad_card, luigi_card;
  host_card.card.present = true;
  host_card.card.files = {{"01-GP7E-MarioParty7.gci", Bytes(60000, 0x5A)}, {"MC_SYSTEM_AREA", Bytes(8192, 1)}};
  Netplay host(Host());
  CHECK(host.Open(kFingerprint, host_card.Exchange()) && host.GetState() == State::Lobby);
  {
    Netplay second(Host());  // the port is taken
    CHECK(!second.Open(kFingerprint, {}) && second.ExitCode() == kExitNetUnreachable);
  }
  std::string why;
  CHECK(!host.CanStart(&why) && !why.empty());

  auto two_pads = Joiner("Toad");
  two_pads.pads = 2;
  auto toad = std::make_unique<Netplay>(two_pads);
  CHECK(toad->Open(kFingerprint, toad_card.Exchange()));
  CHECK(Until({&host, toad.get()}, [&] { return toad->Lobby().players.size() == 2; }));
  CHECK(card_sync::Hash(toad_card.card) == card_sync::Hash(host_card.card));  // the save sync
  CHECK(toad->Self() == 1 && toad->Lobby().players[0].nickname == "Mario" && toad->Lobby().players[1].controllers == 2);
  CHECK(Ports(host) == (Owners{0, 1, 1, kNobody}));
  CHECK(Until({&host, toad.get()}, [&] { return Said(*toad, "", "Toad joined"); }));

  // Chat both ways; what isn't printable never arrives.
  CHECK(host.Say("hello Toad") && toad->Say("hi\x07 Mario \xC3\xA9") && !toad->Say("\x01\x02 "));
  CHECK(Until({&host, toad.get()}, [&] {
    return Said(*toad, "Mario", "hello Toad") && Said(*toad, "Toad", "hi Mario \xC3\xA9") && Said(host, "Toad", "hi Mario \xC3\xA9");
  }));
  for (int i = 0; i < 30; ++i)
    toad->Say("spam");
  CHECK(Until({&host, toad.get()}, [&] { return Said(*toad, "", "too many messages"); }));
  CHECK(std::count_if(host.ChatLog().begin(), host.ChatLog().end(), [](const auto &line) { return line.text == "spam"; }) <= 6);
  for (int i = 0; i < 300; ++i)
    host.Say("line " + std::to_string(i));
  CHECK(host.ChatLog().size() == Netplay::kMaxChatLines);

  // A late join with the same name; the host moves the ports.
  auto luigi = std::make_unique<Netplay>(Joiner("Toad"));
  CHECK(luigi->Open(kFingerprint, luigi_card.Exchange()));
  const std::vector<Netplay *> all{&host, toad.get(), luigi.get()};
  CHECK(Until(all, [&] { return luigi->Lobby().players.size() == 3 && toad->Lobby().players.size() == 3; }));
  CHECK(luigi->Lobby().players[2].nickname == "Toad (2)" && Ports(host) == (Owners{0, 1, 2, 1}));
  CHECK(!toad->AssignPort(0, 1) && !toad->StartParty());  // only the host
  CHECK(host.AssignPort(0, 2));                           // swaps with the host's port 1
  CHECK(Until(all, [&] { return Ports(*luigi) == (Owners{2, 1, 0, 1}) && Ports(*toad) == Ports(*luigi); }));
  CHECK(host.AssignPort(3, kNobody));

  // Ready: everybody, else no start.
  toad->SetReady(true);
  host.SetReady(true);
  CHECK(Until(all, [&] { return luigi->Lobby().players[0].ready && luigi->Lobby().players[1].ready; }));
  CHECK(!host.CanStart(&why) && why.find("Toad (2)") != std::string::npos && !host.StartParty());
  luigi->SetControllers(2);  // a pad plugged in: gets the free port
  CHECK(Until(all, [&] { return Ports(host) == (Owners{2, 1, 0, 2}); }));

  // Someone leaves; their ports are free again, the others stay.
  luigi->Quit();
  CHECK(luigi->Cancelled() && luigi->ExitCode() == 0);
  CHECK(Until({&host, toad.get()}, [&] { return toad->Lobby().players.size() == 2; }));
  CHECK(Said(*toad, "", "Toad (2) left") && Ports(*toad) == (Owners{kNobody, 1, 0, kNobody}));
  luigi.reset();

  // The host's saves changed meanwhile: sent again, then the start works.
  host_card.card.files[0].data[7] = 0;
  CHECK(host.CanStart() && !host.StartParty() && !host.CanStart());
  CHECK(Until({&host, toad.get()}, [&] { return host.CanStart(); }));
  CHECK(card_sync::Hash(toad_card.card) == card_sync::Hash(host_card.card));
  CHECK(host.StartParty() && host.GetState() == State::Playing);
  CHECK(Until({&host, toad.get()}, [&] { return toad->GetState() == State::Playing; }));
  CHECK(host.OwnsPort(2) && !host.OwnsPort(1) && toad->OwnsPort(1) && toad->Delay() == host.Delay());
  CHECK(!Raw(g_port).connected);  // nobody can join any more
  // The host quits: the joiner's game ends with 18.
  host.Quit();
  CHECK(Until({toad.get()}, [&] { return toad->GetState() == State::Failed; }));
  CHECK(toad->ExitCode() == kExitNetConnection && host.ExitCode() == 0);
}

void RefusalTest() {
  using State = Netplay::State;
  auto options = Host();
  options.hello_seconds = 0.5;
  options.silence_seconds = 1.5;
  Netplay host(options);
  FakeCard card, toad_card, liar;
  CHECK(host.Open(kFingerprint, card.Exchange()));
  Netplay toad(Joiner("Toad"));
  CHECK(toad.Open(kFingerprint, toad_card.Exchange()));
  CHECK(Until({&host, &toad}, [&] { return toad.GetState() == State::Lobby; }));

  // Another release: refused with the reason, which both lobbies show; Toad stays.
  Netplay wario(Joiner("Wario"));
  CHECK(wario.Open("module=y\ncodes=none\n", {}));
  CHECK(Until({&host, &toad, &wario}, [&] { return wario.GetState() == State::Failed && Said(toad, "", "Wario was refused"); }));
  CHECK(wario.ExitCode() == kExitNetMismatch && wario.Reason().find("a different release") != std::string::npos);
  CHECK(Said(host, "", "a different release"));
  // A card that isn't the host's.
  liar.lie = true;
  Netplay daisy(Joiner("Daisy"));
  CHECK(daisy.Open(kFingerprint, liar.Exchange()));
  CHECK(Until({&host, &toad, &daisy}, [&] { return daisy.GetState() == State::Failed; }));
  CHECK(daisy.ExitCode() == kExitNetMismatch && daisy.Reason().find("memory card") != std::string::npos);
  // A newer and an older protocol.
  Raw newer(g_port);
  Hello hello;
  hello.version = kProtocolVersion + 1;
  newer.Send(Frame(Type::Hello, EncodeHello(hello)));
  CHECK(Until({&host, &toad}, [&] { return newer.Got(Type::Refuse); }));
  Refusal refusal;
  CHECK(DecodeRefuse(newer.last.payload, &refusal) && refusal.code == RefuseCode::Version);
  Raw older(g_port);
  const std::string tune = std::string("\x06\x13\0\0\0", 5) + "nick=Toad\ndelay=-1\n";
  older.Send(Bytes(tune.begin(), tune.end()));
  CHECK(Until({&host, &toad}, [&] { return Said(toad, "", "older release"); }));

  // Rude and silent connections; the lobby keeps answering meanwhile.
  Raw silent(g_port), noise(g_port), oversized(g_port), early(g_port);
  noise.Send(Bytes(5000, 0xEE));
  oversized.Send(Header(static_cast<std::uint8_t>(Type::Hello), 0x7FFFFFFF));
  early.Send(Frame(Type::Input, EncodeInput({})));
  const auto from = Clock::now();
  toad.Say("still here");
  CHECK(Until({&host, &toad}, [&] { return Said(toad, "Toad", "still here"); }));
  CHECK(Clock::now() - from < std::chrono::milliseconds(300));
  CHECK(Until({&host, &toad}, [&] {
    for (Raw *raw : {&silent, &noise, &oversized, &early})
      raw->Got(Type::Refuse);
    return silent.closed && noise.closed && oversized.closed && early.closed;
  }));

  // Someone in the party who stops answering is dropped; one who sends for another player too.
  hello.version = kProtocolVersion;
  hello.nickname = "Boo";
  hello.fingerprint = kFingerprint;
  const auto join = [&](Raw &raw) {
    raw.Send(Frame(Type::Hello, EncodeHello(hello)));
    if (!Until({&host, &toad}, [&] { return raw.Got(Type::CardDone); }))
      return false;
    raw.Send(Frame(Type::CardReady, EncodeText(card.Exchange().describe())));
    return Until({&host, &toad}, [&] { return toad.Lobby().players.size() == 3; });
  };
  {
    Raw boo(g_port);
    CHECK(join(boo));
    CHECK(Until({&host, &toad}, [&] { return Said(toad, "", "Boo stopped answering"); }));
  }
  const Bytes attacks[] = {
      Frame(Type::Chat, EncodeChat({1, "I am Toad"})),
      Frame(Type::Pong, EncodeNumber(12345, 8)),
      Frame(Type::Input, EncodeInput({})),
      Frame(Type::Status, {9, 9}),
      Frame(Type::CardFile, {}),
      Frame(Type::Hello, EncodeHello(hello)),
      Header(static_cast<std::uint8_t>(Type::Chat), 100000),
  };
  for (const Bytes &attack : attacks) {
    Raw boo(g_port);
    CHECK(join(boo));
    boo.Send(attack);
    CHECK(Until({&host, &toad}, [&] { boo.Got(Type::Chat, true); return toad.Lobby().players.size() == 2 && boo.closed; }));
  }
  CHECK(!Said(host, "Toad", "I am Toad") && toad.GetState() == State::Lobby);

  // A full party: 4 PCs at most.
  Netplay a(Joiner("A")), b(Joiner("B")), c(Joiner("C"));
  FakeCard ca, cb, cc;
  CHECK(a.Open(kFingerprint, ca.Exchange()) && b.Open(kFingerprint, cb.Exchange()));
  CHECK(Until({&host, &toad, &a, &b}, [&] { return toad.Lobby().players.size() == 4; }));
  CHECK(Ports(toad) == (Owners{0, 1, 2, 3}));
  CHECK(c.Open(kFingerprint, cc.Exchange()));
  CHECK(Until({&host, &toad, &a, &b, &c}, [&] { return c.GetState() == State::Failed; }));
  CHECK(c.ExitCode() == kExitNetUnreachable && c.Reason().find("full") != std::string::npos);
  // The host goes: everybody hears it.
  host.Quit();
  CHECK(Until({&toad, &a, &b}, [&] { return toad.GetState() == State::Failed && a.GetState() == State::Failed && b.GetState() == State::Failed; }));
  CHECK(toad.ExitCode() == kExitNetConnection);

  // A joiner whose "host" is protocol 2, and one that is refused by nobody at all.
  auto nowhere = Joiner("X");
  nowhere.port = 1;
  nowhere.timeout_seconds = 0.3;
  Netplay lost(nowhere);
  lost.Open(kFingerprint, {});
  CHECK(Until({&lost}, [&] { return lost.GetState() == State::Failed; }) && lost.ExitCode() == kExitNetUnreachable);
}

// A made-up game: its "RAM" follows from the pads of every field, so one wrong pad differs.
struct FakeGame {
  Netplay &net;
  std::vector<std::uint8_t> ram = std::vector<std::uint8_t>(4096);
  int pads;
  int poke = 0;
  int stop_at = 0;
  int result = -1;
  std::array<int, 4> wrong{};
  void Run(int fields) {
    int field = 1;
    for (; field <= fields; ++field) {
      std::array<GCPadStatus, 4> local{};
      for (int i = 0; i < 4; ++i) {
        local[i].isConnected = i < pads;
        local[i].button = static_cast<std::uint16_t>(field * 7 + i);
        local[i].stickX = static_cast<std::uint8_t>(10 * net.Self() + i);
      }
      if (field == poke)
        ram[99] ^= 1;
      if (!net.OnField(static_cast<std::uint64_t>(field), local, ram.data(), ram.size()))
        break;
      for (std::uint32_t port = 0; port < 4; ++port) {
        const GCPadStatus pad = net.Pad(port, static_cast<std::uint64_t>(field));
        ram[(static_cast<std::size_t>(field) * 13 + port) % ram.size()] ^=
            static_cast<std::uint8_t>(pad.button * 3 + pad.stickX + (pad.isConnected ? 1 : 0));
        if (field > net.Delay() && pad.isConnected && pad.button != static_cast<std::uint16_t>((field - net.Delay()) * 7 + pad.stickX % 10))
          ++wrong[port];
        if (field > net.Delay())
          last[port] = pad;
      }
      if (field == stop_at) {
        net.Quit();
        break;
      }
    }
    result = net.Finish(static_cast<std::uint64_t>(std::min(field, fields)), ram.data(), ram.size(), 0);
  }
  std::array<GCPadStatus, 4> last{};
};

// `players` PCs without a lobby, each game on its own thread. `pads`: what each brings.
struct Party {
  std::vector<std::unique_ptr<Netplay>> nets;
  std::vector<std::unique_ptr<FakeGame>> games;
  std::vector<std::unique_ptr<FakeCard>> cards;
  std::vector<int> codes;
  bool ok = true;
  Party(std::vector<int> pads, int delay = -1) {
    ++g_port;
    const char *names[] = {"Mario", "Toad", "Luigi", "Peach"};
    codes.assign(pads.size(), -1);
    for (std::size_t i = 0; i < pads.size(); ++i) {
      auto options = i == 0 ? Host(static_cast<int>(pads.size())) : Joiner(names[i]);
      options.pads = pads[i];
      options.delay = i == 0 ? delay : -1;
      options.hash_interval = 10;
      options.timeout_seconds = 3;
      nets.push_back(std::make_unique<Netplay>(options));
      cards.push_back(std::make_unique<FakeCard>());
      games.push_back(std::make_unique<FakeGame>(FakeGame{*nets.back()}));
      games.back()->pads = pads[i];
    }
    std::vector<std::thread> threads;
    std::vector<char> connected(pads.size());
    for (std::size_t i = 0; i < pads.size(); ++i) {
      threads.emplace_back([&, i] { connected[i] = nets[i]->Connect(kFingerprint, cards[i]->Exchange(), &codes[i]); });
      if (i > 0)  // the order of the players' numbers
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
    }
    for (auto &thread : threads)
      thread.join();
    for (const char one : connected)
      ok &= one != 0;
  }
  ~Party() {  // all at once: each waits a moment for the others to close
    std::vector<std::thread> threads;
    for (auto &one : nets)
      threads.emplace_back([&one] { one.reset(); });
    for (auto &thread : threads)
      thread.join();
  }
  void Run(int fields) {
    std::vector<std::thread> threads;
    for (auto &game : games)
      threads.emplace_back([&game, fields] { game->Run(fields); });
    for (auto &thread : threads)
      thread.join();
  }
  bool Same() const {
    for (const auto &game : games)
      if (game->ram != games[0]->ram || game->wrong != std::array<int, 4>{})
        return false;
    return true;
  }
  bool Results(std::vector<int> expected) const {
    for (std::size_t i = 0; i < games.size(); ++i)
      if (games[i]->result != expected[i])
        return false;
    return true;
  }
};

void GameTest() {
  for (const int delay : {-1, 0, 5}) {
    for (const std::vector<int> &pads : {std::vector<int>{1, 1}, {1, 1, 1}, {1, 1, 1, 1}, {2, 1}, {1, 2, 1}}) {
      Party party(pads, delay);
      CHECK(party.ok);
      party.Run(600);
      CHECK(party.Same() && party.Results(std::vector<int>(pads.size(), 0)));
    }
  }
  {  // each PC's pads reach the right ports
    Party party({2, 1, 1});
    CHECK(party.ok);
    party.Run(100);
    const auto &last = party.games[1]->last;
    CHECK(last[0].stickX == 0 && last[1].stickX == 10 && last[2].stickX == 20 && last[3].stickX == 1);
    CHECK(party.nets[0]->LocalPortFor(3) == 1 && party.nets[0]->OwnsPort(3) && !party.nets[1]->OwnsPort(3));
  }
}

void FaultTest() {
  for (const int who : {0, 1, 2}) {  // one differs: 17 for all
    Party party({1, 1, 1});
    party.games[static_cast<std::size_t>(who)]->poke = 57;
    party.Run(600);
    CHECK(party.Results({17, 17, 17}));
  }
  for (const int who : {0, 2}) {  // one closes the game: 0 there, 18 for the others
    Party party({1, 1, 1});
    party.games[static_cast<std::size_t>(who)]->stop_at = 50;
    party.Run(600);
    std::vector<int> expected{18, 18, 18};
    expected[static_cast<std::size_t>(who)] = 0;
    CHECK(party.Results(expected));
  }
  {  // one stops answering (its game hangs): 18 after the timeout
    Party party({1, 1, 1});
    std::thread a([&] { party.games[0]->Run(600); }), b([&] { party.games[1]->Run(600); });
    a.join();
    b.join();
    CHECK(party.games[0]->result == 18 && party.games[1]->result == 18);
  }
  // A joiner that sends input for a port that isn't its own, or out of order.
  for (const int attack : {0, 1, 2, 3}) {
    ++g_port;
    auto options = Host(2);
    options.timeout_seconds = 3;
    Netplay host(options);
    FakeCard card;
    CHECK(host.Open(kFingerprint, card.Exchange()));
    Raw boo(g_port);
    Hello hello;
    hello.nickname = "Boo";
    hello.fingerprint = kFingerprint;
    boo.Send(Frame(Type::Hello, EncodeHello(hello)));
    CHECK(Until({&host}, [&] { return boo.Got(Type::CardDone); }));
    boo.Send(Frame(Type::CardReady, EncodeText(card.Exchange().describe())));
    CHECK(Until({&host}, [&] { boo.Got(Type::Start); return host.GetState() == Netplay::State::Playing; }));
    Input input;
    input.player = 1;
    input.field = static_cast<std::uint64_t>(host.Delay()) + 1;
    input.ports = 0b0010;
    input.pads[1][11] = 1;
    if (attack == 0)
      input.ports = 0b0001;
    else if (attack == 1)
      input.player = 0;
    else if (attack == 2)
      input.field += 1;
    boo.Send(Frame(Type::Input, EncodeInput(input)));
    if (attack == 3)
      boo.Send(Frame(Type::Input, EncodeInput(input)));  // twice the same field
    CHECK(Until({&host}, [&] { return host.GetState() == Netplay::State::Failed; }));
    CHECK(host.ExitCode() == kExitNetConnection);
  }
}

} // namespace

int main(int argc, char **argv) {
  const std::string part = argc > 1 ? argv[1] : "";
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc > 2)
    g_port = std::atoi(argv[2]);
#ifdef _WIN32
  WSADATA data;
  WSAStartup(MAKEWORD(2, 2), &data);
#endif
  if (part == "protocol") {
    ProtocolTest();
  } else if (part == "lobby") {
    LobbyTest();
  } else if (part == "refusal") {
    RefusalTest();
  } else if (part == "game") {
    GameTest();
  } else if (part == "faults") {
    FaultTest();
  } else {
    std::fprintf(stderr, "usage: gp7-netplay-test protocol|lobby|refusal|game|faults [port]\n");
    return 2;
  }
  std::printf("%s: %d checks %s\n", part.c_str(), g_checks, g_failed ? "FAILED" : "OK");
  if (g_failed)
    std::printf("%d failed\n", g_failed);
  return g_failed ? 1 : 0;
}
