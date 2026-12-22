// Invite codes: everything needed to join a host directly, as text a player can paste (or a QR code shows) - no
// server involved. Carries the host's key fingerprint (so the connection is pinned: nobody else can answer), its
// port and its reachable addresses (NetAddress::Local, plus a public one if UPnP / a rendezvous learned it).
//
//   std::string code = EncodeInvite({fingerprint, port, addresses});   // "MCR1-8F3Q-...-7KZ2"
//   Invite in; if (DecodeInvite(text, in)) for (auto& target : in.Targets()) transport.Connect(target, desc);
//
// Text: "MCR1-" + Crockford base32 of [fingerprint 16 | port 2 | count 1 | per address: 4 (IPv4) or 6 (IPv6) tag +
// 4 or 16 bytes | FNV-1a 16-bit checksum], in groups of 4. Decoding ignores case, dashes and spaces, and reads O as 0
// and I / L as 1; a typo fails the checksum (1 in 65536 slips through).
#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include "macro/net/Datagram.hpp"

namespace macro::net {

struct Invite {
    std::array<std::uint8_t, 16> fingerprint{}; ///< the host's key fingerprint ("mcr:<32 hex>")
    std::uint16_t port = 0;
    std::vector<NetAddress> addresses;          ///< (ports ignored: `port` applies to all)
    std::string Identity() const;               ///< "mcr:<32 hex>"
    std::vector<std::string> Targets() const;   ///< "addr:port#mcr:..." for INetTransport::Connect, one per address
};

std::string EncodeInvite(const Invite& invite);
bool DecodeInvite(std::string_view text, Invite& out);
/// "mcr:<32 hex>" -> fingerprint bytes (false if malformed).
bool ParseIdentity(std::string_view identity, std::array<std::uint8_t, 16>& out);

} // namespace macro::net
