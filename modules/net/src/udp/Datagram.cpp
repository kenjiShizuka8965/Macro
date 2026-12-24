#if defined(__APPLE__)
#define __APPLE_USE_RFC_3542 1 // (IPV6_RECVPKTINFO / IPV6_PKTINFO)
#endif
#include "macro/net/Datagram.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <iphlpapi.h>
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")
using SocketHandle = SOCKET;
static constexpr SocketHandle kNoSocket = INVALID_SOCKET;
#elif !defined(__wasi__) && !defined(__EMSCRIPTEN__)
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <unistd.h>
#include <cerrno>
#if defined(__linux__)
#include <netinet/udp.h>
#ifndef UDP_SEGMENT
#define UDP_SEGMENT 103
#endif
#ifndef UDP_GRO
#define UDP_GRO 104
#endif
#endif
using SocketHandle = int;
static constexpr SocketHandle kNoSocket = -1;
#define MACRO_HAS_SOCKETS 1
#endif
#if defined(_WIN32)
#define MACRO_HAS_SOCKETS 1
#endif

namespace macro::net {

// ------------------------------------------------------------------------------------------------- addresses
namespace {
constexpr std::uint8_t kMapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
}

bool NetAddress::IsV4() const noexcept { return std::memcmp(ip, kMapped, 12) == 0; }
bool NetAddress::IsAny() const noexcept {
    for (std::uint8_t b : ip) { if (b) { return IsV4() && ip[12] == 0 && ip[13] == 0 && ip[14] == 0 && ip[15] == 0; } }
    return true;
}

NetAddress NetAddress::V4(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d, std::uint16_t port) {
    NetAddress n;
    std::memcpy(n.ip, kMapped, 12);
    n.ip[12] = a, n.ip[13] = b, n.ip[14] = c, n.ip[15] = d, n.port = port;
    return n;
}

NetAddress NetAddress::Loopback(std::uint16_t port) { return V4(127, 0, 0, 1, port); }

std::string NetAddress::ToString() const {
    char buf[64];
    if (IsV4()) {
        std::snprintf(buf, sizeof buf, "%u.%u.%u.%u:%u", ip[12], ip[13], ip[14], ip[15], port);
        return buf;
    }
    std::string s = "[";
    for (int g = 0; g < 8; ++g) { // (no "::" shortening: unambiguous and enough for logs)
        std::snprintf(buf, sizeof buf, "%s%x", g ? ":" : "", unsigned(ip[g * 2] << 8 | ip[g * 2 + 1]));
        s += buf;
    }
    std::snprintf(buf, sizeof buf, "]:%u", port);
    return s + buf;
}

namespace {
bool ParseV4(std::string_view t, std::uint8_t out[4]) {
    int part = 0;
    unsigned v = 0;
    bool digit = false;
    for (char c : t) {
        if (c >= '0' && c <= '9') { v = v * 10 + unsigned(c - '0'), digit = true; if (v > 255) { return false; } }
        else if (c == '.' && digit && part < 3) { out[part++] = std::uint8_t(v), v = 0, digit = false; }
        else { return false; }
    }
    if (!digit || part != 3) { return false; }
    out[3] = std::uint8_t(v);
    return true;
}
bool ParseV6(std::string_view t, std::uint8_t out[16]) { // full / "::"-shortened hex groups (no embedded IPv4)
    std::uint16_t head[8], tail[8];
    int nh = 0, nt = 0;
    bool gap = false;
    std::size_t at = 0;
    if (t.starts_with("::")) { gap = true, at = 2; }
    while (at < t.size()) {
        std::size_t end = t.find(':', at);
        const std::string_view g = t.substr(at, end == std::string_view::npos ? std::string_view::npos : end - at);
        if (g.empty() || g.size() > 4) { return false; }
        unsigned v = 0;
        for (char c : g) {
            const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (d < 0) { return false; }
            v = v * 16 + unsigned(d);
        }
        (gap ? tail[nt++] : head[nh++]) = std::uint16_t(v);
        if (nh + nt > 8) { return false; }
        if (end == std::string_view::npos) { break; }
        at = end + 1;
        if (at < t.size() && t[at] == ':') { if (gap) { return false; } gap = true, ++at; }
    }
    if (!gap && nh != 8) { return false; }
    std::uint16_t all[8] = {};
    for (int i = 0; i < nh; ++i) { all[i] = head[i]; }
    for (int i = 0; i < nt; ++i) { all[8 - nt + i] = tail[i]; }
    for (int i = 0; i < 8; ++i) { out[i * 2] = std::uint8_t(all[i] >> 8), out[i * 2 + 1] = std::uint8_t(all[i]); }
    return true;
}
} // namespace

bool NetAddress::Parse(std::string_view text, NetAddress& out) {
    std::string_view host = text;
    std::uint16_t port = 0;
    if (text.starts_with("[")) {
        const std::size_t close = text.find(']');
        if (close == std::string_view::npos) { return false; }
        host = text.substr(1, close - 1);
        if (close + 1 < text.size()) {
            if (text[close + 1] != ':') { return false; }
            unsigned p = 0;
            for (char c : text.substr(close + 2)) { if (c < '0' || c > '9') { return false; } p = p * 10 + unsigned(c - '0'); if (p > 65535) { return false; } }
            port = std::uint16_t(p);
        }
    } else if (const std::size_t colon = text.rfind(':'); colon != std::string_view::npos && text.find(':') == colon) { // v4:port
        host = text.substr(0, colon);
        unsigned p = 0;
        for (char c : text.substr(colon + 1)) { if (c < '0' || c > '9') { return false; } p = p * 10 + unsigned(c - '0'); if (p > 65535) { return false; } }
        port = std::uint16_t(p);
    }
    NetAddress a;
    std::uint8_t v4[4];
    if (ParseV4(host, v4)) { a = V4(v4[0], v4[1], v4[2], v4[3], port); }
    else if (ParseV6(host, a.ip)) { a.port = port; }
    else { return false; }
    out = a;
    return true;
}

bool NetAddress::IsPrivate() const noexcept {
    if (IsV4()) {
        const std::uint8_t a = ip[12], b = ip[13];
        return a == 10 || (a == 172 && (b & 0xf0) == 16) || (a == 192 && b == 168) || (a == 100 && (b & 0xc0) == 64);
    }
    return (ip[0] & 0xfe) == 0xfc;
}
bool NetAddress::IsGlobalV6() const noexcept { return !IsV4() && (ip[0] & 0xe0) == 0x20; }

namespace {
// Interfaces nobody else can reach us through: containers, VM host bridges, virtual ethernet pairs. (VPNs such as
// Tailscale / WireGuard are kept: other machines on the VPN can.) CI saw a Docker bridge address advertised and dialled.
bool VirtualInterface(std::string_view name) {
    for (std::string_view p : {"docker", "br-", "veth", "virbr", "vmnet", "vboxnet", "lxc", "lxd", "cni", "podman", "bridge", "vEthernet", "VirtualBox", "VMware", "Hyper-V"}) {
        if (name.substr(0, p.size()) == p) { return true; }
    }
    return false;
}
}

std::vector<NetAddress> NetAddress::Local() {
    std::vector<NetAddress> out;
    auto keep = [&](const NetAddress& a) {
        if (a.IsV4()) { if (a.ip[12] == 127 || (a.ip[12] == 169 && a.ip[13] == 254) || a.IsAny()) { return; } }
        else if (!(a.IsGlobalV6() || a.IsPrivate())) { return; } // (::1, fe80:: link-local, multicast...)
        if (std::find(out.begin(), out.end(), a) == out.end()) { out.push_back(a); }
    };
#if defined(_WIN32)
    ULONG size = 32 * 1024;
    std::vector<std::byte> buf(size);
    if (GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr,
                             reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()), &size) == ERROR_BUFFER_OVERFLOW) {
        buf.resize(size);
        if (GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr,
                                 reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()), &size) != NO_ERROR) { return out; }
    }
    for (auto* ad = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()); ad; ad = ad->Next) {
        if (ad->OperStatus != IfOperStatusUp) { continue; }
        if (ad->FriendlyName) { // (wide string: the ASCII prefix is enough to recognise virtual adapters)
            std::string name;
            for (const wchar_t* w = ad->FriendlyName; *w && name.size() < 32; ++w) { name += char(*w < 128 ? *w : '?'); }
            if (VirtualInterface(name)) { continue; }
        }
        for (auto* u = ad->FirstUnicastAddress; u; u = u->Next) {
            NetAddress a;
            const sockaddr* sa = u->Address.lpSockaddr;
            if (sa->sa_family == AF_INET) { std::memcpy(a.ip, kMapped, 12), std::memcpy(a.ip + 12, &reinterpret_cast<const sockaddr_in*>(sa)->sin_addr, 4); }
            else if (sa->sa_family == AF_INET6) { std::memcpy(a.ip, &reinterpret_cast<const sockaddr_in6*>(sa)->sin6_addr, 16); }
            else { continue; }
            keep(a);
        }
    }
