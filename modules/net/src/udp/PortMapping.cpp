#include "macro/net/PortMapping.hpp"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <thread>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")
using Sock = SOCKET;
static constexpr Sock kNone = INVALID_SOCKET;
static void CloseSock(Sock s) { closesocket(s); }
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <net/route.h>
#include <sys/sysctl.h>
#endif
using Sock = int;
static constexpr Sock kNone = -1;
static void CloseSock(Sock s) { close(s); }
#endif

namespace macro::net {

namespace {

void EnsureSockets() {
#if defined(_WIN32)
    static const bool once = [] { WSADATA w; return WSAStartup(MAKEWORD(2, 2), &w) == 0; }();
    (void)once;
#endif
}

thread_local const std::atomic<bool>* t_cancel = nullptr; ///< the mapper thread's stop flag: waits end early (Stop never hangs)

bool Cancelled() { return t_cancel && t_cancel->load(std::memory_order_relaxed); }

bool WaitFor(Sock s, short events, int ms) {
    pollfd p{};
    p.fd = s, p.events = events;
    for (;;) {
        if (t_cancel && t_cancel->load(std::memory_order_relaxed)) { return false; }
        const int slice = std::min(ms, 50);
#if defined(_WIN32)
        const int r = WSAPoll(&p, 1, slice);
#else
        const int r = poll(&p, 1, slice);
#endif
        if (r != 0) { return r > 0; }
        if ((ms -= slice) <= 0) { return false; }
    }
}

sockaddr_in V4(const std::string& ip, std::uint16_t port) {
    sockaddr_in a{};
    a.sin_family = AF_INET, a.sin_port = htons(port);
    inet_pton(AF_INET, ip.c_str(), &a.sin_addr);
    return a;
}

/// Which of our IPv4 addresses faces `gateway` (a connected UDP socket's own address; nothing is sent).
std::string LocalIpTowards(const std::string& gateway) {
    Sock s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == kNone) { return {}; }
    sockaddr_in a = V4(gateway, 9);
    std::string out;
    if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0) {
        sockaddr_in me{};
        socklen_t len = sizeof me;
        if (getsockname(s, reinterpret_cast<sockaddr*>(&me), &len) == 0) {
            char buf[INET_ADDRSTRLEN] = {};
            inet_ntop(AF_INET, &me.sin_addr, buf, sizeof buf);
            out = buf;
        }
    }
    CloseSock(s);
    return out;
}

/// One UDP request / answer with the gateway (retried with doubling waits, as both RFCs ask).
std::vector<std::uint8_t> Exchange(const std::string& gateway, std::uint16_t port, const std::vector<std::uint8_t>& request, int timeoutMs) {
    Sock s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == kNone) { return {}; }
    sockaddr_in to = V4(gateway, port);
    std::vector<std::uint8_t> answer;
    int wait = 250;
    for (int spent = 0; spent < timeoutMs && answer.empty() && !Cancelled(); spent += wait, wait *= 2) {
        sendto(s, reinterpret_cast<const char*>(request.data()), int(request.size()), 0, reinterpret_cast<sockaddr*>(&to), sizeof to);
        if (!WaitFor(s, POLLIN, wait)) { continue; }
        std::uint8_t buf[1100];
        sockaddr_in from{};
        socklen_t len = sizeof from;
        const auto n = recvfrom(s, reinterpret_cast<char*>(buf), int(sizeof buf), 0, reinterpret_cast<sockaddr*>(&from), &len);
        if (n > 0 && from.sin_addr.s_addr == to.sin_addr.s_addr) { answer.assign(buf, buf + n); }
    }
    CloseSock(s);
    return answer;
}

std::uint32_t Get32(const std::uint8_t* p) { return std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 8 | p[3]; }
std::uint16_t Get16(const std::uint8_t* p) { return std::uint16_t(p[0] << 8 | p[1]); }
void Put32(std::vector<std::uint8_t>& v, std::uint32_t x) { for (int i = 3; i >= 0; --i) { v.push_back(std::uint8_t(x >> (8 * i))); } }
void Put16(std::vector<std::uint8_t>& v, std::uint16_t x) { v.push_back(std::uint8_t(x >> 8)), v.push_back(std::uint8_t(x)); }

