// Netplay on the native host (netplay.hpp): the party over TCP and the lockstep game.
#include "netplay.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <thread>
#include <utility>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using SocketLength = int;
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using SocketLength = socklen_t;
#endif

#include "netplay_config.hpp"

namespace gp7 {
namespace {

using namespace std::chrono_literals;
using net::Bytes;
using net::Type;

constexpr std::size_t kMem1 = 24 * 1024 * 1024;
constexpr std::size_t kMaxWaiting = 8;                  // connections that aren't in the party
constexpr std::size_t kMaxQueued = 64 * 1024 * 1024;    // bytes a peer hasn't taken yet
constexpr std::size_t kMaxCard = 32 * 1024 * 1024;      // more than the largest memory card
constexpr std::size_t kMaxCardFiles = 200;              // a memory card has 127 entries
constexpr std::size_t kReadPerPoll = 1024 * 1024;       // of one peer, so it can't keep the others waiting
constexpr std::size_t kPings = 5;                       // round trips before a party without a lobby starts

using Socket = decltype(socket(0, 0, 0));
Socket S(std::intptr_t s) { return static_cast<Socket>(s); }
#ifdef _WIN32
void CloseSocket(std::intptr_t s) { closesocket(S(s)); }
constexpr std::intptr_t kInvalid = static_cast<std::intptr_t>(INVALID_SOCKET);
bool WouldBlock() { return WSAGetLastError() == WSAEWOULDBLOCK; }
bool Connecting() { return WSAGetLastError() == WSAEWOULDBLOCK; }
constexpr int kSendFlags = 0;
constexpr int kStopSending = SD_SEND;
#else
void CloseSocket(std::intptr_t s) { close(S(s)); }
constexpr std::intptr_t kInvalid = -1;
bool WouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
bool Connecting() { return errno == EINPROGRESS; }
#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif
constexpr int kStopSending = SHUT_WR;
#endif

void NonBlocking(std::intptr_t s) {
#ifdef _WIN32
  u_long on = 1;
  ioctlsocket(S(s), FIONBIO, &on);
#else
  fcntl(S(s), F_SETFL, fcntl(S(s), F_GETFL, 0) | O_NONBLOCK);
#endif
}

void NoDelay(std::intptr_t s) {
  int on = 1;
  setsockopt(S(s), IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&on), sizeof(on));
}

net::PadBytes PackPad(const GCPadStatus &pad) {
  return {static_cast<std::uint8_t>(pad.button), static_cast<std::uint8_t>(pad.button >> 8),
          pad.stickX, pad.stickY, pad.substickX, pad.substickY, pad.triggerLeft, pad.triggerRight,
          pad.analogA, pad.analogB, pad.switches, static_cast<std::uint8_t>(pad.isConnected ? 1 : 0)};
}

GCPadStatus UnpackPad(const net::PadBytes &p) {
  GCPadStatus pad{};
  pad.button = static_cast<std::uint16_t>(p[0] | p[1] << 8);
  pad.stickX = p[2];
  pad.stickY = p[3];
  pad.substickX = p[4];
  pad.substickY = p[5];
  pad.triggerLeft = p[6];
  pad.triggerRight = p[7];
  pad.analogA = p[8];
  pad.analogB = p[9];
  pad.switches = p[10];
  pad.isConnected = p[11] != 0;
  return pad;
}

std::string AtField(std::uint64_t field) { return " at field " + std::to_string(field); }

void Log(const std::string &text) { std::fprintf(stderr, "netplay: %s\n", text.c_str()); }

} // namespace

struct Netplay::Peer {
  enum class Phase { Hello, Syncing, Party, Closing };
  explicit Peer(std::intptr_t s, bool is_host) : socket(s), in(is_host) {}
  ~Peer() {
    if (socket != kInvalid)
      CloseSocket(socket);
  }
  std::intptr_t socket;
  net::MessageReader in;
  Bytes out;
  std::size_t out_at = 0;
  Phase phase = Phase::Hello;
  bool dead = false;      // removed at the end of Poll
  bool shut = false;      // Closing: nothing more is sent
  int id = -1;            // the player's number, once accepted
  net::Hello hello;
  bool ready = false;
  int cards = 0;          // sent, not confirmed yet
  Clock::time_point since = Clock::now();  // of this phase
  Clock::time_point heard = Clock::now();
  Clock::time_point pinged{};
  bool ping_open = false;
  std::uint64_t token = 0;
  std::deque<double> rtts;  // seconds, the last ten
  double chat_budget = 5;
  Clock::time_point chatted = Clock::now();
  bool chat_warned = false;

  void Enter(Phase next) {
    phase = next;
    since = heard = Clock::now();
  }
  bool Queued() const { return out_at < out.size(); }
  double Rtt() const { return rtts.empty() ? 0 : *std::min_element(rtts.begin(), rtts.end()); }
};

struct Netplay::Target {
  sockaddr_storage address{};
  SocketLength size = 0;
  std::intptr_t socket = kInvalid;  // the attempt in progress
  ~Target() {
    if (socket != kInvalid)
      CloseSocket(socket);
  }
};

Netplay::Netplay(Options options) : m_options(std::move(options)), m_listen(kInvalid) {
#ifdef _WIN32
  WSADATA data;
  WSAStartup(MAKEWORD(2, 2), &data);
#endif
  m_options.nickname = CleanNickname(m_options.nickname);
  m_options.max_players = std::clamp(m_options.players ? m_options.players : m_options.max_players, 2, net::kMaxPlayers);
  m_pads = CountControllers();
}

Netplay::~Netplay() {
  // Close gently: a socket closed with unread data resets the connection, and the other
  // side would lose what was sent last (the reason of a refusal, a desync, the end).
  const auto deadline = Clock::now() + 2s;
  for (;;) {
    bool open = false;
    for (const auto &peer : m_peers) {
      if (peer->dead || peer->socket == kInvalid)
        continue;
      Flush(*peer);
      if (!peer->Queued() && !peer->shut) {
        shutdown(S(peer->socket), kStopSending);
        peer->shut = true;
      }
      char drain[4096];
      int n;
      while ((n = static_cast<int>(recv(S(peer->socket), drain, sizeof(drain), 0))) > 0) {
      }
      if (n == 0 || !WouldBlock())
        peer->dead = true;
      open |= !peer->dead;
    }
    if (!open || Clock::now() > deadline)
      break;
    std::this_thread::sleep_for(5ms);
  }
  m_peers.clear();
  m_target.reset();
  if (m_listen != kInvalid)
    CloseSocket(m_listen);
#ifdef _WIN32
  WSACleanup();
#endif
}