#elif defined(MACRO_HAS_SOCKETS)
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0) { return out; }
    for (ifaddrs* i = list; i; i = i->ifa_next) {
        if (!i->ifa_addr || !(i->ifa_flags & IFF_UP) || (i->ifa_name && VirtualInterface(i->ifa_name))) { continue; }
        NetAddress a;
        if (i->ifa_addr->sa_family == AF_INET) { std::memcpy(a.ip, kMapped, 12), std::memcpy(a.ip + 12, &reinterpret_cast<const sockaddr_in*>(i->ifa_addr)->sin_addr, 4); }
        else if (i->ifa_addr->sa_family == AF_INET6) { std::memcpy(a.ip, &reinterpret_cast<const sockaddr_in6*>(i->ifa_addr)->sin6_addr, 16); }
        else { continue; }
        keep(a);
    }
    freeifaddrs(list);
#endif
    return out;
}

std::size_t NetAddressHash::operator()(const NetAddress& a) const noexcept {
    std::uint64_t h = 1469598103934665603ull;
    for (std::uint8_t b : a.ip) { h = (h ^ b) * 1099511628211ull; }
    return std::size_t((h ^ a.port) * 1099511628211ull);
}

std::vector<NetAddress> NetAddress::Resolve(std::string_view host, std::uint16_t port) {
    std::vector<NetAddress> out;
    NetAddress a;
    if (Parse(host, a)) { a.port = port; out.push_back(a); return out; }
#if defined(MACRO_HAS_SOCKETS)
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC, hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = nullptr;
    const std::string h(host);
    if (getaddrinfo(h.c_str(), nullptr, &hints, &res) != 0) { return out; }
    for (addrinfo* r = res; r; r = r->ai_next) {
        NetAddress n;
        if (r->ai_family == AF_INET) {
            const auto* s = reinterpret_cast<const sockaddr_in*>(r->ai_addr);
            std::memcpy(n.ip, kMapped, 12), std::memcpy(n.ip + 12, &s->sin_addr, 4);
        } else if (r->ai_family == AF_INET6) {
            std::memcpy(n.ip, &reinterpret_cast<const sockaddr_in6*>(r->ai_addr)->sin6_addr, 16);
        } else { continue; }
        n.port = port;
        if (std::find(out.begin(), out.end(), n) == out.end()) { out.push_back(n); }
    }
    freeaddrinfo(res);
#endif
    return out;
}

