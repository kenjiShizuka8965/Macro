#include "macro/net/Datagram.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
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
        if (!i->ifa_addr || !(i->ifa_flags & IFF_UP)) { continue; }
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
    std::deque<Packet> inbox;
    std::vector<std::vector<std::byte>> held; // the last Receive's bytes
};

class SimSocket final : public IDatagramSocket {
public:
    explicit SimSocket(SimulatedNetwork& n) : m_net(n) { m_port.net = &n; }
    ~SimSocket() override { std::erase(m_net.m_ports, &m_port); }
    bool Bind(std::uint16_t port) override {
        if (port == 0) { port = 40000; while (Taken(port)) { ++port; } }
        if (Taken(port)) { return false; }
        m_port.port = port;
        m_net.m_ports.push_back(&m_port);
        return true;
    }
    std::uint16_t LocalPort() const override { return m_port.port; }
    void SendTo(const NetAddress& to, std::span<const std::byte> bytes) override {
        auto& c = m_net.conditions;
        if (bytes.size() > c.mtu || m_net.Random01() < c.loss) { ++m_net.m_dropped; return; }
        SimulatedNetwork::Port* dest = nullptr;
        for (auto* p : m_net.m_ports) { if (p->port == to.port) { dest = p; } } // (every simulated host is "127.0.0.1")
        if (!dest) { ++m_net.m_dropped; return; }
        const int copies = m_net.Random01() < c.duplicate ? 2 : 1;
        for (int k = 0; k < copies; ++k) {
            const double at = m_net.m_now + c.latencyMs + c.jitterMs * m_net.Random01();
            dest->inbox.push_back({at, ++m_net.m_order, NetAddress::Loopback(m_port.port), std::vector<std::byte>(bytes.begin(), bytes.end())});
        }
    }
    std::size_t Receive(std::vector<Datagram>& out, std::size_t max) override {
        m_port.held.clear();
        auto& in = m_port.inbox;
        std::stable_sort(in.begin(), in.end(), [](const auto& a, const auto& b) { return a.at != b.at ? a.at < b.at : a.order < b.order; });
        std::size_t n = 0;
        while (!in.empty() && in.front().at <= m_net.m_now && n < max) {
            m_port.held.push_back(std::move(in.front().bytes));
            const NetAddress from = in.front().from;
            in.pop_front();
            out.push_back({from, m_port.held.back()});
            ++n, ++m_net.m_delivered;
        }
        // (held never reallocates under the spans: reserve)
        return n;
    }
    double NowMs() const override { return m_net.m_now; }

private:
    bool Taken(std::uint16_t p) const { for (auto* q : m_net.m_ports) { if (q->port == p) { return true; } } return false; }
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
        sockaddr_storage local{};
        socklen_t len = sizeof local;
        getsockname(m_socket, reinterpret_cast<sockaddr*>(&local), &len);
        m_port = ntohs(local.ss_family == AF_INET6 ? reinterpret_cast<sockaddr_in6*>(&local)->sin6_port : reinterpret_cast<sockaddr_in*>(&local)->sin_port);
        return true;
    }
    std::uint16_t LocalPort() const override { return m_port; }
#if defined(__linux__)
    void SendBatch(const NetAddress& to, std::span<const std::byte> bytes, std::size_t segment) override {
        if (m_socket == kNoSocket || segment == 0) { return; }
        if (!m_gso || bytes.size() <= segment) { IDatagramSocket::SendBatch(to, bytes, segment); return; }
        sockaddr_storage addr{};
        socklen_t addrLen = 0;
        if (!ToSockaddr(to, addr, addrLen)) { return; }
        const std::size_t perCall = std::max<std::size_t>(1, std::min<std::size_t>(64, 65000 / segment)) * segment;
        for (std::size_t at = 0; at < bytes.size(); at += perCall) {
            const std::size_t len = std::min(perCall, bytes.size() - at);
            if (len <= segment) { SendTo(to, bytes.subspan(at, len)); continue; }
            iovec iov{const_cast<std::byte*>(bytes.data() + at), len};
            alignas(cmsghdr) char control[CMSG_SPACE(sizeof(std::uint16_t))] = {};
            msghdr m{};
            m.msg_name = &addr, m.msg_namelen = addrLen, m.msg_iov = &iov, m.msg_iovlen = 1;
            m.msg_control = control, m.msg_controllen = sizeof control;
            cmsghdr* c = CMSG_FIRSTHDR(&m);
            c->cmsg_level = IPPROTO_UDP, c->cmsg_type = UDP_SEGMENT, c->cmsg_len = CMSG_LEN(sizeof(std::uint16_t));
            const std::uint16_t seg = std::uint16_t(segment);
            std::memcpy(CMSG_DATA(c), &seg, sizeof seg);
            if (sendmsg(m_socket, &m, 0) < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                m_gso = false; // (no GSO here: old kernel, or a path that cannot do it) - the plain way from now on
                IDatagramSocket::SendBatch(to, bytes.subspan(at), segment);
                return;
            }
        }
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
        alignas(cmsghdr) char controls[kGroMessages][CMSG_SPACE(sizeof(int))];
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
            for (cmsghdr* c = CMSG_FIRSTHDR(&msgs[i].msg_hdr); c; c = CMSG_NXTHDR(&msgs[i].msg_hdr, c)) {
                if (c->cmsg_level == IPPROTO_UDP && c->cmsg_type == UDP_GRO) { int s = 0; std::memcpy(&s, CMSG_DATA(c), sizeof s); if (s > 0) { segment = std::size_t(s); } }
            }
            const std::byte* base = m_arena.data() + std::size_t(i) * 65536;
            for (std::size_t at = 0; at < msgs[i].msg_len; at += segment) {
                out.push_back({a, std::span<const std::byte>(base + at, std::min<std::size_t>(segment, msgs[i].msg_len - at))}), ++n;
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
            const auto got = recvfrom(m_socket, dst, 2048, 0, reinterpret_cast<sockaddr*>(&from), &len);
            if (got <= 0) { break; } // (would block / error: nothing more now)
            NetAddress a;
            if (from.ss_family == AF_INET6) {
                const auto* s = reinterpret_cast<const sockaddr_in6*>(&from);
                std::memcpy(a.ip, &s->sin6_addr, 16), a.port = ntohs(s->sin6_port);
            } else {
                const auto* s = reinterpret_cast<const sockaddr_in*>(&from);
                std::memcpy(a.ip, kMapped, 12), std::memcpy(a.ip + 12, &s->sin_addr, 4), a.port = ntohs(s->sin_port);
            }
            out.push_back({a, std::span<const std::byte>(m_arena.data() + used, std::size_t(got))});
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
