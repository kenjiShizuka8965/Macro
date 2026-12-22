// LAN discovery: hosts on the local network announce themselves (UDP broadcast, once a second) and players see a list
// of games to join without typing anything - the classic "LAN games" list. Announcements carry the host's key
// fingerprint, so the address a player dials is pinned to that host.
//
//   LanDiscovery lan;                      // binds UDP 47790 (shared: several games on one machine can listen)
//   host:   lan.Announce({identity, port, "Ada's race"});
//   player: each frame lan.Update(nowMs); for (auto& h : lan.Hosts()) show h.name; transport.Connect(h.Target(), desc);
//
// Packet: "MCRL" | u8 version 1 | 16 fingerprint | u16 port | u8 name length | name. IPv4 broadcast (every LAN has
// it); hosts not heard from for 5 s drop off the list.
#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>
#include "macro/net/Datagram.hpp"

namespace macro::net {

struct LanHost {
    std::array<std::uint8_t, 16> fingerprint{};
    std::string name;
    NetAddress address;   ///< where the announcement came from, with the announced port
    double lastSeenMs = 0;
    std::string Target() const; ///< "ip:port#mcr:..." for INetTransport::Connect
};

class LanDiscovery {
public:
    struct Announcement { std::string identity; std::uint16_t port = 0; std::string name; };
    explicit LanDiscovery(std::uint16_t port = 47790, std::string broadcastAddress = "255.255.255.255");
    ~LanDiscovery();
    LanDiscovery(const LanDiscovery&) = delete;
    LanDiscovery& operator=(const LanDiscovery&) = delete;
    bool Ok() const;                      ///< the socket is open
    void Announce(const Announcement& a); ///< start (or change) announcing; empty identity stops
    void Update(double nowMs);            ///< sends our announcement each second, reads others', expires old ones
    const std::vector<LanHost>& Hosts() const { return m_hosts; }

private:
    struct Impl;
    Impl* m_impl;
    std::vector<LanHost> m_hosts;
};

} // namespace macro::net