std::uint64_t Netplay::HashRam(const std::uint8_t *ram, std::size_t size) {
  // 64-bit words, multiply and rotate (fast enough for 24 MB each check).
  std::uint64_t h = 0x9E3779B97F4A7C15ull ^ size;
  std::size_t i = 0;
  for (; i + 8 <= size; i += 8) {
    std::uint64_t word;
    std::memcpy(&word, ram + i, 8);
    h ^= word * 0xC2B2AE3D27D4EB4Full;
    h = (h << 31 | h >> 33) * 0x9E3779B185EBCA87ull;
  }
  for (; i < size; ++i)
    h = (h ^ ram[i]) * 0x100000001B3ull;
  h ^= h >> 29;
  h *= 0xBF58476D1CE4E5B9ull;
  return h ^ h >> 32;
}

// ---- Connections ----

bool Netplay::Open(std::string fingerprint, CardExchange card) {
  m_fingerprint = net::CleanLines(fingerprint, net::kMaxFingerprint);
  m_exchange = std::move(card);
  m_opened = Clock::now();
  if (!m_options.host) {
    StartConnecting();
    return m_state != State::Failed;
  }
  std::string error;
  if (m_exchange.collect && !m_exchange.collect(&m_card, &error)) {
    Fail(netplay_exit::kMismatch, "Can't send the memory card: " + error);
    return false;
  }
  if (m_exchange.describe)
    m_card_text = net::CleanLines(m_exchange.describe(), 512);
  if (!Listen())
    return false;
  net::Player me;
  me.nickname = m_options.nickname;
  me.controllers = m_pads;
  m_lobby.players = {me};
  m_state = State::Lobby;
  PlayersChanged(0);
  UpdateDelay();
  return true;
}

