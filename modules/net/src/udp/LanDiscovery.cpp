#include "macro/net/LanDiscovery.hpp"
#include <algorithm>
#include <cstring>
#include "macro/net/Invite.hpp"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
using LanSocket = SOCKET;
static constexpr LanSocket kNone = INVALID_SOCKET;
static void CloseLan(LanSocket s) { closesocket(s); }
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using LanSocket = int;
static constexpr LanSocket kNone = -1;
static void CloseLan(LanSocket s) { close(s); }
#endif

namespace macro::net {

std::string LanHost::Target() const {
    Invite i;
    i.fingerprint = fingerprint;
    NetAddress a = address;
    return a.ToString() + "#" + i.Identity();
}

struct LanDiscovery::Impl {
    LanSocket socket = kNone;
    std::uint16_t port = 0;
    sockaddr_in broadcast{};
    std::vector<std::byte> packet; ///< our announcement (empty: silent)
    double nextAnnounce = 0;
};

LanDiscovery::LanDiscovery(std::uint16_t port, std::string broadcastAddress) : m_impl(new Impl) {
#if defined(_WIN32)
    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
#endif
    m_impl->port = port;
    m_impl->broadcast.sin_family = AF_INET, m_impl->broadcast.sin_port = htons(port);
    inet_pton(AF_INET, broadcastAddress.c_str(), &m_impl->broadcast.sin_addr);
    LanSocket s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == kNone) { return; }
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&on), sizeof on); // (several listeners per machine)
#if defined(SO_REUSEPORT) && !defined(_WIN32)
    setsockopt(s, SOL_SOCKET, SO_REUSEPORT, &on, sizeof on);
#endif
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof on);
    sockaddr_in any{};
    any.sin_family = AF_INET, any.sin_port = htons(port), any.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, reinterpret_cast<sockaddr*>(&any), sizeof any) != 0) { CloseLan(s); return; }
#if defined(_WIN32)
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif
    m_impl->socket = s;
}

LanDiscovery::~LanDiscovery() {
    if (m_impl->socket != kNone) { CloseLan(m_impl->socket); }
#if defined(_WIN32)
    WSACleanup();
#endif
    delete m_impl;
}

bool LanDiscovery::Ok() const { return m_impl->socket != kNone; }

void LanDiscovery::Announce(const Announcement& a) {
    m_impl->packet.clear();
    std::array<std::uint8_t, 16> fp{};
    if (a.identity.empty() || !ParseIdentity(a.identity, fp)) { return; }
    const char magic[5] = {'M', 'C', 'R', 'L', 1};
    for (char c : magic) { m_impl->packet.push_back(std::byte(c)); }
    for (std::uint8_t b : fp) { m_impl->packet.push_back(std::byte(b)); }
    m_impl->packet.push_back(std::byte(a.port)), m_impl->packet.push_back(std::byte(a.port >> 8));
    const std::size_t n = std::min<std::size_t>(a.name.size(), 64);
    m_impl->packet.push_back(std::byte(n));
    for (std::size_t i = 0; i < n; ++i) { m_impl->packet.push_back(std::byte(a.name[i])); }
    m_impl->nextAnnounce = 0; // (at once)
}

void LanDiscovery::Update(double nowMs) {
    if (m_impl->socket == kNone) { return; }
    if (!m_impl->packet.empty() && nowMs >= m_impl->nextAnnounce) {
        sendto(m_impl->socket, reinterpret_cast<const char*>(m_impl->packet.data()), int(m_impl->packet.size()), 0, reinterpret_cast<sockaddr*>(&m_impl->broadcast), sizeof m_impl->broadcast);
        m_impl->nextAnnounce = nowMs + 1000;
    }
    for (int i = 0; i < 64; ++i) {
        unsigned char buf[128];
        sockaddr_in from{};
        socklen_t len = sizeof from;
        const auto got = recvfrom(m_impl->socket, reinterpret_cast<char*>(buf), sizeof buf, 0, reinterpret_cast<sockaddr*>(&from), &len);
        if (got <= 0) { break; }
        if (got < 5 + 16 + 2 + 1 || std::memcmp(buf, "MCRL\x01", 5) != 0 || got < 24 + buf[23]) { continue; } // (not ours / malformed)
        LanHost h;
        std::memcpy(h.fingerprint.data(), buf + 5, 16);
        std::uint8_t ip[4];
        std::memcpy(ip, &from.sin_addr, 4);
        h.address = NetAddress::V4(ip[0], ip[1], ip[2], ip[3], std::uint16_t(buf[21] | buf[22] << 8));
        h.name.assign(reinterpret_cast<const char*>(buf + 24), buf[23]);
        h.lastSeenMs = nowMs;
        const auto it = std::find_if(m_hosts.begin(), m_hosts.end(), [&](const LanHost& x) { return x.fingerprint == h.fingerprint && x.address.port == h.address.port; });
        if (it != m_hosts.end()) { *it = h; } else { m_hosts.push_back(h); }
    }
    std::erase_if(m_hosts, [&](const LanHost& h) { return nowMs - h.lastSeenMs > 5000; });
}

} // namespace macro::net