// ------------------------------------------------------------------------------------------------- simulated
struct SimulatedNetwork::Port {
    SimulatedNetwork* net;
    std::uint16_t port = 0;
    std::vector<Packet> inbox;                 // a min-heap on (at, order)
    std::vector<std::vector<std::byte>> held; // the last Receive's bytes
};

bool SimulatedNetwork::DirectPossible(NodeLink::Nat a, NodeLink::Nat b) {
    using N = NodeLink::Nat;
    if (a == N::Open || b == N::Open) { return true; }
    return a == N::Cone && b == N::Cone; // (cone + symmetric and symmetric + symmetric need a relay)
}

double SimulatedNetwork::DistanceKm(const NodeLink& a, const NodeLink& b) {
    constexpr double r = 6371, rad = 3.14159265358979323846 / 180;
    const double dLat = (b.latDeg - a.latDeg) * rad, dLon = (b.lonDeg - a.lonDeg) * rad;
    const double h = std::sin(dLat / 2) * std::sin(dLat / 2) + std::cos(a.latDeg * rad) * std::cos(b.latDeg * rad) * std::sin(dLon / 2) * std::sin(dLon / 2);
    return 2 * r * std::asin(std::min(1.0, std::sqrt(h)));
}

void SimulatedNetwork::SetLink(std::uint16_t port, const NodeLink& link) {
    LinkState& s = m_links[port];
    s.link = link, s.set = true;
}

class SimSocket final : public IDatagramSocket {
    static bool Later(const SimulatedNetwork::Packet& a, const SimulatedNetwork::Packet& b) { return a.at != b.at ? a.at > b.at : a.order > b.order; }
public:
    explicit SimSocket(SimulatedNetwork& n) : m_net(n) { m_port.net = &n; }
    ~SimSocket() override { if (m_port.port) { m_net.m_ports.erase(m_port.port); } }
    bool Bind(std::uint16_t port) override {
        if (port == 0) { port = m_net.m_nextPort; while (m_net.m_ports.count(port)) { ++port; } m_net.m_nextPort = std::uint16_t(port + 1); }
        if (m_net.m_ports.count(port)) { return false; }
        m_port.port = port;
        m_net.m_ports[port] = &m_port;
        return true;
    }
    std::uint16_t LocalPort() const override { return m_port.port; }
    void SendTo(const NetAddress& to, std::span<const std::byte> bytes) override {
        auto& c = m_net.conditions;
        const double now = m_net.m_now;
        if (bytes.size() > c.mtu || m_net.Random01() < c.loss) { ++m_net.m_dropped; return; }
        const auto found = m_net.m_ports.find(to.port); // (every simulated host is "127.0.0.1")
        if (found == m_net.m_ports.end()) { ++m_net.m_dropped; return; }
        SimulatedNetwork::Port* dest = found->second;
        auto& from = m_net.m_links[m_port.port];
        auto& into = m_net.m_links[to.port];
        auto& fromStats = m_net.m_stats[m_port.port];
        auto& intoStats = m_net.m_stats[to.port];
        fromStats.sentBytes += bytes.size();
        from.sentTo.insert(to.port);
        double at = now + c.latencyMs + c.jitterMs * m_net.Random01();
        if (from.set || into.set) {
            using Nat = SimulatedNetwork::NodeLink::Nat;
            const auto& a = from.link;
            const auto& b = into.link;
            // NAT: some pairs can never talk directly; a filtering NAT drops senders it has not sent to itself
            if (!SimulatedNetwork::DirectPossible(a.nat, b.nat) || (b.nat != Nat::Open && !into.sentTo.count(m_port.port))) {
                ++intoStats.natDrops, ++m_net.m_dropped;
                return;
            }
            const double bits = double(bytes.size() + 28) * 8; // (+ IP / UDP headers)
            double depart = now;
            if (a.upKbps > 0) { // the sender's uplink: serialised, with a bounded queue
                depart = std::max(now, from.upFreeAt);
                if (depart - now > a.queueMs) { ++fromStats.queueDrops, ++m_net.m_dropped; return; }
                from.upFreeAt = depart + bits / a.upKbps;
                depart = from.upFreeAt;
            }
            if (m_net.Random01() < 1 - (1 - a.loss) * (1 - b.loss)) { ++intoStats.lossDrops, ++m_net.m_dropped; return; }
            double path = SimulatedNetwork::DistanceKm(a, b) * m_net.msPerKm;
            if (c.detour > 0) { // a fixed detour per pair (hash of the two ports): most pairs near 1x, a few far worse
                std::uint64_t h = (std::uint64_t(std::min(m_port.port, to.port)) << 16 | std::max(m_port.port, to.port)) * 0x9E3779B97F4A7C15ull;
                h ^= h >> 29, h *= 0xBF58476D1CE4E5B9ull, h ^= h >> 32;
                const double u = double(h >> 11) * (1.0 / 9007199254740992.0);
                path *= 1 + c.detour * u * u * u;
            }
            at = depart + c.latencyMs + a.accessMs + b.accessMs + path + (a.jitterMs + b.jitterMs + c.jitterMs) * m_net.Random01();
            // (the receiver's downlink is applied in Receive, in arrival order: senders far away arrive later)
        }
        intoStats.receivedBytes += bytes.size();
        const int copies = m_net.Random01() < c.duplicate ? 2 : 1;
        for (int k = 0; k < copies; ++k) {
            dest->inbox.push_back({at, ++m_net.m_order, NetAddress::Loopback(m_port.port), std::vector<std::byte>(bytes.begin(), bytes.end())});
            std::push_heap(dest->inbox.begin(), dest->inbox.end(), Later);
        }
    }
    std::size_t Receive(std::vector<Datagram>& out, std::size_t max) override {
        m_port.held.clear();
        auto& in = m_port.inbox;
        std::size_t n = 0;
        m_port.held.reserve(std::min(max, in.size())); // (held never reallocates under the spans)
        auto& link = m_net.m_links[m_port.port];
        while (!in.empty() && in.front().at <= m_net.m_now && n < max) {
            std::pop_heap(in.begin(), in.end(), Later);
            if (link.set && link.link.downKbps > 0 && !in.back().downlinked) { // reached our last mile: queue behind earlier arrivals
                SimulatedNetwork::Packet& p = in.back();
                const double start = std::max(p.at, link.downFreeAt);
                if (start - p.at > link.link.queueMs) { ++m_net.m_stats[m_port.port].queueDrops, ++m_net.m_dropped, in.pop_back(); continue; }
                link.downFreeAt = start + double(p.bytes.size() + 28) * 8 / link.link.downKbps;
                p.at = link.downFreeAt, p.downlinked = true;
                std::push_heap(in.begin(), in.end(), Later);
                continue;
            }
            m_port.held.push_back(std::move(in.back().bytes));
            const NetAddress from = in.back().from;
            in.pop_back();
            out.push_back({from, m_port.held.back()});
            ++n, ++m_net.m_delivered;
        }
        return n;
    }
    double NowMs() const override { return m_net.m_now; }

private:
    SimulatedNetwork& m_net;
    SimulatedNetwork::Port m_port;
};