bool Netplay::Listen() {
  m_listen = static_cast<std::intptr_t>(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
  if (m_listen == kInvalid) {
    Fail(netplay_exit::kUnreachable, "Can't open a socket.");
    return false;
  }
#ifndef _WIN32  // on Windows this would let two programs listen on the same port
  int on = 1;
  setsockopt(S(m_listen), SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
#endif
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_ANY);
  address.sin_port = htons(static_cast<std::uint16_t>(m_options.port));
  if (bind(S(m_listen), reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0 ||
      listen(S(m_listen), 8) != 0) {
    Fail(netplay_exit::kUnreachable, "Can't listen on TCP port " + std::to_string(m_options.port) +
                                         ". Another program may be using it; pick another port.");
    return false;
  }
  NonBlocking(m_listen);
  Log("hosting on TCP port " + std::to_string(m_options.port) + ", waiting for players");
  return true;
}

void Netplay::StartConnecting() {
  m_state = State::Connecting;
  addrinfo hints{}, *found = nullptr;
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  if (getaddrinfo(m_options.address.c_str(), std::to_string(m_options.port).c_str(), &hints, &found) != 0 || !found) {
    Fail(netplay_exit::kUnreachable, "Can't find the address " + m_options.address + ".");
    return;
  }
  m_target = std::make_unique<Target>();
  m_target->size = static_cast<SocketLength>(found->ai_addrlen);
  std::memcpy(&m_target->address, found->ai_addr, found->ai_addrlen);
  freeaddrinfo(found);
  m_retry = Clock::now();
}

// Tries again until the host listens (either side may start first).
void Netplay::PollConnecting() {
  const auto now = Clock::now();
  Target &target = *m_target;
  bool connected = false, failed = false;
  if (target.socket == kInvalid && now >= m_retry) {
    target.socket = static_cast<std::intptr_t>(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (target.socket != kInvalid) {
      NonBlocking(target.socket);
      if (connect(S(target.socket), reinterpret_cast<const sockaddr *>(&target.address), target.size) == 0)
        connected = true;
      else
        failed = !Connecting();
    }
  } else if (target.socket != kInvalid) {
    fd_set done, error;
    FD_ZERO(&done);
    FD_ZERO(&error);
    FD_SET(S(target.socket), &done);
    FD_SET(S(target.socket), &error);
    timeval none{0, 0};
    if (select(static_cast<int>(target.socket) + 1, nullptr, &done, &error, &none) > 0) {
      int code = 0;
      SocketLength length = sizeof(code);
      connected = getsockopt(S(target.socket), SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&code), &length) == 0 &&
                  code == 0 && FD_ISSET(S(target.socket), &done);
      failed = !connected;
    }
  }
  if (failed) {
    CloseSocket(target.socket);
    target.socket = kInvalid;
    m_retry = now + 250ms;
  }
  const std::string where = m_options.address + ":" + std::to_string(m_options.port);
  if (connected) {
    NoDelay(target.socket);
    m_peers.push_back(std::make_unique<Peer>(target.socket, true));
    target.socket = kInvalid;
    m_state = State::Joining;
    Log("connected to " + where);
    net::Hello hello;
    hello.nickname = m_options.nickname;
    hello.controllers = m_hello_pads = m_pads;
    hello.delay = m_options.delay;
    hello.fingerprint = m_fingerprint;
    Send(*m_peers[0], Type::Hello, net::EncodeHello(hello));
  } else if (now - m_opened > std::chrono::duration<double>(m_options.timeout_seconds)) {
    Fail(netplay_exit::kUnreachable, "Can't connect to " + where +
                                         ". Check the address, the port and the host's firewall.");
  }
}

void Netplay::Accept() {
  for (;;) {
    const auto s = static_cast<std::intptr_t>(accept(S(m_listen), nullptr, nullptr));
    if (s == kInvalid)
      return;
    const auto waiting = std::count_if(m_peers.begin(), m_peers.end(), [](const auto &peer) { return peer->id < 0; });
    if (waiting >= static_cast<std::ptrdiff_t>(kMaxWaiting)) {
      CloseSocket(s);
      continue;
    }
    NonBlocking(s);
    NoDelay(s);
    m_peers.push_back(std::make_unique<Peer>(s, false));
  }
}

void Netplay::Send(Peer &peer, Type type, const Bytes &payload) {
  if (peer.dead || peer.phase == Peer::Phase::Closing)
    return;
  const Bytes frame = net::Frame(type, payload);
  peer.out.insert(peer.out.end(), frame.begin(), frame.end());
  Flush(peer);
}

// Sends what the connection takes now. An error shows up at the next read.
void Netplay::Flush(Peer &peer) {
  while (peer.Queued()) {
    const std::size_t size = std::min<std::size_t>(peer.out.size() - peer.out_at, 1 << 20);
    const auto n = send(S(peer.socket), reinterpret_cast<const char *>(peer.out.data() + peer.out_at),
                        static_cast<int>(size), kSendFlags);
    if (n <= 0)
      break;
    peer.out_at += static_cast<std::size_t>(n);
  }
  if (!peer.Queued()) {
    peer.out.clear();
    peer.out_at = 0;
  }
}

// To every joiner in the party (joiner: to the host).
void Netplay::Broadcast(Type type, const Bytes &payload, const Peer *except) {
  for (const auto &peer : m_peers)
    if (peer.get() != except && (!m_options.host || peer->phase == Peer::Phase::Party))
      Send(*peer, type, payload);
}

void Netplay::Read(Peer &peer) {
  std::uint8_t data[16 * 1024];
  bool closed = false;
  for (std::size_t total = 0; total < kReadPerPoll;) {
    const auto n = recv(S(peer.socket), reinterpret_cast<char *>(data), sizeof(data), 0);
    if (n <= 0) {
      closed = n == 0 || !WouldBlock();
      break;
    }
    total += static_cast<std::size_t>(n);
    peer.heard = Clock::now();
    if (peer.phase != Peer::Phase::Closing)  // else only waiting for it to close
      peer.in.Feed(data, static_cast<std::size_t>(n));
  }
  net::Message message;
  while (!peer.dead && peer.phase != Peer::Phase::Closing && m_state != State::Failed) {
    const auto result = peer.in.Next(&message);
    if (result == net::MessageReader::Result::NeedMore)
      break;
    if (result == net::MessageReader::Result::Bad) {
      Protocol(peer, peer.in.Error());
      break;
    }
    Handle(peer, message);
  }
  if (closed && !peer.dead) {
    if (peer.phase == Peer::Phase::Closing)
      peer.dead = true;
    else
      Gone(peer, "lost the connection");
  }
}

void Netplay::Poll(int wait_ms) {
  if (m_state == State::Connecting)
    PollConnecting();
  if (m_state == State::Failed)
    return;
  fd_set read, write, error;
  FD_ZERO(&read);
  FD_ZERO(&write);
  FD_ZERO(&error);
  std::intptr_t highest = -1;
  const auto watch = [&](std::intptr_t s, bool reads, bool writes) {
    if (reads)
      FD_SET(S(s), &read);
    if (writes)
      FD_SET(S(s), &write);
    highest = std::max(highest, s);
  };
  if (m_listen != kInvalid)
    watch(m_listen, true, false);
  if (m_target && m_target->socket != kInvalid) {
    watch(m_target->socket, false, true);
    FD_SET(S(m_target->socket), &error);  // where Windows reports a failed connect
  }
  for (const auto &peer : m_peers)
    watch(peer->socket, true, peer->Queued());
  if (highest < 0) {
    std::this_thread::sleep_for(std::chrono::milliseconds(wait_ms));
  } else {
    timeval time{wait_ms / 1000, wait_ms % 1000 * 1000};
    if (select(static_cast<int>(highest) + 1, &read, &write, &error, &time) > 0) {
      if (m_listen != kInvalid && FD_ISSET(S(m_listen), &read))
        Accept();  // (the new ones are read at the next Poll)
      for (std::size_t i = 0; i < m_peers.size() && m_state != State::Failed; ++i) {
        Peer &peer = *m_peers[i];
        if (peer.dead)
          continue;
        if (FD_ISSET(S(peer.socket), &write))
          Flush(peer);
        if (FD_ISSET(S(peer.socket), &read))
          Read(peer);
      }
    }
  }
  if (m_state != State::Failed)
    Tick();
  std::erase_if(m_peers, [](const auto &peer) { return peer->dead; });
}

// ---- Messages ----

void Netplay::Handle(Peer &peer, const net::Message &message) {
  if (message.type == Type::Leave) {
    Gone(peer, "left");
    return;
  }
  switch (message.type) {
  case Type::Input:
  case Type::Hash:
  case Type::End:
  case Type::Done:
  case Type::Desync:
  case Type::Lost:
    if (m_state == State::Playing && (!m_options.host || peer.phase == Peer::Phase::Party))
      HandleGame(peer, message);
    else
      Protocol(peer, "game data before the start");
    return;
  default:
    break;
  }
  if (m_options.host)
    HandleAsHost(peer, message);
  else
    HandleAsJoiner(peer, message);
}

void Netplay::HandleAsHost(Peer &peer, const net::Message &message) {
  if (peer.phase == Peer::Phase::Hello) {
    HandleHello(peer, message);
    return;
  }
  if (message.type == Type::CardReady && peer.cards > 0) {
    if (--peer.cards > 0)
      return;  // a newer card is on its way
    if (net::DecodeText(message.payload) != m_card_text) {
      Log("the joined player's card: " + net::CleanText(net::DecodeText(message.payload), 200));
      net::Refusal refusal;
      refusal.code = net::RefuseCode::Mismatch;
      refusal.reason = "a different memory card";
      Refuse(peer, refusal, peer.hello.nickname);
      return;
    }
    if (peer.phase == Peer::Phase::Syncing) {
      peer.Enter(Peer::Phase::Party);
      net::Player player;
      player.id = peer.id;
      player.nickname = peer.hello.nickname;
      player.controllers = peer.hello.controllers;
      auto &players = m_lobby.players;
      players.insert(std::find_if(players.begin(), players.end(), [&](const net::Player &p) { return p.id > peer.id; }),
                     player);
      PlayersChanged(peer.id);
      SystemLine(player.nickname + " joined.");
    }
    return;
  }
  if (peer.phase != Peer::Phase::Party) {
    Protocol(peer, "message " + std::to_string(static_cast<int>(message.type)) + " while joining");
    return;
  }
  if (message.type == Type::Pong) {
    std::uint64_t token = 0;
    if (!net::DecodeNumber(message.payload, 8, &token) || !peer.ping_open || token != peer.token) {
      Protocol(peer, "an answer to no ping");
      return;
    }
    peer.ping_open = false;
    peer.rtts.push_back(std::chrono::duration<double>(Clock::now() - peer.pinged).count());
    if (peer.rtts.size() > 10)
      peer.rtts.pop_front();
    for (net::Player &player : m_lobby.players)
      if (player.id == peer.id)
        player.ping_ms = static_cast<int>(peer.Rtt() * 1000 + 0.5);
    m_lobby_dirty = true;
    return;
  }
  if (message.type == Type::Status) {
    net::Status status;
    if (!net::DecodeStatus(message.payload, &status)) {
      Protocol(peer, "a broken status");
      return;
    }
    if (m_state != State::Lobby)
      return;  // sent before the start arrived there
    for (net::Player &player : m_lobby.players) {
      if (player.id != peer.id)
        continue;
      if (player.ready != status.ready)
        Log(player.nickname + (status.ready ? " is ready" : " is not ready"));
      m_lobby_dirty |= player.ready != status.ready;
      player.ready = status.ready;
      if (player.controllers != status.controllers) {
        player.controllers = status.controllers;
        PlayersChanged(peer.id);
      }
    }
    return;
  }
  if (message.type == Type::Chat) {
    net::Chat chat;
    if (!net::DecodeChat(message.payload, &chat) || chat.from != peer.id) {
      Protocol(peer, "a broken chat message");
      return;
    }
    if (chat.text.empty() || m_state != State::Lobby)
      return;
    const auto now = Clock::now();
    peer.chat_budget = std::min(5.0, peer.chat_budget + std::chrono::duration<double>(now - peer.chatted).count());
    peer.chatted = now;
    if (peer.chat_budget < 1) {
      if (!peer.chat_warned)
        Send(peer, Type::Chat, net::EncodeChat({net::kNobody, "Not sent: too many messages at once."}));
      peer.chat_warned = true;
      return;
    }
    peer.chat_warned = false;
    peer.chat_budget -= 1;
    AddChat(peer.hello.nickname, chat.text);
    Broadcast(Type::Chat, net::EncodeChat(chat));
    return;
  }
  Protocol(peer, "unexpected message " + std::to_string(static_cast<int>(message.type)));
}

void Netplay::HandleHello(Peer &peer, const net::Message &message) {
  if (message.type != Type::Hello || !net::DecodeHello(message.payload, &peer.hello)) {
    Protocol(peer, "a broken hello");
    return;
  }
  net::Refusal refusal;
  if (peer.hello.version != net::kProtocolVersion) {
    refusal.code = net::RefuseCode::Version;
    refusal.reason = "a different release";
    refusal.details = "host:   netplay protocol " + std::to_string(net::kProtocolVersion) +
                      "\njoined: netplay protocol " + std::to_string(peer.hello.version) + "\n";
    Refuse(peer, refusal, "A player");
    return;
  }
  const std::string nickname = peer.hello.nickname;
  refusal = net::CompareFingerprints(m_fingerprint, peer.hello.fingerprint);
  if (!refusal.reason.empty()) {
    Refuse(peer, refusal, nickname);
    return;
  }
  std::uint8_t taken = 1;
  for (const auto &other : m_peers)
    if (!other->dead && other->id > 0)
      taken |= static_cast<std::uint8_t>(1 << other->id);
  int id = 1;
  while (id < m_options.max_players && (taken >> id & 1))
    ++id;
  if (id >= m_options.max_players) {
    refusal.code = net::RefuseCode::Full;
    refusal.reason = "the party is full";
    Refuse(peer, refusal, nickname);
    return;
  }
  peer.id = id;
  // Everybody's name is different, so the lobby can be read ("Player" is the default).
  const auto used = [&](const std::string &name) {
    if (name == m_options.nickname)
      return true;
    return std::any_of(m_peers.begin(), m_peers.end(), [&](const auto &other) {
      return other.get() != &peer && !other->dead && other->id > 0 && other->hello.nickname == name;
    });
  };
  for (int n = 2; used(peer.hello.nickname); ++n)
    peer.hello.nickname = nickname.substr(0, net::kMaxNickBytes - 4) + " (" + std::to_string(n) + ")";
  peer.Enter(Peer::Phase::Syncing);
  Send(peer, Type::Welcome, net::EncodeNumber(static_cast<std::uint64_t>(id), 1));
  SendCard(peer);
}

void Netplay::SendCard(Peer &peer) {
  ++peer.cards;
  std::size_t bytes = 0;
  for (const card_sync::File &file : m_card.files) {
    Send(peer, Type::CardFile, card_sync::EncodeFile(file));
    bytes += file.data.size();
  }
  Send(peer, Type::CardDone, card_sync::EncodeDone(m_card));
  Log("sent the memory card to " + peer.hello.nickname + " (" + (m_card.present ? "" : "no card, ") +
      std::to_string(m_card.files.size()) + " files, " + std::to_string(bytes) + " bytes)");
}

void Netplay::HandleAsJoiner(Peer &peer, const net::Message &message) {
  switch (message.type) {
  case Type::Refuse: {
    net::Refusal refusal;
    if (m_state != State::Joining && m_state != State::Lobby)
      break;
    if (!net::DecodeRefuse(message.payload, &refusal)) {
      Protocol(peer, "a broken refusal");
      return;
    }
    if (!refusal.details.empty())
      std::fprintf(stderr, "netplay: what differs:\n%s", refusal.details.c_str());
    const bool differs = refusal.code == net::RefuseCode::Version || refusal.code == net::RefuseCode::Mismatch;
    Fail(differs ? netplay_exit::kMismatch : netplay_exit::kUnreachable,
         differs ? "The host refused this PC: it has " + refusal.reason + "."
                 : "The host refused this PC: " + refusal.reason + ".");
    return;
  }
  case Type::Welcome: {
    std::uint64_t id = 0;
    if (m_state != State::Joining || m_self != 0 || !net::DecodeNumber(message.payload, 1, &id) || id < 1 ||
        id >= net::kMaxPlayers) {
      Protocol(peer, "a broken welcome");
      return;
    }
    m_self = static_cast<int>(id);
    return;
  }
  case Type::CardFile: {
    card_sync::File file;
    std::string error;
    if (m_state == State::Playing || m_self == 0 || !card_sync::DecodeFile(message.payload, &file, &error) ||
        !card_sync::IsCardFile(file.name)) {
      Protocol(peer, "save sync: " + (error.empty() ? "unusable file" : error));
      return;
    }
    m_card_bytes += file.data.size();
    for (const card_sync::File &other : m_card.files)
      if (card_sync::SameName(other.name, file.name))
        error = "the same file twice";
    if (!error.empty() || m_card_bytes > kMaxCard || m_card.files.size() >= kMaxCardFiles) {
      Protocol(peer, "save sync: " + (error.empty() ? "too much data" : error));
      return;
    }
    m_card.files.push_back(std::move(file));
    return;
  }
  case Type::CardDone: {
    card_sync::Card card = std::move(m_card);
    const std::size_t bytes = m_card_bytes;
    m_card = {};
    m_card_bytes = 0;
    std::uint32_t count = 0;
    std::uint64_t hash = 0;
    std::string error;
    if (m_state == State::Playing || m_self == 0 ||
        !card_sync::DecodeDone(message.payload, &card, &count, &hash, &error) || count != card.files.size() ||
        hash != card_sync::Hash(card)) {
      Protocol(peer, "save sync: " + (error.empty() ? "the memory card didn't arrive intact" : error));
      return;
    }
    Log("received the host's memory card (" + std::string(card.present ? "" : "no card, ") +
        std::to_string(card.files.size()) + " files, " + std::to_string(bytes) + " bytes)");
    if (m_exchange.apply && !m_exchange.apply(card, &error)) {
      Send(peer, Type::Leave, {});
      Fail(netplay_exit::kMismatch, "Can't use the host's memory card: " + error);
      return;
    }
    Send(peer, Type::CardReady, net::EncodeText(m_exchange.describe ? m_exchange.describe() : std::string()));
    return;
  }
  case Type::Ping: {
    std::uint64_t token = 0;
    if (!net::DecodeNumber(message.payload, 8, &token)) {
      Protocol(peer, "a broken ping");
      return;
    }
    Send(peer, Type::Pong, message.payload);
    return;
  }
  case Type::Lobby: {
    net::LobbyState lobby;
    if (m_state == State::Playing || !net::DecodeLobby(message.payload, &lobby) ||
        std::none_of(lobby.players.begin(), lobby.players.end(),
                     [&](const net::Player &player) { return player.id == m_self && m_self != 0; })) {
      Protocol(peer, "a broken player list");
      return;
    }
    m_lobby = std::move(lobby);
    m_delay = m_lobby.delay;
    if (m_state == State::Joining) {
      m_state = State::Lobby;
      Log("in the party of \"" + NameOf(0) + "\" as \"" + NameOf(m_self) + "\"");
      if (m_ready || m_pads != m_hello_pads)  // may have changed since the hello
        Send(peer, Type::Status, net::EncodeStatus({m_pads, m_ready}));
    }
    return;
  }
  case Type::Chat: {
    net::Chat chat;
    if (!net::DecodeChat(message.payload, &chat)) {
      Protocol(peer, "a broken chat message");
      return;
    }
    if (!chat.text.empty() && m_state != State::Playing)
      AddChat(chat.from == net::kNobody ? std::string() : NameOf(chat.from), chat.text);
    return;
  }
  case Type::Start: {
    net::Start start;
    bool ok = m_state == State::Lobby && net::DecodeStart(message.payload, &start);
    for (const std::uint8_t owner : start.owners)
      ok &= owner == net::kNobody || std::any_of(m_lobby.players.begin(), m_lobby.players.end(),
                                                 [&](const net::Player &player) { return player.id == owner; });
    if (!ok) {
      Protocol(peer, "a broken start");
      return;
    }
    BeginGame(start);
    return;
  }
  default:
    break;
  }
  Protocol(peer, "unexpected message " + std::to_string(static_cast<int>(message.type)));
}

void Netplay::Refuse(Peer &peer, net::Refusal refusal, const std::string &who) {
  const bool differs = refusal.code == net::RefuseCode::Version || refusal.code == net::RefuseCode::Mismatch;
  if (!refusal.details.empty())
    std::fprintf(stderr, "netplay: what differs:\n%s", refusal.details.c_str());
  Send(peer, Type::Refuse, net::EncodeRefuse(refusal));
  peer.Enter(Peer::Phase::Closing);
  const int id = std::exchange(peer.id, -1);
  auto &players = m_lobby.players;
  if (id > 0 && std::erase_if(players, [&](const net::Player &player) { return player.id == id; }))
    PlayersChanged(id);
  const std::string line = who + " was refused: " + (differs ? "they have " : "") + refusal.reason + ".";
  if (m_state == State::Lobby)
    SystemLine(line);
  else
    Log(line);
}

void Netplay::Protocol(Peer &peer, const std::string &what) {
  if (peer.in.OldProtocol()) {
    if (!m_options.host) {
      Fail(netplay_exit::kMismatch, "The host has an older release (netplay protocol 2). All players need the same release.");
      return;
    }
    net::Refusal refusal;  // the old release can't read it, but it sees the connection close
    refusal.code = net::RefuseCode::Version;
    refusal.reason = "an older release (netplay protocol 2)";
    Refuse(peer, refusal, "A player");
    return;
  }
  if (m_options.host && peer.phase == Peer::Phase::Hello) {  // a port scanner, a browser...
    Log("closed a connection that isn't a player (" + what + ")");
    peer.dead = true;
    return;
  }
  Log("bad data from " + (m_options.host ? peer.hello.nickname : std::string("the host")) + ": " + what);
  Gone(peer, "sent bad data");
}

void Netplay::Gone(Peer &peer, const std::string &why) {
  peer.dead = true;
  if (!m_options.host) {
    if (m_state == State::Playing) {
      if (!m_all_done)
        Fail(netplay_exit::kConnection, "The host " + why + AtField(m_field) + ". The game ends for everyone.");
    } else {
      Fail(m_state == State::Lobby ? netplay_exit::kConnection : netplay_exit::kUnreachable, "The host " + why + ".");
    }
    return;
  }
  const int id = std::exchange(peer.id, -1);
  if (peer.phase == Peer::Phase::Hello)
    return;
  const std::string &name = peer.hello.nickname;
  if (peer.phase == Peer::Phase::Syncing) {
    Log(name + " " + why + " while joining");
    return;
  }
  if (m_state == State::Lobby) {
    std::erase_if(m_lobby.players, [&](const net::Player &player) { return player.id == id; });
    PlayersChanged(id);
    SystemLine(name + " " + why + ".");
  } else if (m_state == State::Playing && !m_all_done) {
    EndGame(netplay_exit::kConnection, Type::Lost,
            {m_field, name + " " + why + AtField(m_field) + ". The game ends for everyone."}, &peer);
  }
}

// ---- The lobby ----

int Netplay::CountControllers() const {
  const int count = m_options.pads > 0 ? m_options.pads : m_options.controllers ? m_options.controllers() : 1;
  return std::clamp(count, 1, net::kPorts);
}

std::string Netplay::NameOf(int player) const {
  for (const net::Player &p : m_lobby.players)
    if (p.id == player)
      return p.nickname;
  return "Player " + std::to_string(player + 1);
}

std::string Netplay::PeerNames() const {
  std::string names;
  for (const net::Player &player : m_lobby.players)
    if (player.id != m_self)
      names += (names.empty() ? "" : ", ") + player.nickname;
  return names;
}

void Netplay::AddChat(std::string from, std::string text) {
  if (from.empty())
    Log(text);
  else
    std::fprintf(stderr, "netplay: [chat] %s: %s\n", from.c_str(), text.c_str());
  m_chat.push_back({std::move(from), std::move(text)});
  while (m_chat.size() > kMaxChatLines)
    m_chat.pop_front();
}

void Netplay::SystemLine(const std::string &text) {
  const std::string clean = net::CleanText(text, net::kMaxChatBytes);
  AddChat({}, clean);
  Broadcast(Type::Chat, net::EncodeChat({net::kNobody, clean}));
}

void Netplay::PlayersChanged(int changed) {
  if (m_by_hand)
    net::RepairPorts(&m_lobby.owners, m_lobby.players, changed);
  else
    m_lobby.owners = net::AutoPorts(m_lobby.players);
  m_lobby_dirty = true;
}

void Netplay::UpdateDelay() {
  // The largest delay anybody chose; if nobody did, from the round trips.
  int chosen = m_options.delay;
  std::vector<double> rtts;
  for (const auto &peer : m_peers) {
    if (peer->dead || peer->phase != Peer::Phase::Party)
      continue;
    chosen = std::max(chosen, peer->hello.delay);
    rtts.push_back(peer->Rtt());
  }
  m_delay = m_lobby.delay = chosen != kNetplayDelayAuto ? chosen : DelayForParty(rtts, m_options.field_seconds);
}

void Netplay::Tick() {
  const auto now = Clock::now();
  const auto passed = [&](Clock::time_point since, double seconds) {
    return now - since > std::chrono::duration<double>(seconds);
  };
  for (std::size_t i = 0; i < m_peers.size() && m_state != State::Failed; ++i) {
    Peer &peer = *m_peers[i];
    if (peer.dead)
      continue;
    if (peer.out.size() - peer.out_at > kMaxQueued) {
      Gone(peer, "stopped answering");
      continue;
    }
    if (!m_options.host) {
      if (m_state != State::Playing && passed(peer.heard, m_options.silence_seconds))
        Gone(peer, "stopped answering");
      continue;
    }
    switch (peer.phase) {
    case Peer::Phase::Hello:
      if (passed(peer.since, m_options.hello_seconds))
        Protocol(peer, "no hello");
      break;
    case Peer::Phase::Syncing:
      if (passed(peer.since, m_options.timeout_seconds))
        Gone(peer, "stopped answering");
      break;
    case Peer::Phase::Closing:
      if (!peer.Queued() && !peer.shut) {
        shutdown(S(peer.socket), kStopSending);
        peer.shut = true;
      }
      if (passed(peer.since, 3))
        peer.dead = true;
      break;
    case Peer::Phase::Party:
      if (m_state != State::Lobby)
        break;
      if (passed(peer.heard, m_options.silence_seconds)) {
        Gone(peer, "stopped answering");
      } else if (!peer.ping_open && (peer.rtts.size() < kPings || passed(peer.pinged, 1))) {
        peer.ping_open = true;
        peer.pinged = Clock::now();
        Send(peer, Type::Ping, net::EncodeNumber(++peer.token, 8));
      }
      break;
    }
  }
  if (!m_options.host || m_state != State::Lobby)
    return;
  if (m_lobby_dirty && passed(m_lobby_sent, 0.05)) {
    UpdateDelay();
    Broadcast(Type::Lobby, net::EncodeLobby(m_lobby));
    m_lobby_dirty = false;
    m_lobby_sent = now;
  }
  if (m_options.players > 0 && static_cast<int>(m_lobby.players.size()) >= m_options.players &&
      std::all_of(m_peers.begin(), m_peers.end(), [](const auto &peer) {
        return peer->dead || peer->phase != Peer::Phase::Party || (peer->cards == 0 && peer->rtts.size() >= kPings);
      }))
    StartParty();
}

void Netplay::SetReady(bool ready) {
  if (m_ready == ready)
    return;
  m_ready = ready;
  if (m_state != State::Lobby)
    return;
  if (m_options.host) {
    m_lobby.players[0].ready = ready;
    m_lobby_dirty = true;
  } else {
    Broadcast(Type::Status, net::EncodeStatus({m_pads, m_ready}));
  }
}

void Netplay::SetControllers(int count) {
  count = std::clamp(count, 1, net::kPorts);
  if (m_options.pads > 0 || count == m_pads || m_state == State::Playing)
    return;
  m_pads = count;
  if (m_state != State::Lobby)
    return;
  if (m_options.host) {
    m_lobby.players[0].controllers = count;
    PlayersChanged(0);
  } else {
    Broadcast(Type::Status, net::EncodeStatus({m_pads, m_ready}));
  }
}

bool Netplay::Say(const std::string &text) {
  const std::string clean = net::CleanText(text, net::kMaxChatBytes);
  if (clean.empty() || m_state != State::Lobby)
    return false;
  if (m_options.host)
    AddChat(m_options.nickname, clean);
  Broadcast(Type::Chat, net::EncodeChat({m_self, clean}));  // a joiner sees it when the host sends it back
  return true;
}

bool Netplay::AssignPort(int port, int player) {
  if (!m_options.host || m_state != State::Lobby ||
      !net::AssignPort(&m_lobby.owners, m_lobby.players, port, player))
    return false;
  m_by_hand = true;
  m_lobby_dirty = true;
  Log("port " + std::to_string(port + 1) + " goes to " + (player == net::kNobody ? "nobody" : NameOf(player)));
  return true;
}

bool Netplay::CanStart(std::string *why) const {
  std::string reason;
  if (!m_options.host || m_state != State::Lobby)
    reason = "Only the host can start.";
  else if (m_lobby.players.size() < 2)
    reason = "Waiting for another player to join.";
  else if (std::any_of(m_peers.begin(), m_peers.end(), [](const auto &peer) {
             return !peer->dead && peer->phase == Peer::Phase::Party && peer->cards > 0;
           }))
    reason = "Sending the host's saves.";
  else if (m_options.players == 0) {
    if (net::UsedPorts(m_lobby.owners) < 2)
      reason = "At least 2 ports must be used.";
    else
      for (const net::Player &player : m_lobby.players)
        if (!player.ready && reason.empty())
          reason = player.id == m_self ? "Press Ready when you are." : "Waiting for " + player.nickname + " to be ready.";
  }
  if (why)
    *why = reason;
  return reason.empty();
}

bool Netplay::StartParty() {
  if (!CanStart())
    return false;
  if (m_exchange.collect) {
    // The host plays on its own card; the others have the copy from when they joined.
    card_sync::Card now;
    std::string error;
    if (!m_exchange.collect(&now, &error)) {
      if (m_options.players > 0)
        Fail(netplay_exit::kMismatch, "Can't send the memory card: " + error);
      else
        SystemLine("Can't start: the host's memory card can't be read.");
      return false;
    }
    if (card_sync::Hash(now) != card_sync::Hash(m_card)) {
      m_card = std::move(now);
      if (m_exchange.describe)
        m_card_text = net::CleanLines(m_exchange.describe(), 512);
      SystemLine("The host's saves have changed; sending them again.");
      for (const auto &peer : m_peers) {
        if (peer->dead || peer->phase == Peer::Phase::Closing || peer->phase == Peer::Phase::Hello)
          continue;
        SendCard(*peer);
      }
      return false;
    }
  }
  CloseSocket(m_listen);
  m_listen = kInvalid;
  for (const auto &peer : m_peers) {
    if (peer->dead || peer->phase == Peer::Phase::Party || peer->phase == Peer::Phase::Closing)
      continue;
    net::Refusal refusal;
    refusal.code = net::RefuseCode::Closed;
    refusal.reason = "the party has already started";
    Refuse(*peer, refusal, peer->hello.nickname.empty() ? "A player" : peer->hello.nickname);
  }
  UpdateDelay();
  net::Start start;
  start.delay = m_delay;
  start.owners = m_lobby.owners;
  for (int port = 0; port < net::kPorts; ++port)
    if (start.owners[static_cast<std::size_t>(port)] != net::kNobody)
      start.connected |= static_cast<std::uint8_t>(1 << port);
  // Without a lobby the host keeps the ports nobody plays, for a pad plugged in later.
  if (m_options.players > 0 && m_options.pads == 0)
    std::replace(start.owners.begin(), start.owners.end(), net::kNobody, std::uint8_t{0});
  Broadcast(Type::Lobby, net::EncodeLobby(m_lobby));
  Broadcast(Type::Start, net::EncodeStart(start));
  BeginGame(start);
  return true;
}

void Netplay::BeginGame(const net::Start &start) {
  m_delay = start.delay;
  m_owners = start.owners;
  m_connected = start.connected;
  m_players = 0;
  std::string who;
  for (const net::Player &player : m_lobby.players) {
    m_players |= static_cast<std::uint8_t>(1 << player.id);
    m_progress[static_cast<std::size_t>(player.id)].input = static_cast<std::uint64_t>(m_delay);
    std::string ports;
    for (int port = 0; port < net::kPorts; ++port)
      if (m_owners[static_cast<std::size_t>(port)] == player.id && (m_connected >> port & 1))
        ports += (ports.empty() ? "" : ", ") + std::to_string(port + 1);
    who += (who.empty() ? "" : "; ") + player.nickname + " (" + (ports.empty() ? "no port" : "port " + ports) + ")";
  }
  m_state = State::Playing;
  Log("the party starts: " + who + "; input delay " + std::to_string(m_delay) + " fields, RAM check every " +
      std::to_string(m_options.hash_interval) + " fields");
}

bool Netplay::KeepWaiting() {
  const auto now = Clock::now();
  if (m_options.wait && !m_cancelled && now - m_last_wait >= 100ms) {
    m_last_wait = now;
    if (!m_options.wait())
      Quit();
  }
  return !m_cancelled;
}

void Netplay::Quit() {
  if (m_cancelled || m_state == State::Failed)
    return;
  m_cancelled = true;
  for (const auto &peer : m_peers)
    if (!m_options.host || peer->phase != Peer::Phase::Hello)
      Send(*peer, Type::Leave, {});
  Log(m_state == State::Connecting ? "cancelled while connecting" : "left the party");
  m_state = State::Failed;
}

bool Netplay::Connect(std::string fingerprint, CardExchange card, int *exit_code) {
  *exit_code = 0;
  m_ready = true;
  if (Open(std::move(fingerprint), std::move(card))) {
    while (m_state != State::Playing && m_state != State::Failed) {
      Poll(50);
      if (m_state == State::Playing || m_state == State::Failed || !KeepWaiting())
        break;
      SetControllers(CountControllers());
      if (m_options.host && !m_options.wait &&
          Clock::now() - m_opened > std::chrono::duration<double>(m_options.timeout_seconds))
        Fail(netplay_exit::kUnreachable, "Not enough players joined within " +
                                             std::to_string(static_cast<int>(m_options.timeout_seconds)) + " s.");
    }
  }
  if (m_state == State::Playing)
    return true;
  *exit_code = m_exit;
  return false;
}

void Netplay::Fail(int code, const std::string &reason) {
  if (m_state == State::Failed)
    return;
  m_state = State::Failed;
  m_exit = code;
  m_reason = reason;
  Log(reason);
}

// ---- The game ----

std::uint64_t Netplay::MaxField() const {
  // Nobody can be further ahead than the delay (they need this PC's input too), and sends
  // input for the delay after that.
  return m_field + 2 * static_cast<std::uint64_t>(m_delay) + 2;
}

bool Netplay::OwnsPort(std::uint32_t port) const { return port < net::kPorts && m_owners[port] == m_self; }

std::uint32_t Netplay::LocalPortFor(std::uint32_t port) const {
  std::uint32_t local = 0;
  for (std::uint32_t p = 0; p < port && p < net::kPorts; ++p)
    local += m_owners[p] == m_self ? 1 : 0;
  return local;
}

GCPadStatus Netplay::Pad(std::uint32_t port, std::uint64_t field) const {
  GCPadStatus neutral{};
  neutral.isConnected = field <= static_cast<std::uint64_t>(m_delay) && port < net::kPorts && (m_connected >> port & 1);
  if (port >= net::kPorts || field <= static_cast<std::uint64_t>(m_delay) || m_owners[port] == net::kNobody)
    return neutral;
  const auto found = m_inputs.find(field);
  return found == m_inputs.end() ? neutral : found->second.pads[port];
}

void Netplay::HandleGame(Peer &peer, const net::Message &message) {
  const int from = m_options.host ? peer.id : 0;
  Progress &progress = m_progress[static_cast<std::size_t>(from)];
  switch (message.type) {
  case Type::Input: {
    net::Input input;
    if (!net::DecodeInput(message.payload, &input)) {
      Protocol(peer, "broken input");
      return;
    }
    const bool allowed = m_options.host ? input.player == peer.id
                                        : input.player != m_self && (m_players >> input.player & 1);
    if (!allowed || input.ports != net::PortMask(m_owners, input.player)) {
      Protocol(peer, "input for somebody else's port");
      return;
    }
    Progress &player = m_progress[static_cast<std::size_t>(input.player)];
    if (input.field != player.input + 1 || input.field > MaxField() || player.ended) {
      Protocol(peer, "input for field " + std::to_string(input.field) + " instead of " + std::to_string(player.input + 1));
      return;
    }
    player.input = input.field;
    FieldInput &all = m_inputs[input.field];
    for (std::size_t port = 0; port < net::kPorts; ++port)
      if (input.ports >> port & 1)
        all.pads[port] = UnpackPad(input.pads[port]);
    all.players |= static_cast<std::uint8_t>(1 << input.player);
    if (m_options.host)
      Broadcast(Type::Input, message.payload, &peer);
    return;
  }
  case Type::Hash: {
    net::FieldHash value;
    if (!net::DecodeFieldHash(message.payload, &value) || m_options.hash_interval <= 0 ||
        value.field != progress.hashed + static_cast<std::uint64_t>(m_options.hash_interval) || value.field > MaxField()) {
      Protocol(peer, "a broken RAM check");
      return;
    }
    progress.hashed = value.field;
    progress.hashes[value.field] = value.hash;
    CheckHashes();
    return;
  }
  case Type::End: {
    net::FieldHash value;
    if (!net::DecodeFieldHash(message.payload, &value) || progress.ended) {
      Protocol(peer, "a broken end");
      return;
    }
    progress.ended = true;
    progress.end_field = value.field;
    progress.end_hash = value.hash;
    return;
  }
  case Type::Done:
    if (!progress.ended) {
      Protocol(peer, "the end before the end");
      return;
    }
    m_all_done = true;
    return;
  case Type::Desync:
  case Type::Lost: {
    net::Notice notice;
    if (!net::DecodeNotice(message.payload, &notice)) {
      Protocol(peer, "a broken notice");
      return;
    }
    EndGame(message.type == Type::Desync ? netplay_exit::kDesync : netplay_exit::kConnection, message.type, notice, &peer);
    return;
  }
  default:
    Protocol(peer, "unexpected message");
  }
}

// Ends the game on every PC: tells everybody else (`except`: who told us).
void Netplay::EndGame(int code, Type type, const net::Notice &notice, const Peer *except) {
  if (m_state == State::Failed)
    return;
  if (m_options.host || type == Type::Desync)
    Broadcast(type, net::EncodeNotice(notice), except);
  Fail(code, notice.text);
}

bool Netplay::CheckHashes() {
  for (auto own = m_own_hashes.begin(); own != m_own_hashes.end();) {
    bool all = true;
    for (int player = 0; player < net::kMaxPlayers; ++player) {
      // The host compares everybody; a joiner has the host's hashes.
      if (player == m_self || !(m_players >> player & 1) || (!m_options.host && player != 0))
        continue;
      const auto &hashes = m_progress[static_cast<std::size_t>(player)].hashes;
      const auto found = hashes.find(own->first);
      if (found == hashes.end()) {
        all = false;
        continue;
      }
      if (found->second != own->second) {
        std::fprintf(stderr, "netplay: RAM hash here %016llX, there %016llX\n",
                     static_cast<unsigned long long>(own->second), static_cast<unsigned long long>(found->second));
        EndGame(netplay_exit::kDesync, Type::Desync,
                {own->first, "desync" + AtField(own->first) + ": the game of " + NameOf(m_options.host ? player : m_self) +
                                 " differs from the host's. The game ends for everyone."},
                nullptr);
        return false;
      }
    }
    if (!all) {
      ++own;
      continue;
    }
    ++m_checks;
    for (Progress &progress : m_progress)
      progress.hashes.erase(own->first);
    own = m_own_hashes.erase(own);
  }
  return true;
}

bool Netplay::OnField(std::uint64_t field, const std::array<GCPadStatus, 4> &local, const std::uint8_t *ram,
                      std::size_t ram_size) {
  if (m_state != State::Playing)
    return false;
  m_field = field;
  // This PC's ports for field + delay.
  net::Input input;
  input.player = m_self;
  input.field = field + static_cast<std::uint64_t>(m_delay);
  input.ports = net::PortMask(m_owners, m_self);
  FieldInput &all = m_inputs[input.field];
  for (std::uint32_t port = 0, own = 0; port < net::kPorts; ++port) {
    if (!OwnsPort(port))
      continue;
    GCPadStatus pad = local[own];
    if (own++ == 0)
      pad.isConnected = true;  // a player's first controller (or keyboard) is always there
    all.pads[port] = pad;
    input.pads[port] = PackPad(pad);
  }
  all.players |= static_cast<std::uint8_t>(1 << m_self);
  Broadcast(Type::Input, net::EncodeInput(input));
  if (m_options.hash_interval > 0 && field % static_cast<std::uint64_t>(m_options.hash_interval) == 0) {
    const std::uint64_t hash = HashRam(ram, std::min(ram_size, kMem1));
    m_own_hashes[field] = hash;
    Broadcast(Type::Hash, net::EncodeFieldHash({field, hash}));
    if (!CheckHashes())
      return false;
  }
  Poll(0);
  // Wait for everybody's input for this field.
  const auto started = Clock::now();
  bool told = false;
  bool waiting_notified = false;
  struct WaitingGuard {
    std::function<void(bool)> &cb;
    bool &active;
    ~WaitingGuard() {
      if (active && cb)
        cb(false);
    }
  } waiting_guard{m_options.on_waiting, waiting_notified};
  while (m_state == State::Playing && field > static_cast<std::uint64_t>(m_delay)) {
    const int missing = m_players & ~m_inputs[field].players;
    if (!missing)
      break;
    if (!waiting_notified) {
      waiting_notified = true;
      if (m_options.on_waiting)
        m_options.on_waiting(true);
    }
    int player = 0;
    while (!(missing >> player & 1))
      ++player;
    const auto waited = Clock::now() - started;
    const Progress &progress = m_progress[static_cast<std::size_t>(player)];
    if (progress.ended || waited > std::chrono::duration<double>(m_options.timeout_seconds)) {
      EndGame(netplay_exit::kConnection, Type::Lost,
              {field, NameOf(player) + (progress.ended ? " stopped" + AtField(progress.end_field)
                                                       : " stopped answering" + AtField(field)) +
                          ". The game ends for everyone."},
              nullptr);
      break;
    }
    if (!told && waited > 3s) {
      Log("waiting for " + NameOf(player) + AtField(field));
      told = true;
    }
    Poll(100);
    if (!KeepWaiting())
      break;
  }
  if (m_state != State::Playing)
    return false;
  // Fields already played are no longer needed.
  m_inputs.erase(m_inputs.begin(), m_inputs.lower_bound(field));
  return true;
}

int Netplay::Finish(std::uint64_t field, const std::uint8_t *ram, std::size_t ram_size, int run_result) {
  if (m_cancelled)
    return run_result;
  if (m_state != State::Playing)
    return m_exit;
  m_field = field;
  const std::uint64_t hash = HashRam(ram, std::min(ram_size, kMem1));
  Broadcast(Type::End, net::EncodeFieldHash({field, hash}));
  if (run_result != 0)
    return run_result;  // it broke off here; the others see the early end
  const auto started = Clock::now();
  std::uint8_t compared = static_cast<std::uint8_t>(1 << m_self);
  while (m_state == State::Playing) {
    for (int player = 0; player < net::kMaxPlayers; ++player) {
      const Progress &progress = m_progress[static_cast<std::size_t>(player)];
      if (!progress.ended || (compared >> player & 1))
        continue;
      compared |= static_cast<std::uint8_t>(1 << player);
      if (progress.end_field == field && progress.end_hash == hash)
        continue;
      std::fprintf(stderr, "netplay: end: here field %llu hash %016llX, there field %llu hash %016llX\n",
                   static_cast<unsigned long long>(field), static_cast<unsigned long long>(hash),
                   static_cast<unsigned long long>(progress.end_field),
                   static_cast<unsigned long long>(progress.end_hash));
      const std::uint64_t at = std::min(field, progress.end_field);
      EndGame(netplay_exit::kDesync, Type::Desync,
              {at, "desync" + AtField(at) + ": the game of " + NameOf(m_options.host ? player : m_self) +
                       " ended differently from the host's."},
              nullptr);
      return m_exit;
    }
    if (m_options.host && (compared & m_players) == m_players) {
      Broadcast(Type::Done, {});
      m_all_done = true;
    }
    if (m_all_done)
      break;
    if (Clock::now() - started > std::chrono::duration<double>(m_options.timeout_seconds)) {
      EndGame(netplay_exit::kConnection, Type::Lost, {field, "A player stopped answering before the end."}, nullptr);
      break;
    }
    Poll(100);
    if (!KeepWaiting())
      return run_result;
  }
  if (m_state != State::Playing)
    return m_exit;
  std::fprintf(stderr, "netplay: in sync to the end, field %llu, %llu RAM checks, final hash %016llX\n",
               static_cast<unsigned long long>(field), static_cast<unsigned long long>(m_checks),
               static_cast<unsigned long long>(hash));
  return run_result;
}

} // namespace gp7
