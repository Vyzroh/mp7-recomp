// This PC's own useful IPv4 addresses and netplay invite helpers for the settings
// window's Multiplayer tab.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gp7 {

enum class AddressKind {
  Lan,
  Tailscale,
  Other,
};

struct LocalAddress {
  std::string ip;
  AddressKind kind = AddressKind::Other;
  std::string label;  // "LAN", "Tailscale", or ""
};

struct AdapterSample {
  std::uint32_t ipv4 = 0;  // host byte order
  std::string friendly_name;
  std::string description;
  bool is_loopback = false;
  bool is_tunnel = false;
  bool is_up = true;
};

// Classifies a single adapter/IPv4 sample. Returns std::nullopt if it should be hidden
// (down, loopback, link-local 169.254/16, virtual hypervisor/WSL/Docker/VMware/VirtualBox
// adapters, or non-Tailscale tunnels).
std::optional<AddressKind> ClassifyAdapterAddress(const AdapterSample &sample);

// Returns a sorted, deduplicated list of useful addresses from raw adapter samples:
// LAN first, then Tailscale, then other public-looking addresses, at most `limit`.
std::vector<LocalAddress> FilterAndSortAddresses(const std::vector<AdapterSample> &samples,
                                                 std::size_t limit = 3);

// Queries the OS for live network adapters and returns useful IPv4 addresses.
std::vector<LocalAddress> LocalAddresses(std::size_t limit = 3);

// Convenience wrapper returning just the IP strings.
std::vector<std::string> LocalIpv4Addresses(std::size_t limit = 3);

// Formats the Discord/chat-ready netplay invite text copied by "Copy invite".
// Includes only address lines that exist in `addrs`. Makes no network calls.
std::string FormatNetplayInvite(const std::vector<LocalAddress> &addrs, int port,
                                std::string_view version);

// Extracts an address (as "ip:port" when a port is present, or when `fallback_port > 0`,
// otherwise bare "ip") from a pasted netplay invite, bare IP, or ip:port string.
// Prefers a Tailscale line when `prefer_tailscale` is true.
// Returns std::nullopt if no valid IPv4 address is found (leaving the caller's field unchanged).
std::optional<std::string> ExtractInviteAddress(std::string_view text, bool prefer_tailscale,
                                                int fallback_port = 0);

}  // namespace gp7
