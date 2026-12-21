#include "local_addresses.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace gp7 {
namespace {

std::string Dotted(std::uint32_t a) {
  return std::to_string((a >> 24) & 255) + "." + std::to_string((a >> 16) & 255) + "." +
         std::to_string((a >> 8) & 255) + "." + std::to_string(a & 255);
}

std::string Lower(std::string_view sv) {
  std::string out(sv);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

bool ContainsAny(std::string_view haystack, std::initializer_list<std::string_view> needles) {
  for (std::string_view n : needles) {
    if (haystack.find(n) != std::string_view::npos)
      return true;
  }
  return false;
}

bool IsUsableIpv4(std::uint32_t a) {
  const std::uint32_t first = (a >> 24) & 0xFFu;
  if (first == 0 || first == 127 || first >= 224)
    return false;
  if ((a >> 16) == 0xA9FEu)  // 169.254.0.0/16 link-local
    return false;
  return true;
}

// Tailscale CGNAT range 100.64.0.0/10 (100.64.0.0 - 100.127.255.255).
bool IsTailscaleIp(std::uint32_t a) {
  return (a & 0xFFC00000u) == 0x64400000u;
}

// RFC 1918 private LAN ranges: 192.168/16, 10/8, 172.16/12.
bool IsPrivateIp(std::uint32_t a) {
  return (a >> 16) == 0xC0A8u || (a >> 24) == 10u || (a >> 20) == 0xAC1u;
}

bool IsVirtualAdapterName(std::string_view name_low, std::string_view desc_low) {
  static constexpr std::initializer_list<std::string_view> kVirtualKeywords = {
      "vethernet",
      "hyper-v",
      "wsl",
      "virtualbox",
      "vbox",
      "vmware",
      "docker",
      "npcap",
      "loopback",
      "teredo",
      "isatap",
      "6to4",
      "bluetooth",
      "wan miniport",
      "kernel debug",
  };
  return ContainsAny(name_low, kVirtualKeywords) || ContainsAny(desc_low, kVirtualKeywords);
}

const char *LabelForKind(AddressKind kind) {
  switch (kind) {
    case AddressKind::Lan: return "LAN";
    case AddressKind::Tailscale: return "Tailscale";
    case AddressKind::Other: return "";
  }
  return "";
}

int RankForKind(AddressKind kind) {
  switch (kind) {
    case AddressKind::Lan: return 0;
    case AddressKind::Tailscale: return 1;
    case AddressKind::Other: return 2;
  }
  return 3;
}

#if defined(_WIN32)
std::string WideToUtf8(const wchar_t *w) {
  if (!w || !*w)
    return {};
  const int needed = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
  if (needed <= 1)
    return {};
  std::string out(static_cast<std::size_t>(needed - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), needed, nullptr, nullptr);
  return out;
}
#endif

struct ParsedIpv4 {
  std::string ip;
  int port = 0;  // 0 if absent
};

bool IsDigitChar(char c) {
  return c >= '0' && c <= '9';
}

bool TryParseOctet(std::string_view text, std::size_t &pos, int &out) {
  if (pos >= text.size() || !IsDigitChar(text[pos]))
    return false;
  int value = 0;
  std::size_t digits = 0;
  while (pos < text.size() && IsDigitChar(text[pos])) {
    value = value * 10 + (text[pos] - '0');
    ++pos;
    ++digits;
    if (digits > 3)
      return false;
  }
  if (value > 255)
    return false;
  out = value;
  return true;
}

// Finds the first valid dotted-quad IPv4 (with optional :port) in `text`.
std::optional<ParsedIpv4> FindFirstIpv4(std::string_view text) {
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (!IsDigitChar(text[i]))
      continue;
    if (i > 0 && (IsDigitChar(text[i - 1]) || text[i - 1] == '.'))
      continue;

    std::size_t pos = i;
    int a = 0, b = 0, c = 0, d = 0;
    if (!TryParseOctet(text, pos, a))
      continue;
    if (pos >= text.size() || text[pos] != '.')
      continue;
    ++pos;
    if (!TryParseOctet(text, pos, b))
      continue;
    if (pos >= text.size() || text[pos] != '.')
      continue;
    ++pos;
    if (!TryParseOctet(text, pos, c))
      continue;
    if (pos >= text.size() || text[pos] != '.')
      continue;
    ++pos;
    if (!TryParseOctet(text, pos, d))
      continue;

    // Reject longer dotted strings like version numbers "1.2.3.4.5" or digits directly after.
    if (pos < text.size() && (IsDigitChar(text[pos]) || text[pos] == '.'))
      continue;

    const std::uint32_t ipv4 = (static_cast<std::uint32_t>(a) << 24) |
                               (static_cast<std::uint32_t>(b) << 16) |
                               (static_cast<std::uint32_t>(c) << 8) |
                               static_cast<std::uint32_t>(d);
    if (!IsUsableIpv4(ipv4))
      continue;

    ParsedIpv4 result;
    result.ip = std::to_string(a) + "." + std::to_string(b) + "." + std::to_string(c) + "." +
                std::to_string(d);

    if (pos < text.size() && text[pos] == ':') {
      std::size_t ppos = pos + 1;
      int port = 0;
      std::size_t pdigits = 0;
      while (ppos < text.size() && IsDigitChar(text[ppos])) {
        port = port * 10 + (text[ppos] - '0');
        ++ppos;
        ++pdigits;
        if (pdigits > 5)
          break;
      }
      if (pdigits > 0 && pdigits <= 5 && port >= 1 && port <= 65535 &&
          (ppos >= text.size() || !IsDigitChar(text[ppos]))) {
        result.port = port;
      }
    }
    return result;
  }
  return std::nullopt;
}

std::string FormatParsed(const ParsedIpv4 &parsed, int fallback_port) {
  if (parsed.port > 0)
    return parsed.ip + ":" + std::to_string(parsed.port);
  if (fallback_port > 0 && fallback_port <= 65535)
    return parsed.ip + ":" + std::to_string(fallback_port);
  return parsed.ip;
}

}  // namespace