SimulatedNetwork::SimulatedNetwork(std::uint64_t seed) : m_random(seed * 0x9E3779B97F4A7C15ull + 1) {}
SimulatedNetwork::~SimulatedNetwork() = default;
std::unique_ptr<IDatagramSocket> SimulatedNetwork::CreateSocket() { return std::make_unique<SimSocket>(*this); }
double SimulatedNetwork::Random01() {
    m_random ^= m_random << 13, m_random ^= m_random >> 7, m_random ^= m_random << 17;
    return double(m_random >> 11) * (1.0 / 9007199254740992.0);
}

// ------------------------------------------------------------------------------------------------- real UDP
#if defined(MACRO_HAS_SOCKETS)
namespace {
class UdpSocket final : public IDatagramSocket {
public:
    UdpSocket() {
#if defined(_WIN32)
        WSADATA w;
        WSAStartup(MAKEWORD(2, 2), &w);
#endif
#if defined(__linux__)
        m_arena.resize(kGroMessages * 65536); // (GRO: one read can hold up to 64 KB of coalesced datagrams)
#else
        m_arena.resize(256 * 2048);
#endif
    }
    ~UdpSocket() override {
        if (m_socket != kNoSocket) {
#if defined(_WIN32)
            closesocket(m_socket);
#else
            close(m_socket);
#endif
        }
#if defined(_WIN32)
        WSACleanup();
#endif
    }
    bool Bind(std::uint16_t port) override {
        m_socket = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP); // dual stack: IPv4 arrives as ::ffff:a.b.c.d
        if (m_socket != kNoSocket) {
            int off = 0;
            setsockopt(m_socket, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&off), sizeof off);
            sockaddr_in6 a{};
            a.sin6_family = AF_INET6, a.sin6_port = htons(port), a.sin6_addr = in6addr_any;
            if (bind(m_socket, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) { Close(); }
        }
        if (m_socket == kNoSocket) { // IPv4-only host
            m_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            if (m_socket == kNoSocket) { return false; }
            m_v4 = true;
            sockaddr_in a{};
            a.sin_family = AF_INET, a.sin_port = htons(port), a.sin_addr.s_addr = htonl(INADDR_ANY);
            if (bind(m_socket, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) { Close(); return false; }
        }
        int buf = 4 << 20; // (bursts from 1024 peers: a big kernel buffer)
        setsockopt(m_socket, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buf), sizeof buf);
        setsockopt(m_socket, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&buf), sizeof buf);
#if defined(_WIN32)
        u_long nb = 1;
        ioctlsocket(m_socket, FIONBIO, &nb);
#else
        fcntl(m_socket, F_SETFL, fcntl(m_socket, F_GETFL, 0) | O_NONBLOCK);
#endif
#if defined(__linux__)
        int on = 1; // receive coalescing (the kernel hands over runs of same-size datagrams from one sender at once)
        setsockopt(m_socket, IPPROTO_UDP, UDP_GRO, &on, sizeof on);
#endif
        // Don't fragment: MTU probes (PeerTransport) must fail when too big, not arrive in IPv4 fragments. Linux's
        // "probe" mode sets DF without the kernel's own path MTU cache refusing our sends.
#if defined(__linux__)
        { int mode = IP_PMTUDISC_PROBE; setsockopt(m_socket, IPPROTO_IP, IP_MTU_DISCOVER, &mode, sizeof mode); }
        if (!m_v4) { int mode = IPV6_PMTUDISC_PROBE; setsockopt(m_socket, IPPROTO_IPV6, IPV6_MTU_DISCOVER, &mode, sizeof mode); }
#elif defined(__APPLE__)
        { int on = 1; setsockopt(m_socket, IPPROTO_IP, IP_DONTFRAG, &on, sizeof on); }
        if (!m_v4) { int on = 1; setsockopt(m_socket, IPPROTO_IPV6, IPV6_DONTFRAG, &on, sizeof on); }
#elif defined(_WIN32)
        { DWORD on = 1; setsockopt(m_socket, IPPROTO_IP, IP_DONTFRAGMENT, reinterpret_cast<const char*>(&on), sizeof on); }
#endif
#if defined(_WIN32)
        if (!m_v4) { // which of our addresses each datagram was sent to (WSARecvMsg + IN6_PKTINFO; replies via WSASendMsg)
            DWORD yes = 1, bytes = 0;
            GUID id = WSAID_WSARECVMSG;
            m_pktinfo = setsockopt(m_socket, IPPROTO_IPV6, IPV6_PKTINFO, reinterpret_cast<const char*>(&yes), sizeof yes) == 0 &&
                        WSAIoctl(m_socket, SIO_GET_EXTENSION_FUNCTION_POINTER, &id, sizeof id, &m_recvMsg, sizeof m_recvMsg, &bytes, nullptr, nullptr) == 0 && m_recvMsg;
        }
#endif
#if !defined(_WIN32)
        if (!m_v4) { // which of our addresses each datagram was sent to (so answers go out from that address)
            int yes = 1;
            m_pktinfo = setsockopt(m_socket, IPPROTO_IPV6, IPV6_RECVPKTINFO, &yes, sizeof yes) == 0;
        }
#endif
        sockaddr_storage local{};
        socklen_t len = sizeof local;
        getsockname(m_socket, reinterpret_cast<sockaddr*>(&local), &len);
        m_port = ntohs(local.ss_family == AF_INET6 ? reinterpret_cast<sockaddr_in6*>(&local)->sin6_port : reinterpret_cast<sockaddr_in*>(&local)->sin_port);
        return true;
    }
    std::uint16_t LocalPort() const override { return m_port; }
    std::intptr_t WaitHandle() const override { return m_socket == kNoSocket ? -1 : std::intptr_t(m_socket); }
