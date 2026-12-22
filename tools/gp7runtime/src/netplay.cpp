// Netplay on the native host (netplay.hpp): lockstep input over one TCP connection.
#include "netplay.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <set>
#include <sstream>
#include <thread>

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
#include <sys/socket.h>
#include <unistd.h>
using SocketLength = socklen_t;
#endif

#include "core.hpp"
#include "netplay_config.hpp"

namespace gp7 {
namespace {

constexpr std::size_t kMem1 = 24 * 1024 * 1024;
constexpr std::size_t kPadBytes = 12;
constexpr std::uint32_t kMaxMessage = 1 << 20;

#ifdef _WIN32
void CloseSocket(std::intptr_t s) { closesocket(static_cast<SOCKET>(s)); }
constexpr std::intptr_t kInvalid = static_cast<std::intptr_t>(INVALID_SOCKET);
#else
void CloseSocket(std::intptr_t s) { close(static_cast<int>(s)); }
constexpr std::intptr_t kInvalid = -1;
#endif

void Put64(std::vector<std::uint8_t> *out, std::uint64_t value) {
  for (int i = 0; i < 8; ++i)
    out->push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}

std::uint64_t Get64(const std::uint8_t *p) {
  std::uint64_t value = 0;
  for (int i = 7; i >= 0; --i)
    value = value << 8 | p[i];
  return value;
}

void PutPad(std::vector<std::uint8_t> *out, const GCPadStatus &pad) {
  out->push_back(static_cast<std::uint8_t>(pad.button));
  out->push_back(static_cast<std::uint8_t>(pad.button >> 8));
  for (std::uint8_t value : {pad.stickX, pad.stickY, pad.substickX, pad.substickY, pad.triggerLeft,
                             pad.triggerRight, pad.analogA, pad.analogB, pad.switches})
    out->push_back(value);
  out->push_back(pad.isConnected ? 1 : 0);
}

GCPadStatus GetPad(const std::uint8_t *p) {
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

// Up to the delay (the first field hook is field 1): neutral, ports 1 and 2 connected (as the owners report them).
GCPadStatus Neutral(std::uint32_t port) {
  GCPadStatus pad{};
  pad.isConnected = port < 2;
  return pad;
}

void SetTimeout(std::intptr_t s, double seconds) {
#ifdef _WIN32
  const DWORD ms = static_cast<DWORD>(seconds * 1000);
  setsockopt(static_cast<SOCKET>(s), SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&ms),
             sizeof(ms));
#else
  timeval tv{};
  tv.tv_sec = static_cast<time_t>(seconds);
  tv.tv_usec = static_cast<suseconds_t>((seconds - tv.tv_sec) * 1e6);
  setsockopt(static_cast<int>(s), SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
}

void SetBlocking(std::intptr_t s, bool blocking) {
#ifdef _WIN32
  u_long off = blocking ? 0 : 1;
  ioctlsocket(static_cast<SOCKET>(s), FIONBIO, &off);
#else
  const int flags = fcntl(static_cast<int>(s), F_GETFL, 0);
  fcntl(static_cast<int>(s), F_SETFL, blocking ? flags & ~O_NONBLOCK : flags | O_NONBLOCK);
#endif
}

void NoDelay(std::intptr_t s) {
  int on = 1;
  setsockopt(static_cast<decltype(socket(0, 0, 0))>(s), IPPROTO_TCP, TCP_NODELAY,
             reinterpret_cast<const char *>(&on), sizeof(on));
}

std::vector<std::string> Lines(const std::string &text) {
  std::vector<std::string> lines;
  std::istringstream in(text);
  for (std::string line; std::getline(in, line);)
    lines.push_back(line);
  return lines;
}

} // namespace

Netplay::Netplay(Options options) : m_options(std::move(options)) {
#ifdef _WIN32
  WSADATA data;
  WSAStartup(MAKEWORD(2, 2), &data);
#endif
}

Netplay::~Netplay() {
  if (m_socket != kInvalid) {
    // Close gently: a socket closed with unread data resets the connection, and
    // the other side would lose what was sent last (the desync notice, the end).
#ifdef _WIN32
    shutdown(static_cast<SOCKET>(m_socket), SD_SEND);
#else
    shutdown(static_cast<int>(m_socket), SHUT_WR);
#endif
    SetTimeout(m_socket, 2);
    char drain[4096];
    while (recv(static_cast<decltype(socket(0, 0, 0))>(m_socket), drain, sizeof(drain), 0) > 0) {
    }
    CloseSocket(m_socket);
  }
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

bool Netplay::KeepWaiting() {
  if (!m_cancelled && m_options.wait && !m_options.wait())
    m_cancelled = true;
  return !m_cancelled;
}

bool Netplay::TryConnect(const void *address, std::size_t size,
                         std::chrono::steady_clock::time_point deadline) {
  using Socket = decltype(socket(0, 0, 0));
  const auto s = static_cast<Socket>(m_socket);
  SetBlocking(m_socket, false);
  if (connect(s, static_cast<const sockaddr *>(address), static_cast<SocketLength>(size)) != 0) {
#ifdef _WIN32
    if (WSAGetLastError() != WSAEWOULDBLOCK)
      return false;
#else
    if (errno != EINPROGRESS)
      return false;
#endif
    for (;;) {
      fd_set done, failed;
      FD_ZERO(&done);
      FD_ZERO(&failed);
      FD_SET(s, &done);
      FD_SET(s, &failed);
      timeval tv{0, 100'000};
      const int ready = select(static_cast<int>(m_socket) + 1, nullptr, &done, &failed, &tv);
      if (!KeepWaiting() || ready < 0)
        return false;
      if (ready > 0) {
        int error = 0;
        SocketLength length = sizeof(error);
        if (getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&error), &length) != 0 ||
            error != 0 || !FD_ISSET(s, &done))
          return false;
        break;
      }
      if (std::chrono::steady_clock::now() > deadline)
        return false;
    }
  }
  SetBlocking(m_socket, true);
  return true;
}

bool Netplay::Connect(const std::function<std::string(int delay)> &describe, int *exit_code) {
  *exit_code = netplay_exit::kUnreachable;
  const auto deadline =
      std::chrono::steady_clock::now() +
      std::chrono::milliseconds(static_cast<long long>(m_options.timeout_seconds * 1000));
  if (m_options.host) {
    m_listen = static_cast<std::intptr_t>(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (m_listen == kInvalid) {
      std::fprintf(stderr, "netplay: can't open a socket\n");
      return false;
    }
    int on = 1;
    setsockopt(static_cast<decltype(socket(0, 0, 0))>(m_listen), SOL_SOCKET, SO_REUSEADDR,
               reinterpret_cast<const char *>(&on), sizeof(on));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(static_cast<std::uint16_t>(m_options.port));
    if (bind(static_cast<decltype(socket(0, 0, 0))>(m_listen),
             reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0 ||
        listen(static_cast<decltype(socket(0, 0, 0))>(m_listen), 1) != 0) {
      std::fprintf(stderr, "netplay: can't listen on TCP port %d\n", m_options.port);
      return false;
    }
    std::fprintf(stderr, "netplay: hosting on TCP port %d, waiting for the other player\n",
                 m_options.port);
    // Wait with select so the host gives up after the timeout.
    for (;;) {
      fd_set read{};
      FD_ZERO(&read);
      FD_SET(static_cast<decltype(socket(0, 0, 0))>(m_listen), &read);
      timeval tv{0, 100'000};
      const int ready = select(static_cast<int>(m_listen) + 1, &read, nullptr, nullptr, &tv);
      if (ready > 0)
        break;
      if (!KeepWaiting()) {
        std::fprintf(stderr, "netplay: cancelled while waiting for the other player\n");
        *exit_code = 0;
        return false;
      }
      if (!m_options.wait && std::chrono::steady_clock::now() > deadline) {
        std::fprintf(stderr, "netplay: nobody joined within %.0f s\n", m_options.timeout_seconds);
        return false;
      }
    }
    m_socket = static_cast<std::intptr_t>(
        accept(static_cast<decltype(socket(0, 0, 0))>(m_listen), nullptr, nullptr));
    if (m_socket == kInvalid) {
      std::fprintf(stderr, "netplay: accept failed\n");
      return false;
    }
  } else {
    std::string host = m_options.address;
    addrinfo hints{}, *found = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host.c_str(), std::to_string(m_options.port).c_str(), &hints, &found) != 0 ||
        !found) {
      std::fprintf(stderr, "netplay: can't resolve %s\n", host.c_str());
      return false;
    }
    // Retry until the host listens (either side may start first).
    for (;;) {
      m_socket = static_cast<std::intptr_t>(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
      if (m_socket != kInvalid && TryConnect(found->ai_addr, found->ai_addrlen, deadline))
        break;
      CloseSocket(m_socket);
      m_socket = kInvalid;
      if (!KeepWaiting()) {
        std::fprintf(stderr, "netplay: cancelled while connecting\n");
        *exit_code = 0;
        freeaddrinfo(found);
        return false;
      }
      if (std::chrono::steady_clock::now() > deadline) {
        std::fprintf(stderr, "netplay: can't connect to %s:%d\n", host.c_str(), m_options.port);
        freeaddrinfo(found);
        return false;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    freeaddrinfo(found);
    std::fprintf(stderr, "netplay: connected to %s:%d\n", host.c_str(), m_options.port);
  }
  NoDelay(m_socket);
  SetTimeout(m_socket, m_options.timeout_seconds);

  // Before the hello: nicknames, the round trip, the delay. None of it is in the
  // description, and the guest doesn't run yet, so determinism is not touched.
  Type type;
  std::vector<std::uint8_t> payload;
  {
    const std::string mine = "nick=" + CleanNickname(m_options.nickname) + "\ndelay=" +
                             std::to_string(m_options.delay) + "\n";
    if (!Send(kTune, std::vector<std::uint8_t>(mine.begin(), mine.end())))
      return false;
    if (!Receive(&type, &payload) || type != kTune) {
      std::fprintf(stderr, "netplay: no answer to the handshake (is the other side the same version?)\n");
      return false;
    }
    const std::string theirs(payload.begin(), payload.end());
    int peer_delay = kNetplayDelayAuto;
    for (const std::string &line : Lines(theirs)) {
      if (line.rfind("nick=", 0) == 0)
        m_peer_nickname = CleanNickname(line.substr(5));
      else if (line.rfind("delay=", 0) == 0)
        peer_delay = std::atoi(line.c_str() + 6);
    }
    constexpr int kPings = 5;
    const std::vector<std::uint8_t> ping(8, 0);
    if (m_options.host) {
      for (int i = 0; i < kPings; ++i) {
        if (!Receive(&type, &payload) || type != kPing || !Send(kPong, payload))
          return false;
      }
      if (!Receive(&type, &payload) || type != kDelay || payload.size() != 4) {
        std::fprintf(stderr, "netplay: no answer to the handshake\n");
        return false;
      }
      const int decided = static_cast<int>(payload[0] | payload[1] << 8 | payload[2] << 16 |
                                           std::uint32_t{payload[3]} << 24);
      if (decided < 0 || decided > kNetplayDelayMax) {
        std::fprintf(stderr, "netplay: the other player sent an invalid input delay\n");
        return false;
      }
      if (m_options.delay == kNetplayDelayAuto)
        m_options.delay = decided;
    } else {
      double best = 1e9;
      for (int i = 0; i < kPings; ++i) {
        const auto start = std::chrono::steady_clock::now();
        if (!Send(kPing, ping) || !Receive(&type, &payload) || type != kPong)
          return false;
        best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
      }
      m_rtt = best;
      int decided = m_options.delay != kNetplayDelayAuto ? m_options.delay
                    : peer_delay != kNetplayDelayAuto    ? peer_delay
                                                         : DelayFromRtt(m_rtt);
      std::vector<std::uint8_t> out;
      for (int i = 0; i < 4; ++i)
        out.push_back(static_cast<std::uint8_t>(static_cast<std::uint32_t>(decided) >> (8 * i)));
      if (!Send(kDelay, out))
        return false;
      m_options.delay = decided;
    }
    std::fprintf(stderr, "netplay: %s is \"%s\", input delay %d fields\n",
                 m_options.host ? "the player who joined" : "the host", m_peer_nickname.c_str(), m_options.delay);
    if (!m_options.host)
      std::fprintf(stderr, "netplay: round trip %.1f ms\n", m_rtt * 1000);
  }
  if (!ExchangeCard(exit_code))
    return false;
  const std::string description = describe(m_options.delay);
  if (!Send(kHello, std::vector<std::uint8_t>(description.begin(), description.end())))
    return false;
  if (!Receive(&type, &payload) || type != kHello) {
    std::fprintf(stderr, "netplay: no answer to the handshake\n");
    return false;
  }
  const std::string theirs(payload.begin(), payload.end());
  if (theirs != description) {
    std::fprintf(stderr, "netplay: the other player's game or settings differ; refused\n");
    const auto mine_lines = Lines(description), their_lines = Lines(theirs);
    const std::set<std::string> mine_set(mine_lines.begin(), mine_lines.end()),
        their_set(their_lines.begin(), their_lines.end());
    for (const auto &line : mine_lines)
      if (!their_set.count(line))
        std::fprintf(stderr, "netplay:   here:  %s\n", line.c_str());
    for (const auto &line : their_lines)
      if (!mine_set.count(line))
        std::fprintf(stderr, "netplay:   there: %s\n", line.c_str());
    *exit_code = netplay_exit::kMismatch;
    return false;
  }
  std::fprintf(stderr, "netplay: handshake ok, %s, input delay %d fields, RAM check every %d fields\n",
               m_options.host ? "host (ports 1, 3, 4)" : "joined (port 2)", m_options.delay,
               m_options.hash_interval);
  *exit_code = 0;
  return true;
}

bool Netplay::ExchangeCard(int *exit_code) {
  // The host's card goes to the joiner before the descriptions, so their card lines
  // (built from the files each side will play with) can be compared.
  if (m_options.host) {
    card_sync::Card card;
    if (m_card.collect && !m_card.collect(&card)) {
      *exit_code = netplay_exit::kMismatch;
      return false;
    }
    std::size_t bytes = 0;
    for (const card_sync::File &file : card.files) {
      if (!Send(kCardFile, card_sync::EncodeFile(file)))
        return false;
      bytes += file.data.size();
    }
    if (!Send(kCardDone, card_sync::EncodeDone(card)))
      return false;
    std::fprintf(stderr, "netplay: sent the memory card to the other player (%s%zu files, %zu bytes)\n",
                 card.present ? "" : "no card, ", card.files.size(), bytes);
    return true;
  }
  card_sync::Card card;
  std::size_t bytes = 0;
  for (;;) {
    Type type;
    std::vector<std::uint8_t> payload;
    if (!Receive(&type, &payload)) {
      std::fprintf(stderr, "netplay: the connection was lost during the save sync\n");
      return false;
    }
    std::string error;
    if (type == kCardFile) {
      card_sync::File file;
      if (!card_sync::DecodeFile(payload, &file, &error)) {
        std::fprintf(stderr, "netplay: save sync: %s\n", error.c_str());
        *exit_code = netplay_exit::kMismatch;
        return false;
      }
      bytes += file.data.size();
      card.files.push_back(std::move(file));
      continue;
    }
    if (type != kCardDone) {
      std::fprintf(stderr, "netplay: no save sync from the host (is the other side the same version?)\n");
      *exit_code = netplay_exit::kMismatch;
      return false;
    }
    std::uint32_t count = 0;
    std::uint64_t hash = 0;
    if (!card_sync::DecodeDone(payload, &card, &count, &hash, &error) || count != card.files.size() ||
        hash != card_sync::Hash(card)) {
      std::fprintf(stderr, "netplay: save sync: %s\n",
                   error.empty() ? "the memory card didn't arrive intact" : error.c_str());
      *exit_code = netplay_exit::kMismatch;
      return false;
    }
    break;
  }
  std::fprintf(stderr, "netplay: received the host's memory card (%s%zu files, %zu bytes)\n",
               card.present ? "" : "no card, ", card.files.size(), bytes);
  if (m_card.apply && !m_card.apply(card)) {
    *exit_code = netplay_exit::kMismatch;
    return false;
  }
  return true;
}

bool Netplay::Send(Type type, const std::vector<std::uint8_t> &payload) {
  std::vector<std::uint8_t> message;
  message.reserve(payload.size() + 5);
  message.push_back(type);
  const auto length = static_cast<std::uint32_t>(payload.size());
  for (int i = 0; i < 4; ++i)
    message.push_back(static_cast<std::uint8_t>(length >> (8 * i)));
  message.insert(message.end(), payload.begin(), payload.end());
  std::size_t sent = 0;
  while (sent < message.size()) {
    const int n = send(static_cast<decltype(socket(0, 0, 0))>(m_socket),
                       reinterpret_cast<const char *>(message.data() + sent),
                       static_cast<int>(message.size() - sent), 0);
    if (n <= 0) {
      std::fprintf(stderr, "netplay: the connection was lost (send)\n");
      Fail(netplay_exit::kConnection);
      return false;
    }
    sent += static_cast<std::size_t>(n);
  }
  return true;
}

bool Netplay::Receive(Type *type, std::vector<std::uint8_t> *payload) {
  const auto read_all = [this](std::uint8_t *to, std::size_t size) {
    std::size_t got = 0;
    while (got < size) {
      const int n = recv(static_cast<decltype(socket(0, 0, 0))>(m_socket),
                         reinterpret_cast<char *>(to + got), static_cast<int>(size - got), 0);
      if (n <= 0)
        return false;
      got += static_cast<std::size_t>(n);
    }
    return true;
  };
  std::uint8_t head[5];
  if (!read_all(head, sizeof(head)))
    return false;
  const std::uint32_t length = head[1] | head[2] << 8 | head[3] << 16 | std::uint32_t{head[4]} << 24;
  if (length > kMaxMessage)
    return false;
  payload->resize(length);
  if (length && !read_all(payload->data(), length))
    return false;
  *type = static_cast<Type>(head[0]);
  return true;
}

bool Netplay::OwnsPort(std::uint32_t port) const {
  return m_options.host ? port != 1 : port == 1;
}

GCPadStatus Netplay::Pad(std::uint32_t port, std::uint64_t field) const {
  if (port >= 4 || field <= static_cast<std::uint64_t>(m_options.delay))
    return Neutral(port);
  const auto &table = OwnsPort(port) ? m_local : m_peer;
  const auto found = table.find(field);
  return found == table.end() ? Neutral(port) : found->second[port];
}

bool Netplay::Handle(Type type, const std::vector<std::uint8_t> &payload) {
  if (type == kInput && payload.size() == 8 + 4 * kPadBytes) {
    const std::uint64_t field = Get64(payload.data());
    auto &pads = m_peer[field];
    for (std::uint32_t port = 0; port < 4; ++port)
      pads[port] = GetPad(payload.data() + 8 + port * kPadBytes);
    return true;
  }
  if (type == kHash && payload.size() == 16) {
    m_peer_hashes[Get64(payload.data())] = Get64(payload.data() + 8);
    return CheckHashes();
  }
  if (type == kDesyncFound && payload.size() == 8) {
    std::fprintf(stderr, "netplay: desync at field %llu (found by the other player)\n",
                 static_cast<unsigned long long>(Get64(payload.data())));
    Fail(netplay_exit::kDesync);
    return false;
  }
  if (type == kEnd && payload.size() == 16) {
    m_peer_ended = true;
    m_peer_end_field = Get64(payload.data());
    m_peer_end_hash = Get64(payload.data() + 8);
    return true;
  }
  std::fprintf(stderr, "netplay: unknown message %u (%zu bytes)\n", type, payload.size());
  Fail(netplay_exit::kConnection);
  return false;
}

bool Netplay::CheckHashes() {
  for (auto own = m_own_hashes.begin(); own != m_own_hashes.end();) {
    const auto peer = m_peer_hashes.find(own->first);
    if (peer == m_peer_hashes.end()) {
      ++own;
      continue;
    }
    if (peer->second != own->second) {
      std::fprintf(stderr, "netplay: desync at field %llu (RAM hash here %016llX, there %016llX)\n",
                   static_cast<unsigned long long>(own->first),
                   static_cast<unsigned long long>(own->second),
                   static_cast<unsigned long long>(peer->second));
      Desync(own->first);
      return false;
    }
    ++m_checks;
    m_peer_hashes.erase(peer);
    own = m_own_hashes.erase(own);
  }
  return true;
}

void Netplay::Desync(std::uint64_t field) {
  if (m_exit)
    return;
  Fail(netplay_exit::kDesync);
  std::vector<std::uint8_t> payload;
  Put64(&payload, field);
  Send(kDesyncFound, payload);
}

bool Netplay::OnField(std::uint64_t field, const std::array<GCPadStatus, 4> &local, Core &core) {
  if (m_exit)
    return false;
  // This side's ports for field + delay.
  const std::uint64_t target = field + static_cast<std::uint64_t>(m_options.delay);
  auto &mine = m_local[target];
  std::vector<std::uint8_t> payload;
  Put64(&payload, target);
  for (std::uint32_t port = 0; port < 4; ++port) {
    mine[port] = OwnsPort(port) ? local[LocalPortFor(port)] : Neutral(port);
    if (!m_options.host && port == 1)
      mine[port].isConnected = true;  // the joining player's own controller
    PutPad(&payload, mine[port]);
  }
  if (!Send(kInput, payload))
    return false;
  if (m_options.hash_interval > 0 && field % static_cast<std::uint64_t>(m_options.hash_interval) == 0) {
    const std::uint64_t hash = HashRam(core.Ram(), std::min<std::size_t>(core.RamSize(), kMem1));
    m_own_hashes[field] = hash;
    payload.clear();
    Put64(&payload, field);
    Put64(&payload, hash);
    if (!Send(kHash, payload) || !CheckHashes())
      return false;
  }
  // Wait for the other side's ports for this field.
  while (field > static_cast<std::uint64_t>(m_options.delay) && !m_peer.count(field)) {
    Type type;
    std::vector<std::uint8_t> message;
    if (!Receive(&type, &message)) {
      std::fprintf(stderr, "netplay: the other player left or stopped answering at field %llu\n",
                   static_cast<unsigned long long>(field));
      Fail(netplay_exit::kConnection);
      return false;
    }
    if (!Handle(type, message))
      return false;
    if (m_peer_ended) {
      std::fprintf(stderr, "netplay: the other player stopped at field %llu (here: field %llu)\n",
                   static_cast<unsigned long long>(m_peer_end_field),
                   static_cast<unsigned long long>(field));
      Fail(netplay_exit::kConnection);
      return false;
    }
  }
  // Fields already played are no longer needed.
  m_local.erase(m_local.begin(), m_local.lower_bound(field));
  m_peer.erase(m_peer.begin(), m_peer.lower_bound(field));
  return true;
}

int Netplay::Finish(std::uint64_t field, Core &core, int run_result) {
  if (m_exit)
    return m_exit;
  const std::uint64_t hash = HashRam(core.Ram(), std::min<std::size_t>(core.RamSize(), kMem1));
  std::vector<std::uint8_t> payload;
  Put64(&payload, field);
  Put64(&payload, hash);
  if (!Send(kEnd, payload))
    return m_exit;
  while (!m_peer_ended) {
    Type type;
    std::vector<std::uint8_t> message;
    if (!Receive(&type, &message)) {
      std::fprintf(stderr, "netplay: the other player left before the end\n");
      return netplay_exit::kConnection;
    }
    if (!Handle(type, message))
      return m_exit;
  }
  if (m_exit)
    return m_exit;
  if (m_peer_end_field != field || m_peer_end_hash != hash) {
    std::fprintf(stderr,
                 "netplay: desync at field %llu (end: here field %llu hash %016llX, there field "
                 "%llu hash %016llX)\n",
                 static_cast<unsigned long long>(std::min(field, m_peer_end_field)),
                 static_cast<unsigned long long>(field), static_cast<unsigned long long>(hash),
                 static_cast<unsigned long long>(m_peer_end_field),
                 static_cast<unsigned long long>(m_peer_end_hash));
    Desync(std::min(field, m_peer_end_field));
    return netplay_exit::kDesync;
  }
  std::fprintf(stderr, "netplay: in sync to the end, field %llu, %llu RAM checks, final hash %016llX\n",
               static_cast<unsigned long long>(field), static_cast<unsigned long long>(m_checks),
               static_cast<unsigned long long>(hash));
  return run_result;
}

} // namespace gp7