std::optional<AddressKind> ClassifyAdapterAddress(const AdapterSample &sample) {
  if (!sample.is_up || sample.is_loopback)
    return std::nullopt;
  if (!IsUsableIpv4(sample.ipv4))
    return std::nullopt;

  const std::string name_low = Lower(sample.friendly_name);
  const std::string desc_low = Lower(sample.description);

  // Check Tailscale before tunnel/virtual checks because Tailscale uses a Wintun tunnel adapter.
  if (IsTailscaleIp(sample.ipv4) || name_low.find("tailscale") != std::string::npos ||
      desc_low.find("tailscale") != std::string::npos) {
    return AddressKind::Tailscale;
  }

  if (sample.is_tunnel || IsVirtualAdapterName(name_low, desc_low))
    return std::nullopt;

  if (IsPrivateIp(sample.ipv4))
    return AddressKind::Lan;

  return AddressKind::Other;
}

std::vector<LocalAddress> FilterAndSortAddresses(const std::vector<AdapterSample> &samples,
                                                 std::size_t limit) {
  struct Entry {
    std::uint32_t ipv4 = 0;
    AddressKind kind = AddressKind::Other;
  };
  std::vector<Entry> entries;
  for (const AdapterSample &s : samples) {
    const std::optional<AddressKind> kind = ClassifyAdapterAddress(s);
    if (!kind.has_value())
      continue;
    entries.push_back({s.ipv4, *kind});
  }

  std::stable_sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
    return RankForKind(a.kind) < RankForKind(b.kind);
  });

  std::vector<LocalAddress> out;
  for (const Entry &e : entries) {
    if (out.size() >= limit)
      break;
    const std::string ip = Dotted(e.ipv4);
    const bool dup = std::any_of(out.begin(), out.end(),
                                 [&](const LocalAddress &existing) { return existing.ip == ip; });
    if (dup)
      continue;
    out.push_back({ip, e.kind, LabelForKind(e.kind)});
  }
  return out;
}