#if defined(__linux__)
    void SendBatch(const NetAddress& to, std::span<const std::byte> bytes, std::size_t segment) override { SendBatchFrom(NetAddress{}, to, bytes, segment); }
    void SendBatchFrom(const NetAddress& local, const NetAddress& to, std::span<const std::byte> bytes, std::size_t segment) override {
        if (m_socket == kNoSocket || segment == 0) { return; }
        if (!m_gso || bytes.size() <= segment) {
            for (std::size_t at = 0; at < bytes.size(); at += segment) { SendFrom(local, to, bytes.subspan(at, std::min(segment, bytes.size() - at))); }
            return;
        }
        sockaddr_storage addr{};
        socklen_t addrLen = 0;
        if (!ToSockaddr(to, addr, addrLen)) { return; }
        const std::size_t perCall = std::max<std::size_t>(1, std::min<std::size_t>(64, 65000 / segment)) * segment;
        for (std::size_t at = 0; at < bytes.size(); at += perCall) {
            const std::size_t len = std::min(perCall, bytes.size() - at);
            if (len <= segment) { SendFrom(local, to, bytes.subspan(at, len)); continue; }
            iovec iov{const_cast<std::byte*>(bytes.data() + at), len};
            alignas(cmsghdr) char control[kControlBytes] = {};
            msghdr m{};
            m.msg_name = &addr, m.msg_namelen = addrLen, m.msg_iov = &iov, m.msg_iovlen = 1;
            m.msg_control = control, m.msg_controllen = sizeof control;
            cmsghdr* c = CMSG_FIRSTHDR(&m);
            c->cmsg_level = IPPROTO_UDP, c->cmsg_type = UDP_SEGMENT, c->cmsg_len = CMSG_LEN(sizeof(std::uint16_t));
            const std::uint16_t seg = std::uint16_t(segment);
            std::memcpy(CMSG_DATA(c), &seg, sizeof seg);
            std::size_t used = CMSG_SPACE(sizeof(std::uint16_t));
            if (cmsghdr* pk = CMSG_NXTHDR(&m, c); pk && AddSource(pk, local)) { used += CMSG_SPACE(sizeof(in6_pktinfo)); }
            m.msg_controllen = used;
            if (sendmsg(m_socket, &m, 0) < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                m_gso = false; // (no GSO here: old kernel, or a path that cannot do it) - the plain way from now on
                for (std::size_t k = at; k < bytes.size(); k += segment) { SendFrom(local, to, bytes.subspan(k, std::min(segment, bytes.size() - k))); }
                return;
            }
        }
    }
