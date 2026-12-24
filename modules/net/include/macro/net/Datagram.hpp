#pragma once
// Networking, layer 0: datagrams. What our own transport (PeerTransport.hpp) sends its packets through: a real UDP
// socket, or a simulated network for deterministic tests (latency, jitter, loss, duplication, reordering). Steam and
// WebRTC backends do not use this layer; they bring their own.
#include <cstddef>
#include <algorithm>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "macro/core/NonCopyable.hpp"

namespace macro::net {

/// An IPv4 or IPv6 address and port. IPv4 is kept as an IPv4-mapped IPv6 address (::ffff:a.b.c.d), so one 16-byte
/// form covers both and one dual-stack socket talks to both.
struct NetAddress {
    std::uint8_t ip[16] = {};
    std::uint16_t port = 0;
    bool IsV4() const noexcept;
    bool IsAny() const noexcept;
    std::string ToString() const;                        ///< "1.2.3.4:5" / "[2001:db8::1]:5"
    friend bool operator==(const NetAddress&, const NetAddress&) = default;
    static NetAddress V4(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d, std::uint16_t port);
    static NetAddress Loopback(std::uint16_t port);      ///< ::1 on the dual-stack socket... as 127.0.0.1 (works with IPv4-only hosts)
    /// "1.2.3.4:5", "[::1]:5", "host:5" (a numeric address; names need Resolve). False if not understood.
    static bool Parse(std::string_view text, NetAddress& out);
    /// A host name or numeric address -> addresses (blocking DNS; call off the main thread for remote names).
    static std::vector<NetAddress> Resolve(std::string_view host, std::uint16_t port);
    /// This machine's addresses others might reach it at: IPv4 (private and public) and IPv6 global / unique-local
    /// ones; loopback and link-local left out. Port 0. (What an invite code / LAN beacon advertises.)
    static std::vector<NetAddress> Local();
    bool IsPrivate() const noexcept; ///< 10/8, 172.16/12, 192.168/16, 100.64/10 (CGNAT), fc00::/7
    bool IsGlobalV6() const noexcept; ///< 2000::/3
};

struct NetAddressHash {
    std::size_t operator()(const NetAddress& a) const noexcept;
};

/// One received datagram (bytes point into the socket's own buffer, valid until the next Receive).
struct Datagram {
    NetAddress from;
    std::span<const std::byte> bytes;
    NetAddress local{}; ///< the address of ours it was sent to (all zero: unknown). Answer from it: see SendFrom.
};

class IDatagramSocket : public NonCopyable {
public:
    virtual ~IDatagramSocket() = default;
    /// Port 0: any free port. False if the port is taken.
    virtual bool Bind(std::uint16_t port) = 0;
    virtual std::uint16_t LocalPort() const = 0;
    /// Queues / sends one datagram (fire and forget: UDP).
    virtual void SendTo(const NetAddress& to, std::span<const std::byte> bytes) = 0;
    /// Send from one of our own addresses (the one a peer contacted us on). A machine with several addresses (IPv6
    /// privacy addresses, several networks) otherwise answers from whichever the OS prefers, and the peer - or its
    /// NAT / firewall - drops an answer from an address it never sent to. All-zero `local`: the OS chooses.
    virtual void SendFrom(const NetAddress& local, const NetAddress& to, std::span<const std::byte> bytes) { (void)local; SendTo(to, bytes); }
    virtual void SendBatchFrom(const NetAddress& local, const NetAddress& to, std::span<const std::byte> bytes, std::size_t segment) { (void)local; SendBatch(to, bytes, segment); }
    /// Several datagrams to one address in one go: `bytes` is back-to-back datagrams of `segment` bytes each, the
    /// last one possibly shorter. Linux hands the whole run to the kernel at once (UDP GSO: one system call, the
    /// kernel / network card splits it); elsewhere it is a loop of SendTo.
    virtual void SendBatch(const NetAddress& to, std::span<const std::byte> bytes, std::size_t segment) {
        for (std::size_t at = 0; at < bytes.size(); at += segment) { SendTo(to, bytes.subspan(at, std::min(segment, bytes.size() - at))); }
    }
    /// Many runs to many addresses in one go (a server's acks / game state for every peer each tick): each entry as
    /// SendBatchFrom. Linux: sendmmsg, up to 64 entries per system call (each still a GSO run); elsewhere a loop.
    struct OutRun { NetAddress local, to; std::span<const std::byte> bytes; std::size_t segment = 0; };
    virtual void SendMany(std::span<const OutRun> runs) {
        for (const OutRun& r : runs) { SendBatchFrom(r.local, r.to, r.bytes, r.segment ? r.segment : r.bytes.size()); }
    }
    /// Everything that arrived (up to `max`), without blocking. The spans stay valid until the next call.
    virtual std::size_t Receive(std::vector<Datagram>& out, std::size_t max = 256) = 0;
    /// Monotonic milliseconds (the simulated network's own clock for tests).
    virtual double NowMs() const = 0;
    /// The OS socket to wait on (WaitReadable), or -1 (simulated sockets: nothing to wait for).
    virtual std::intptr_t WaitHandle() const { return -1; }
};

/// The operating system's UDP socket (IPv6 dual-stack where available, else IPv4). Not on the web.
std::unique_ptr<IDatagramSocket> CreateUdpSocket();

/// An in-process network of simulated sockets, with a clock tests advance and a link that can be made bad on purpose.
class SimulatedNetwork {
public:
    struct Conditions {
        double latencyMs = 0;    ///< one way
        double jitterMs = 0;     ///< + 0..jitter (so packets reorder)
        double loss = 0;         ///< 0..1
        double duplicate = 0;    ///< 0..1: delivered twice
        std::size_t mtu = 1400;  ///< larger datagrams are dropped (like a real path)
        double detour = 0;       ///< per host pair, routes up to (1 + detour) x longer (a few pairs badly: why relays help)
    } conditions;
    /// One simulated host's connection to the internet (by port: every simulated host is "127.0.0.1:<port>").
    /// Path latency a->b = a.accessMs + b.accessMs + distance(a, b) * msPerKm (+ jitter); loss combines both ends.
    struct NodeLink {
        enum class Nat : std::uint8_t {
            Open,     ///< public address / IPv6 / UPnP: anyone can reach it
            Cone,     ///< accepts a sender it has sent to (hole punching works with Open and Cone)
            Symmetric ///< a new mapping per destination: only Open peers reach it directly (CGNAT, mobile)
        };
        float latDeg = 0, lonDeg = 0; ///< where it is (great-circle distance adds latency)
        float accessMs = 0;         ///< one way, the last mile
        float jitterMs = 0;
        float loss = 0;             ///< 0..1
        float upKbps = 0, downKbps = 0; ///< 0: unlimited
        float queueMs = 250;        ///< packets that would wait longer in a full link buffer are dropped
        Nat nat = Nat::Open;
    };
    struct NodeStats { std::uint64_t sentBytes = 0, receivedBytes = 0, queueDrops = 0, natDrops = 0, lossDrops = 0; };
    double msPerKm = 0.0075;        ///< one way: ~133 km per ms (light in fibre ~200 km/ms; routes are not straight). London-New York ~42 ms
    void SetLink(std::uint16_t port, const NodeLink& link);
    const NodeStats& Stats(std::uint16_t port) { return m_stats[port]; }
    /// Could a and b exchange datagrams directly at all (NAT types)? (What hole punching can achieve.)
    static bool DirectPossible(NodeLink::Nat a, NodeLink::Nat b);
    static double DistanceKm(const NodeLink& a, const NodeLink& b); ///< great circle

    explicit SimulatedNetwork(std::uint64_t seed = 1);
    ~SimulatedNetwork();
    std::unique_ptr<IDatagramSocket> CreateSocket();
    void Advance(double ms) { m_now += ms; }
    double Now() const { return m_now; }
    std::uint64_t Delivered() const { return m_delivered; }
    std::uint64_t Dropped() const { return m_dropped; }

private:
    friend class SimSocket;
    struct Packet { double at; std::uint64_t order; NetAddress from; std::vector<std::byte> bytes; bool downlinked = false; };
    struct Port;
    struct LinkState { NodeLink link; bool set = false; double upFreeAt = 0, downFreeAt = 0; std::unordered_set<std::uint16_t> sentTo; };
    double m_now = 0;
    std::uint64_t m_random, m_order = 0, m_delivered = 0, m_dropped = 0;
    std::unordered_map<std::uint16_t, Port*> m_ports;
    std::uint16_t m_nextPort = 40000;
    std::unordered_map<std::uint16_t, LinkState> m_links;
    std::unordered_map<std::uint16_t, NodeStats> m_stats;
    double Random01();
};

} // namespace macro::net