std::vector<LocalAddress> LocalAddresses(std::size_t limit) {
  std::vector<AdapterSample> samples;
#if defined(_WIN32)
  ULONG size = 15000;
  const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
  std::vector<std::uint8_t> buffer;
  ULONG ret = ERROR_BUFFER_OVERFLOW;
  for (int attempt = 0; attempt < 3 && ret == ERROR_BUFFER_OVERFLOW; ++attempt) {
    buffer.resize(size ? size : 1);
    auto *adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buffer.data());
    ret = GetAdaptersAddresses(AF_INET, flags, nullptr, adapters, &size);
  }
  if (ret == NO_ERROR) {
    auto *adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buffer.data());
    for (auto *a = adapters; a; a = a->Next) {
      const std::string friendly = WideToUtf8(a->FriendlyName);
      const std::string desc = WideToUtf8(a->Description);
      const bool is_up = (a->OperStatus == IfOperStatusUp);
      const bool is_loopback = (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK);
      const bool is_tunnel = (a->IfType == IF_TYPE_TUNNEL);
      for (auto *u = a->FirstUnicastAddress; u; u = u->Next) {
        if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET)
          continue;
        const auto *in = reinterpret_cast<const sockaddr_in *>(u->Address.lpSockaddr);
        AdapterSample sample;
        sample.ipv4 = ntohl(in->sin_addr.s_addr);
        sample.friendly_name = friendly;
        sample.description = desc;
        sample.is_up = is_up;
        sample.is_loopback = is_loopback;
        sample.is_tunnel = is_tunnel;
        samples.push_back(std::move(sample));
      }
    }
  }
#else
  ifaddrs *list = nullptr;
  if (getifaddrs(&list) == 0) {
    for (ifaddrs *i = list; i; i = i->ifa_next) {
      if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET)
        continue;
      AdapterSample sample;
      sample.ipv4 = ntohl(reinterpret_cast<const sockaddr_in *>(i->ifa_addr)->sin_addr.s_addr);
      sample.friendly_name = i->ifa_name ? i->ifa_name : "";
      sample.is_up = (i->ifa_flags & IFF_UP) != 0;
      sample.is_loopback = (i->ifa_flags & IFF_LOOPBACK) != 0;
      samples.push_back(std::move(sample));
    }
    freeifaddrs(list);
  }
#endif
  return FilterAndSortAddresses(samples, limit);
}

std::vector<std::string> LocalIpv4Addresses(std::size_t limit) {
  std::vector<std::string> out;
  for (const LocalAddress &addr : LocalAddresses(limit))
    out.push_back(addr.ip);
  return out;
}

std::string FormatNetplayInvite(const std::vector<LocalAddress> &addrs, int port,
                                std::string_view version) {
  const std::string port_str = std::to_string(port > 0 && port <= 65535 ? port : 2626);
  std::string out = "Mario Party 7 Recompiled netplay invite\n";
  for (const LocalAddress &addr : addrs) {
    if (addr.kind == AddressKind::Lan)
      out += "Address: " + addr.ip + ":" + port_str + "   (LAN)\n";
    else if (addr.kind == AddressKind::Tailscale)
      out += "Tailscale: " + addr.ip + ":" + port_str + "\n";
    else
      out += "Address: " + addr.ip + ":" + port_str + "\n";
  }
  out += "Internet: <your public IP>:" + port_str + " (needs port forwarding; see the setup guide)\n";
  if (!version.empty())
    out += "Version: " + std::string(version) + "\n";
  out += "Paste this whole message into Join a party, or type the address.";
  return out;
}

std::optional<std::string> ExtractInviteAddress(std::string_view text, bool prefer_tailscale,
                                                int fallback_port) {
  if (prefer_tailscale) {
    std::size_t line_start = 0;
    while (line_start < text.size()) {
      const std::size_t nl = text.find('\n', line_start);
      const std::string_view line =
          (nl == std::string_view::npos) ? text.substr(line_start) : text.substr(line_start, nl - line_start);
      const std::string low = Lower(line);
      const std::size_t tag = low.find("tailscale");
      if (tag != std::string::npos) {
        if (const auto parsed = FindFirstIpv4(line.substr(tag)))
          return FormatParsed(*parsed, fallback_port);
      }
      if (nl == std::string_view::npos)
        break;
      line_start = nl + 1;
    }
  }

  if (const auto parsed = FindFirstIpv4(text))
    return FormatParsed(*parsed, fallback_port);
  return std::nullopt;
}

}  // namespace gp7