#endif
#if defined(__linux__)
    void SendMany(std::span<const OutRun> runs) override {
        if (m_socket == kNoSocket) { return; }
        constexpr std::size_t kPerCall = 64;
        struct Slot { sockaddr_storage addr; iovec iov; alignas(cmsghdr) char control[kControlBytes]; };
        static thread_local std::vector<Slot> slots(kPerCall);
        static thread_local std::vector<mmsghdr> msgs(kPerCall);
        std::size_t done = 0;
        while (done < runs.size()) {
            std::size_t n = 0, first = done;
            for (; done < runs.size() && n < kPerCall; ++done) {
                const OutRun& r = runs[done];
                const std::size_t segment = r.segment ? r.segment : r.bytes.size();
                if (r.bytes.empty()) { continue; }
                if (r.bytes.size() > 65000 || (r.bytes.size() > segment && !m_gso)) { break; } // (too big for one GSO send: the slow way below)
                Slot& s = slots[n];
                socklen_t addrLen = 0;
                if (!ToSockaddr(r.to, s.addr, addrLen)) { continue; }
                s.iov = {const_cast<std::byte*>(r.bytes.data()), r.bytes.size()};
                msghdr& m = msgs[n].msg_hdr;
                m = {};
                m.msg_name = &s.addr, m.msg_namelen = addrLen, m.msg_iov = &s.iov, m.msg_iovlen = 1;
                std::memset(s.control, 0, sizeof s.control);
                m.msg_control = s.control, m.msg_controllen = sizeof s.control;
                std::size_t used = 0;
                cmsghdr* c = CMSG_FIRSTHDR(&m);
                if (r.bytes.size() > segment) {
                    c->cmsg_level = IPPROTO_UDP, c->cmsg_type = UDP_SEGMENT, c->cmsg_len = CMSG_LEN(sizeof(std::uint16_t));
                    const std::uint16_t seg = std::uint16_t(segment);
                    std::memcpy(CMSG_DATA(c), &seg, sizeof seg);
                    used += CMSG_SPACE(sizeof(std::uint16_t));
                    c = CMSG_NXTHDR(&m, c);
                }
                if (c && m_pktinfo && UsableSource(r.local) && AddSource(c, r.local)) { used += CMSG_SPACE(sizeof(in6_pktinfo)); }
                m.msg_controllen = used;
                if (used == 0) { m.msg_control = nullptr; }
                ++n;
            }
            if (n > 0) {
                const int sent = sendmmsg(m_socket, msgs.data(), unsigned(n), 0);
                if (sent < int(n)) { // (an error part way: the rest one by one - the plain path knows the fallbacks)
                    std::size_t k = 0;
                    for (std::size_t i = first; i < done; ++i) {
                        if (runs[i].bytes.empty()) { continue; }
                        if (int(k++) < std::max(sent, 0)) { continue; }
                        SendBatchFrom(runs[i].local, runs[i].to, runs[i].bytes, runs[i].segment ? runs[i].segment : runs[i].bytes.size());
                    }
                }
            }
            if (done < runs.size() && n < kPerCall) { // the run that did not fit a single send
                const OutRun& r = runs[done];
                SendBatchFrom(r.local, r.to, r.bytes, r.segment ? r.segment : r.bytes.size());
                ++done;
            }
        }
    }
#endif
#if !defined(_WIN32)
    void SendFrom(const NetAddress& local, const NetAddress& to, std::span<const std::byte> bytes) override {
        if (m_socket == kNoSocket) { return; }
        if (!m_pktinfo || !UsableSource(local)) { SendTo(to, bytes); return; }
        sockaddr_storage addr{};
        socklen_t addrLen = 0;
        if (!ToSockaddr(to, addr, addrLen)) { return; }
        iovec iov{const_cast<std::byte*>(bytes.data()), bytes.size()};
        alignas(cmsghdr) char control[kControlBytes] = {};
        msghdr m{};
        m.msg_name = &addr, m.msg_namelen = addrLen, m.msg_iov = &iov, m.msg_iovlen = 1;
        m.msg_control = control, m.msg_controllen = sizeof control;
        AddSource(CMSG_FIRSTHDR(&m), local);
        m.msg_controllen = CMSG_SPACE(sizeof(in6_pktinfo));
        if (sendmsg(m_socket, &m, 0) < 0 && errno != EAGAIN && errno != EWOULDBLOCK) { SendTo(to, bytes); }
    }
#endif
#if defined(_WIN32)
    void SendFrom(const NetAddress& local, const NetAddress& to, std::span<const std::byte> bytes) override {
        if (m_socket == kNoSocket) { return; }
        if (!m_pktinfo || !UsableSource(local)) { SendTo(to, bytes); return; }
        sockaddr_storage addr{};
        socklen_t addrLen = 0;
        if (!ToSockaddr(to, addr, addrLen)) { return; }
        WSABUF buf{ULONG(bytes.size()), reinterpret_cast<CHAR*>(const_cast<std::byte*>(bytes.data()))};
        char control[WSA_CMSG_SPACE(sizeof(IN6_PKTINFO))] = {};
        WSAMSG m{};
        m.name = reinterpret_cast<sockaddr*>(&addr), m.namelen = addrLen, m.lpBuffers = &buf, m.dwBufferCount = 1;
        m.Control.buf = control, m.Control.len = sizeof control;
        WSACMSGHDR* c = WSA_CMSG_FIRSTHDR(&m);
        c->cmsg_level = IPPROTO_IPV6, c->cmsg_type = IPV6_PKTINFO, c->cmsg_len = WSA_CMSG_LEN(sizeof(IN6_PKTINFO));
        IN6_PKTINFO info{};
        std::memcpy(&info.ipi6_addr, local.ip, 16);
        std::memcpy(WSA_CMSG_DATA(c), &info, sizeof info);
        DWORD sent = 0;
        if (WSASendMsg(m_socket, &m, 0, &sent, nullptr, nullptr) != 0 && WSAGetLastError() != WSAEWOULDBLOCK) { SendTo(to, bytes); }
    }