struct Url { std::string host, path = "/"; std::uint16_t port = 80; };
bool ParseUrl(const std::string& url, Url& out) {
    if (url.rfind("http://", 0) != 0) { return false; }
    std::string rest = url.substr(7);
    const std::size_t slash = rest.find('/');
    const std::string hostPort = rest.substr(0, slash);
    out.path = slash == std::string::npos ? "/" : rest.substr(slash);
    const std::size_t colon = hostPort.rfind(':');
    out.host = hostPort.substr(0, colon);
    out.port = colon == std::string::npos ? 80 : std::uint16_t(std::atoi(hostPort.c_str() + colon + 1));
    return !out.host.empty();
}

/// A tiny blocking HTTP/1.1 client (routers speak plain HTTP on the LAN): the body of the answer, "" on failure.
std::string Http(const Url& u, const std::string& method, const std::string& extraHeaders, const std::string& body, int timeoutMs, std::string* localIp = nullptr) {
    Sock s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kNone) { return {}; }
    sockaddr_in a = V4(u.host, u.port);
#if defined(_WIN32)
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif
    connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a);
    if (!WaitFor(s, POLLOUT, timeoutMs)) { CloseSock(s); return {}; }
    if (localIp) {
        sockaddr_in me{};
        socklen_t len = sizeof me;
        char buf[INET_ADDRSTRLEN] = {};
        if (getsockname(s, reinterpret_cast<sockaddr*>(&me), &len) == 0) { inet_ntop(AF_INET, &me.sin_addr, buf, sizeof buf), *localIp = buf; }
    }
    const std::string req = method + " " + u.path + " HTTP/1.1\r\nHost: " + u.host + ":" + std::to_string(u.port) + "\r\nConnection: close\r\n" + extraHeaders +
                            "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
    std::size_t sent = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (sent < req.size() && std::chrono::steady_clock::now() < deadline) {
        const auto n = send(s, req.data() + sent, int(req.size() - sent), 0);
        if (n > 0) { sent += std::size_t(n); } else if (!WaitFor(s, POLLOUT, 100)) { if (Cancelled()) { break; } continue; }
    }
    std::string resp;
    char buf[4096];
    while (std::chrono::steady_clock::now() < deadline) {
        if (!WaitFor(s, POLLIN, 100)) { if (Cancelled()) { break; } continue; }
        const auto n = recv(s, buf, int(sizeof buf), 0);
        if (n <= 0) { break; }
        resp.append(buf, std::size_t(n));
        if (resp.size() > (1 << 20)) { break; }
    }
    CloseSock(s);
    const std::size_t head = resp.find("\r\n\r\n");
    if (resp.rfind("HTTP/1.", 0) != 0 || head == std::string::npos) { return {}; }
    if (resp.compare(9, 3, "200") != 0) { return {}; }
    return resp.substr(head + 4);
}

std::string Tag(const std::string& xml, const std::string& name, std::size_t from = 0) {
    const std::size_t a = xml.find("<" + name + ">", from);
    if (a == std::string::npos) { return {}; }
    const std::size_t b = xml.find("</" + name + ">", a);
    return b == std::string::npos ? std::string() : xml.substr(a + name.size() + 2, b - a - name.size() - 2);
}

} // namespace

struct PortMapper::Impl {
    std::thread thread;
    std::mutex mutex;
    std::condition_variable wake;
    bool stop = false;
    std::atomic<bool> cancel{false};
    std::uint16_t internalPort = 0;
    Options options;
    NetAddress external{};
    std::string protocol, error;
    // what is needed to renew / remove
    std::string gateway, localIp, upnpControl, upnpService;
    std::uint16_t externalPort = 0;
    std::uint8_t nonce[12] = {};
};

PortMapper::PortMapper() : m(std::make_unique<Impl>()) { EnsureSockets(); }
PortMapper::~PortMapper() { Stop(); }

NetAddress PortMapper::External() const { std::lock_guard l(m->mutex); return m->external; }
std::string PortMapper::Protocol() const { std::lock_guard l(m->mutex); return m->protocol; }
std::string PortMapper::Error() const { std::lock_guard l(m->mutex); return m->error; }