#endif
    void SendTo(const NetAddress& to, std::span<const std::byte> bytes) override {
        if (m_socket == kNoSocket) { return; }
        if (m_v4) {
            if (!to.IsV4()) { return; }
            sockaddr_in a{};
            a.sin_family = AF_INET, a.sin_port = htons(to.port);
            std::memcpy(&a.sin_addr, to.ip + 12, 4);
            sendto(m_socket, reinterpret_cast<const char*>(bytes.data()), int(bytes.size()), 0, reinterpret_cast<sockaddr*>(&a), sizeof a);
        } else {
            sockaddr_in6 a{};
            a.sin6_family = AF_INET6, a.sin6_port = htons(to.port);
            std::memcpy(&a.sin6_addr, to.ip, 16);
            sendto(m_socket, reinterpret_cast<const char*>(bytes.data()), int(bytes.size()), 0, reinterpret_cast<sockaddr*>(&a), sizeof a);
        }
    }
#if defined(__linux__)
    // recvmmsg: up to 16 reads per system call, each possibly a GRO run of same-size datagrams (split here)
    std::size_t Receive(std::vector<Datagram>& out, std::size_t max) override {
        if (m_socket == kNoSocket) { return 0; }
        std::size_t n = 0;
        mmsghdr msgs[kGroMessages];
        iovec iovs[kGroMessages];
        sockaddr_storage froms[kGroMessages];
        alignas(cmsghdr) char controls[kGroMessages][kControlBytes];
        for (int i = 0; i < kGroMessages; ++i) {
            iovs[i] = {m_arena.data() + std::size_t(i) * 65536, 65536};
            msgs[i] = {};
            msgs[i].msg_hdr.msg_name = &froms[i], msgs[i].msg_hdr.msg_namelen = sizeof froms[i];
            msgs[i].msg_hdr.msg_iov = &iovs[i], msgs[i].msg_hdr.msg_iovlen = 1;
            msgs[i].msg_hdr.msg_control = controls[i], msgs[i].msg_hdr.msg_controllen = sizeof controls[i];
        }
        const int got = recvmmsg(m_socket, msgs, kGroMessages, MSG_DONTWAIT, nullptr);
        for (int i = 0; i < got; ++i) {
            const NetAddress a = FromSockaddr(froms[i]);
            std::size_t segment = msgs[i].msg_len;
            NetAddress local{};
            for (cmsghdr* c = CMSG_FIRSTHDR(&msgs[i].msg_hdr); c; c = CMSG_NXTHDR(&msgs[i].msg_hdr, c)) {
                if (c->cmsg_level == IPPROTO_UDP && c->cmsg_type == UDP_GRO) { int s = 0; std::memcpy(&s, CMSG_DATA(c), sizeof s); if (s > 0) { segment = std::size_t(s); } }
                LocalFrom(c, local);
            }
            const std::byte* base = m_arena.data() + std::size_t(i) * 65536;
            for (std::size_t at = 0; at < msgs[i].msg_len; at += segment) {
                out.push_back({a, std::span<const std::byte>(base + at, std::min<std::size_t>(segment, msgs[i].msg_len - at)), local}), ++n;
            }
        }
        return got == kGroMessages ? std::max<std::size_t>(n, max) : n; // (a full batch reports "there may be more")
    }
#else
    std::size_t Receive(std::vector<Datagram>& out, std::size_t max) override {
        if (m_socket == kNoSocket) { return 0; }
        std::size_t n = 0, used = 0;
        max = std::min<std::size_t>(max, 256);
        while (n < max && used + 2048 <= m_arena.size()) {
            sockaddr_storage from{};
            socklen_t len = sizeof from;
            char* dst = reinterpret_cast<char*>(m_arena.data() + used);
            NetAddress local{};
#if defined(_WIN32)
            long long got = -1;
            if (m_pktinfo) { // WSARecvMsg: also which of our addresses it was sent to
                WSABUF buf{2048, dst};
                char control[WSA_CMSG_SPACE(sizeof(IN6_PKTINFO)) + 64];
                WSAMSG m{};
                m.name = reinterpret_cast<sockaddr*>(&from), m.namelen = len, m.lpBuffers = &buf, m.dwBufferCount = 1;
                m.Control.buf = control, m.Control.len = sizeof control;
                DWORD n = 0;
                if (m_recvMsg(m_socket, &m, &n, nullptr, nullptr) == 0) {
                    got = (long long)n;
                    for (WSACMSGHDR* c = WSA_CMSG_FIRSTHDR(&m); c; c = WSA_CMSG_NXTHDR(&m, c)) {
                        if (c->cmsg_level == IPPROTO_IPV6 && c->cmsg_type == IPV6_PKTINFO) {
                            IN6_PKTINFO info;
                            std::memcpy(&info, WSA_CMSG_DATA(c), sizeof info);
                            std::memcpy(local.ip, &info.ipi6_addr, 16);
                        }
                    }
                }
            } else {
                got = recvfrom(m_socket, dst, 2048, 0, reinterpret_cast<sockaddr*>(&from), &len);
            }
#else
            iovec iov{dst, 2048};
            alignas(cmsghdr) char control[kControlBytes];
            msghdr m{};
            m.msg_name = &from, m.msg_namelen = len, m.msg_iov = &iov, m.msg_iovlen = 1, m.msg_control = control, m.msg_controllen = sizeof control;
            const auto got = recvmsg(m_socket, &m, 0);
            if (got > 0) { for (cmsghdr* c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c)) { LocalFrom(c, local); } }
#endif
            if (got <= 0) { break; } // (would block / error: nothing more now)
            NetAddress a;
            if (from.ss_family == AF_INET6) {
                const auto* s = reinterpret_cast<const sockaddr_in6*>(&from);
                std::memcpy(a.ip, &s->sin6_addr, 16), a.port = ntohs(s->sin6_port);
            } else {
                const auto* s = reinterpret_cast<const sockaddr_in*>(&from);
                std::memcpy(a.ip, kMapped, 12), std::memcpy(a.ip + 12, &s->sin_addr, 4), a.port = ntohs(s->sin_port);
            }
            out.push_back({a, std::span<const std::byte>(m_arena.data() + used, std::size_t(got)), local});
            used += std::size_t(got), ++n;
        }
        return n;
    }