std::string PortMapper::DefaultGateway() {
#if defined(__linux__)
    std::ifstream f("/proc/net/route");
    std::string line;
    std::getline(f, line); // header
    while (std::getline(f, line)) {
        std::istringstream in(line);
        std::string iface, dest, gw;
        unsigned flags = 0;
        in >> iface >> dest >> gw >> std::hex >> flags;
        if (dest == "00000000" && (flags & 2)) {
            const std::uint32_t g = std::uint32_t(std::stoul(gw, nullptr, 16)); // (little-endian hex)
            return std::to_string(g & 255) + "." + std::to_string((g >> 8) & 255) + "." + std::to_string((g >> 16) & 255) + "." + std::to_string(g >> 24);
        }
    }
    return {};
#elif defined(__APPLE__)
    int mib[6] = {CTL_NET, PF_ROUTE, 0, AF_INET, NET_RT_FLAGS, RTF_GATEWAY};
    std::size_t needed = 0;
    if (sysctl(mib, 6, nullptr, &needed, nullptr, 0) != 0 || needed == 0) { return {}; }
    std::vector<char> buf(needed);
    if (sysctl(mib, 6, buf.data(), &needed, nullptr, 0) != 0) { return {}; }
    for (std::size_t at = 0; at + sizeof(rt_msghdr) <= needed;) {
        const auto* rt = reinterpret_cast<const rt_msghdr*>(buf.data() + at);
        const auto* sa = reinterpret_cast<const sockaddr*>(rt + 1);
        if ((rt->rtm_addrs & (RTA_DST | RTA_GATEWAY)) == (RTA_DST | RTA_GATEWAY) && sa->sa_family == AF_INET) {
            const auto* dst = reinterpret_cast<const sockaddr_in*>(sa);
            const auto* gw = reinterpret_cast<const sockaddr_in*>(reinterpret_cast<const char*>(sa) + (sa->sa_len ? ((sa->sa_len + 3) & ~3) : 4));
            if (dst->sin_addr.s_addr == 0 && gw->sin_family == AF_INET) {
                char out[INET_ADDRSTRLEN] = {};
                inet_ntop(AF_INET, &gw->sin_addr, out, sizeof out);
                return out;
            }
        }
        at += rt->rtm_msglen ? rt->rtm_msglen : needed;
    }
    return {};
#elif defined(_WIN32)
    MIB_IPFORWARDROW row{};
    if (GetBestRoute(0, 0, &row) != NO_ERROR || row.dwForwardNextHop == 0) { return {}; }
    in_addr a{};
    a.s_addr = row.dwForwardNextHop;
    char out[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &a, out, sizeof out);
    return out;
#else
    return {};
#endif
}