#endif
    double NowMs() const override {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

private:
    static constexpr int kGroMessages = 16;
#if !defined(_WIN32)
    static constexpr std::size_t kControlBytes = CMSG_SPACE(sizeof(int)) + CMSG_SPACE(sizeof(in6_pktinfo)) + 64;
    // the destination address of a received datagram (IPv6 socket: IPv4 arrives as ::ffff:a.b.c.d)
    static void LocalFrom(cmsghdr* c, NetAddress& local) {
        if (c->cmsg_level == IPPROTO_IPV6 && c->cmsg_type == IPV6_PKTINFO) {
            in6_pktinfo info;
            std::memcpy(&info, CMSG_DATA(c), sizeof info);
            std::memcpy(local.ip, &info.ipi6_addr, 16);
        }
    }
    // IPv6 sources only (an IPv4 source on a dual-stack socket is left to the OS), never link-local (needs a scope)
    static bool UsableSource(const NetAddress& a) {
        bool zero = true;
        for (std::uint8_t b : a.ip) { zero = zero && b == 0; }
        return !zero && !a.IsV4() && !(a.ip[0] == 0xfe && (a.ip[1] & 0xc0) == 0x80);
    }
    static bool AddSource(cmsghdr* c, const NetAddress& local) {
        if (!c || !UsableSource(local)) { return false; }
        c->cmsg_level = IPPROTO_IPV6, c->cmsg_type = IPV6_PKTINFO, c->cmsg_len = CMSG_LEN(sizeof(in6_pktinfo));
        in6_pktinfo info{};
        std::memcpy(&info.ipi6_addr, local.ip, 16);
        std::memcpy(CMSG_DATA(c), &info, sizeof info);
        return true;
    }
    bool m_pktinfo = false;
#else
    static bool UsableSource(const NetAddress& a) { // (as above: IPv6, not link-local)
        bool zero = true;
        for (std::uint8_t b : a.ip) { zero = zero && b == 0; }
        return !zero && !a.IsV4() && !(a.ip[0] == 0xfe && (a.ip[1] & 0xc0) == 0x80);
    }
    bool m_pktinfo = false;
    LPFN_WSARECVMSG m_recvMsg = nullptr;
#endif
    bool ToSockaddr(const NetAddress& to, sockaddr_storage& out, socklen_t& len) const {
        if (m_v4) {
            if (!to.IsV4()) { return false; }
            auto* a = reinterpret_cast<sockaddr_in*>(&out);
            a->sin_family = AF_INET, a->sin_port = htons(to.port), std::memcpy(&a->sin_addr, to.ip + 12, 4), len = sizeof(sockaddr_in);
        } else {
            auto* a = reinterpret_cast<sockaddr_in6*>(&out);
            a->sin6_family = AF_INET6, a->sin6_port = htons(to.port), std::memcpy(&a->sin6_addr, to.ip, 16), len = sizeof(sockaddr_in6);
        }
        return true;
    }
    static NetAddress FromSockaddr(const sockaddr_storage& from) {
        NetAddress a;
        if (from.ss_family == AF_INET6) {
            const auto* s = reinterpret_cast<const sockaddr_in6*>(&from);
            std::memcpy(a.ip, &s->sin6_addr, 16), a.port = ntohs(s->sin6_port);
        } else {
            const auto* s = reinterpret_cast<const sockaddr_in*>(&from);
            std::memcpy(a.ip, kMapped, 12), std::memcpy(a.ip + 12, &s->sin_addr, 4), a.port = ntohs(s->sin_port);
        }
        return a;
    }
    bool m_gso = true;
    void Close() {
#if defined(_WIN32)
        closesocket(m_socket);
#else
        close(m_socket);
#endif
        m_socket = kNoSocket;
    }
    SocketHandle m_socket = kNoSocket;
    bool m_v4 = false;
    std::uint16_t m_port = 0;
    std::vector<std::byte> m_arena;
};
} // namespace
std::unique_ptr<IDatagramSocket> CreateUdpSocket() { return std::make_unique<UdpSocket>(); }
#else
std::unique_ptr<IDatagramSocket> CreateUdpSocket() { return nullptr; } // (the web: WebRTC / WebSocket backends)
#endif

} // namespace macro::net