void PortMapper::Start(std::uint16_t internalPort, Options options) {
    Stop();
    m->stop = false, m->cancel = false, m->internalPort = internalPort, m->options = std::move(options);
    m->protocol.clear(), m->error.clear(), m->external = {};
    std::random_device rd;
    for (auto& b : m->nonce) { b = std::uint8_t(rd()); }
    m_status = Status::Trying;
    m->thread = std::thread([this] {
        Impl& d = *m;
        t_cancel = &d.cancel;
        const Options& o = d.options;
        d.gateway = o.gateway.empty() ? DefaultGateway() : o.gateway;
        d.localIp = d.gateway.empty() ? std::string() : LocalIpTowards(d.gateway);
        auto mapped = [&](const char* proto, std::uint32_t ip, std::uint16_t port, std::uint32_t lifetime) {
            std::lock_guard l(d.mutex);
            d.external = NetAddress::V4(std::uint8_t(ip >> 24), std::uint8_t(ip >> 16), std::uint8_t(ip >> 8), std::uint8_t(ip), port);
            d.externalPort = port, d.protocol = proto;
            m_status = Status::Mapped;
            return lifetime;
        };
        // PCP MAP (RFC 6887 11.1): 24-byte header + 36 bytes of MAP data
        auto pcp = [&](std::uint32_t lifetime) -> std::uint32_t {
            if (d.gateway.empty() || d.localIp.empty()) { return 0; }
            std::vector<std::uint8_t> q = {2, 1, 0, 0};
            Put32(q, lifetime);
            for (int i = 0; i < 10; ++i) { q.push_back(0); }
            q.push_back(0xff), q.push_back(0xff);
            const sockaddr_in me = V4(d.localIp, 0);
            const auto* ip = reinterpret_cast<const std::uint8_t*>(&me.sin_addr);
            q.insert(q.end(), ip, ip + 4);
            q.insert(q.end(), d.nonce, d.nonce + 12);
            q.push_back(17), q.push_back(0), q.push_back(0), q.push_back(0); // UDP
            Put16(q, d.internalPort), Put16(q, d.externalPort ? d.externalPort : d.internalPort);
            for (int i = 0; i < 16; ++i) { q.push_back(0); } // (any external address)
            const auto a = Exchange(d.gateway, o.gatewayPort, q, o.timeoutMs);
            if (a.size() < 60 || a[0] != 2 || a[1] != 0x81 || a[3] != 0 || std::memcmp(a.data() + 24, d.nonce, 12) != 0) { return 0; }
            return mapped("pcp", Get32(a.data() + 56), Get16(a.data() + 42), Get32(a.data() + 4));
        };
        // NAT-PMP (RFC 6886): the external address, then a UDP mapping
        auto natPmp = [&](std::uint32_t lifetime) -> std::uint32_t {
            if (d.gateway.empty()) { return 0; }
            const auto addr = Exchange(d.gateway, o.gatewayPort, {0, 0}, o.timeoutMs);
            if (addr.size() < 12 || addr[0] != 0 || addr[1] != 128 || Get16(addr.data() + 2) != 0) { return 0; }
            std::vector<std::uint8_t> q = {0, 1, 0, 0};
            Put16(q, d.internalPort), Put16(q, d.externalPort ? d.externalPort : d.internalPort), Put32(q, lifetime);
            const auto a = Exchange(d.gateway, o.gatewayPort, q, o.timeoutMs);
            if (a.size() < 16 || a[0] != 0 || a[1] != 129 || Get16(a.data() + 2) != 0) { return 0; }
            return mapped("nat-pmp", Get32(addr.data() + 8), Get16(a.data() + 10), Get32(a.data() + 12));
        };
        // UPnP IGD: find the gateway's WAN connection service, then AddPortMapping + GetExternalIPAddress (SOAP)
        auto soap = [&](const std::string& action, const std::string& args) {
            Url u;
            if (!ParseUrl(d.upnpControl, u)) { return std::string(); }
            const std::string body = "<?xml version=\"1.0\"?>\r\n<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                                     "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:" + action + " xmlns:u=\"" + d.upnpService + "\">" +
                                     args + "</u:" + action + "></s:Body></s:Envelope>\r\n";
            return Http(u, "POST", "Content-Type: text/xml; charset=\"utf-8\"\r\nSOAPAction: \"" + d.upnpService + "#" + action + "\"\r\n", body, o.timeoutMs);
        };
        auto upnpFind = [&]() -> bool {
            std::string location = o.upnpDescription;
            if (location.empty()) { // SSDP M-SEARCH (multicast 239.255.255.250:1900)
                Sock s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
                if (s == kNone) { return false; }
                const std::string q = "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\n"
                                      "ST: urn:schemas-upnp-org:device:InternetGatewayDevice:1\r\n\r\n";
                sockaddr_in to = V4("239.255.255.250", 1900);
                for (int tries = 0; tries < 2 && location.empty(); ++tries) {
                    sendto(s, q.data(), int(q.size()), 0, reinterpret_cast<sockaddr*>(&to), sizeof to);
                    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(o.timeoutMs / 2);
                    while (location.empty() && std::chrono::steady_clock::now() < until && WaitFor(s, POLLIN, 200)) {
                        char buf[2048];
                        const auto n = recv(s, buf, int(sizeof buf) - 1, 0);
                        if (n <= 0) { continue; }
                        std::string r(buf, std::size_t(n));
                        std::string lower = r;
                        for (char& c : lower) { c = char(std::tolower(static_cast<unsigned char>(c))); }
                        const std::size_t at = lower.find("\r\nlocation:");
                        if (at == std::string::npos) { continue; }
                        std::size_t v = at + 11;
                        while (v < r.size() && r[v] == ' ') { ++v; }
                        location = r.substr(v, r.find("\r\n", v) - v);
                    }
                }
                CloseSock(s);
            }
            Url u;
            if (location.empty() || !ParseUrl(location, u)) { return false; }
            std::string local;
            const std::string xml = Http(u, "GET", "", "", o.timeoutMs, &local);
            if (xml.empty()) { return false; }
            if (!local.empty()) { d.localIp = local; }
            for (const char* type : {"urn:schemas-upnp-org:service:WANIPConnection:2", "urn:schemas-upnp-org:service:WANIPConnection:1",
                                     "urn:schemas-upnp-org:service:WANPPPConnection:1"}) {
                const std::size_t at = xml.find(std::string("<serviceType>") + type + "</serviceType>");
                if (at == std::string::npos) { continue; }
                std::string control = Tag(xml, "controlURL", at);
                if (control.empty()) { continue; }
                if (control.rfind("http://", 0) != 0) {
                    const std::string base = Tag(xml, "URLBase");
                    std::string root = base.empty() ? "http://" + u.host + ":" + std::to_string(u.port) : base;
                    while (!root.empty() && root.back() == '/') { root.pop_back(); }
                    control = root + (control.front() == '/' ? "" : "/") + control;
                }
                d.upnpControl = control, d.upnpService = type;
                return true;
            }
            return false;
        };
        auto upnp = [&](std::uint32_t lifetime) -> std::uint32_t {
            if (d.upnpControl.empty() && !upnpFind()) { return 0; }
            const std::uint16_t want = d.externalPort ? d.externalPort : d.internalPort;
            const std::string args = "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(want) + "</NewExternalPort><NewProtocol>UDP</NewProtocol>"
                                     "<NewInternalPort>" + std::to_string(d.internalPort) + "</NewInternalPort><NewInternalClient>" + d.localIp + "</NewInternalClient>"
                                     "<NewEnabled>1</NewEnabled><NewPortMappingDescription>" + o.description + "</NewPortMappingDescription>"
                                     "<NewLeaseDuration>" + std::to_string(lifetime) + "</NewLeaseDuration>";
            if (soap("AddPortMapping", args).empty()) { return 0; }
            const std::string ipText = Tag(soap("GetExternalIPAddress", ""), "NewExternalIPAddress");
            NetAddress ip;
            if (!NetAddress::Parse(ipText + ":0", ip) || !ip.IsV4()) { return 0; }
            const std::uint32_t v4 = std::uint32_t(ip.ip[12]) << 24 | std::uint32_t(ip.ip[13]) << 16 | std::uint32_t(ip.ip[14]) << 8 | ip.ip[15];
            return mapped("upnp", v4, want, lifetime ? lifetime : 3600);
        };
        std::uint32_t lifetime = 0;
        std::string used;
        for (;;) {
            if (used.empty() || used == "pcp") { if (o.pcp && (lifetime = pcp(o.leaseSeconds))) { used = "pcp"; } }
            if (!lifetime && (used.empty() || used == "nat-pmp")) { if (o.natPmp && (lifetime = natPmp(o.leaseSeconds))) { used = "nat-pmp"; } }
            if (!lifetime && (used.empty() || used == "upnp")) { if (o.upnp && (lifetime = upnp(o.leaseSeconds))) { used = "upnp"; } }
            if (!lifetime && d.cancel) { break; }
            if (!lifetime) {
                std::lock_guard l(d.mutex);
                d.error = d.gateway.empty() ? "no default gateway found" : "the router answered no mapping request (PCP, NAT-PMP, UPnP)";
                m_status = Status::Failed;
                break;
            }
            std::unique_lock l(d.mutex);
            if (d.wake.wait_for(l, std::chrono::seconds(std::max<std::uint32_t>(lifetime / 2, 30)), [&] { return d.stop; })) { break; }
            lifetime = 0; // (renew with the same protocol)
        }
        // remove the mapping (best effort) when stopping
        t_cancel = nullptr;
        if (m_status == Status::Mapped) {
            if (d.protocol == "pcp") { pcp(0); }
            else if (d.protocol == "nat-pmp") { natPmp(0); }
            else if (d.protocol == "upnp") {
                soap("DeletePortMapping", "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(d.externalPort) + "</NewExternalPort><NewProtocol>UDP</NewProtocol>");
            }
        }
    });
}

void PortMapper::Stop() {
    if (!m->thread.joinable()) { return; }
    {
        std::lock_guard l(m->mutex);
        m->stop = true;
    }
    m->cancel = true;
    m->wake.notify_all();
    m->thread.join();
    m_status = Status::Idle;
}

} // namespace macro::net
