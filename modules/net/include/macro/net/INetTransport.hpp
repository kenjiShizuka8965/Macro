#pragma once
// Networking, layer 1: moving bytes between peers. Backends: Loopback, PeerTransport (the rest below is declared only).
// Being redesigned for P2P + Steam: docs/design/Networking-P2P.md.
//
// A transport only knows peers, channels and byte messages. It does not know about entities, the
// game or who is in charge; that is Session (topology) and Replication (ECS state). Planned backends:
//   LoopbackTransport  - in-process pairs; tests and several local instances in one process
//   PeerTransport      - our own encrypted UDP stack (PeerTransport.hpp; client-server and P2P, desktop)
//   WebSocketTransport - browser <-> server (centralised)
//   WebRtcTransport    - browser <-> browser data channels (peer-to-peer, via the page's JavaScript)
// Like every backend, the third-party library stays inside its .cpp file (NFR-02).
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <vector>
#include "macro/core/NonCopyable.hpp"

namespace macro::net {

/// A connected remote endpoint, valid until its Disconnected event. 0 is never a peer.
struct PeerId {
    std::uint32_t value = 0;
    constexpr bool IsValid() const noexcept { return value != 0; }
    friend constexpr bool operator==(PeerId, PeerId) = default;
};

/// How a channel delivers. Each channel is ordered independently, so a lost snapshot never delays a
/// chat message or a lap event.
enum class Delivery : std::uint8_t {
    Reliable,            ///< arrives, in order (events, joins, RPCs, files)
    UnreliableSequenced, ///< may be lost; older packets are dropped (snapshots, input streams)
    Unreliable           ///< may be lost, may arrive out of order (voice: its jitter buffer reorders)
};

/// A channel is also a lane: lower `priority` numbers go first; inside one priority, channels share the bandwidth by
/// `weight` (so input and voice never wait behind a mod download on the same connection).
struct ChannelDesc {
    Delivery delivery = Delivery::Reliable;
    std::uint8_t priority = 0;
    std::uint16_t weight = 1;
};

struct TransportDesc {
    std::vector<ChannelDesc> channels{{Delivery::Reliable}, {Delivery::UnreliableSequenced}};
    std::uint32_t maxPeers = 8;                ///< connections (our UDP stack: up to 1024)
    std::uint32_t maxMessageBytes = 64 * 1024; ///< larger messages are refused, not truncated (our stack: up to 16 MB, fragmented)
};

/// A received message's bytes: a view into the transport's receive memory, valid until that transport's next Poll
/// (copy what you keep: `ToVector()`). Receiving allocates nothing per message once the buffers have grown.
class NetPayload {
public:
    NetPayload() = default;
    NetPayload(const std::byte* data, std::size_t size) noexcept : m_data(data), m_size(size) {}
    const std::byte* data() const noexcept { return m_data; }
    std::size_t size() const noexcept { return m_size; }
    bool empty() const noexcept { return m_size == 0; }
    const std::byte* begin() const noexcept { return m_data; }
    const std::byte* end() const noexcept { return m_data + m_size; }
    std::byte operator[](std::size_t i) const noexcept { return m_data[i]; }
    std::span<const std::byte> Span() const noexcept { return {m_data, m_size}; }
    operator std::span<const std::byte>() const noexcept { return Span(); }
    std::vector<std::byte> ToVector() const { return {begin(), end()}; }
    friend bool operator==(const NetPayload& a, std::span<const std::byte> b) noexcept {
        return a.m_size == b.size() && (a.m_size == 0 || std::memcmp(a.m_data, b.data(), a.m_size) == 0);
    }
    friend bool operator==(const NetPayload& a, const std::vector<std::byte>& b) noexcept { return a == std::span<const std::byte>(b); }
private:
    const std::byte* m_data = nullptr;
    std::size_t m_size = 0;
};

/// The memory NetPayloads point into: 64 KB blocks (bigger messages get a block of their own), kept across Polls.
/// Reset() at the start of a Poll makes the space reusable; blocks never move, so earlier views stay valid.
class NetPayloadArena {
public:
    NetPayload Copy(std::span<const std::byte> bytes) {
        if (bytes.empty()) { return {}; }
        std::byte* at = Allocate(bytes.size());
        std::memcpy(at, bytes.data(), bytes.size());
        return {at, bytes.size()};
    }
    std::byte* Allocate(std::size_t n) {
        constexpr std::size_t kBlock = 64 * 1024;
        while (m_block < m_blocks.size() && m_used + n > m_blocks[m_block].size) { ++m_block, m_used = 0; }
        if (m_block == m_blocks.size()) { m_blocks.push_back({std::make_unique<std::byte[]>(std::max(n, kBlock)), std::max(n, kBlock)}), m_used = 0; }
        std::byte* at = m_blocks[m_block].bytes.get() + m_used;
        m_used += (n + 15) & ~std::size_t(15);
        return at;
    }
    void Reset() noexcept { m_block = 0, m_used = 0; }
private:
    struct Block { std::unique_ptr<std::byte[]> bytes; std::size_t size = 0; };
    std::vector<Block> m_blocks;
    std::size_t m_block = 0, m_used = 0;
};

struct NetEvent {
    enum class Type : std::uint8_t { Connected, Disconnected, Message } type = Type::Message;
    PeerId peer{};
    std::uint8_t channel = 0;
    NetPayload payload; ///< Message only; valid until the transport's next Poll
    std::string reason;             ///< Disconnected: why ("timed out", "closed by peer: ...", "refused: full")
};

struct TransportStats {
    float roundTripMs = 0.0f;
    float packetLoss = 0.0f; ///< 0..1
    std::uint64_t bytesSent = 0, bytesReceived = 0;
    float jitterMs = 0.0f;
    float sendRateKbps = 0.0f;   ///< what congestion control allows now (0: unknown)
    std::uint32_t queuedBytes = 0; ///< waiting to be sent (reliable backlog)
    bool encrypted = false, relayed = false;
};

class INetTransport : public NonCopyable {
public:
    virtual ~INetTransport() = default;
    /// Accept incoming connections (server, listen-server or any peer in a mesh).
    virtual bool Listen(std::uint16_t port, const TransportDesc& desc) = 0;
    /// Start connecting; completion arrives as a Connected event from Poll.
    virtual PeerId Connect(const std::string& address, const TransportDesc& desc) = 0;
    virtual void Disconnect(PeerId peer) = 0;
    /// Queue a message; false if the peer is unknown, the channel invalid or the message too large.
    virtual bool Send(PeerId peer, std::uint8_t channel, std::span<const std::byte> bytes) = 0;
    virtual void Broadcast(std::uint8_t channel, std::span<const std::byte> bytes) = 0;
    /// Flushes queued sends and appends everything that arrived since the last call. Called once per
    /// frame by the net module, so events are handled at a defined point of the frame. Message payloads point into
    /// the transport's memory until its next Poll; reuse `out` (clear, keep the capacity) and nothing is allocated.
    virtual void Poll(std::vector<NetEvent>& out) = 0;
    virtual TransportStats Stats(PeerId peer) const = 0;
    /// Who a connected peer is: a stable identity when the backend has one ("mcr:<key fingerprint>", "steam:<id>"),
    /// else its address. And who we are.
    virtual std::string PeerIdentity(PeerId peer) const { (void)peer; return {}; }
    /// The address a connected peer's packets come from, as we see it ("ip:port"; behind a NAT: its public mapping).
    /// Empty when the backend has no such thing (Steam relays).
    virtual std::string PeerAddress(PeerId peer) const { (void)peer; return {}; }
    virtual std::string LocalIdentity() const { return {}; }
    /// OS sockets whose readiness means Poll has work (WaitReadable): servers sleep on them instead of spinning.
    virtual void WaitHandles(std::vector<std::intptr_t>& out) const { (void)out; }
};

/// Sleeps until one of `handles` has data or `timeoutMs` passes (true: something arrived). Without handles (or in a
/// browser) it just sleeps. Servers call it between Polls; keep the timeout at or under the transports' timer
/// granularity (a few ms) so retransmissions and keepalives stay on time.
bool WaitReadable(std::span<const std::intptr_t> handles, int timeoutMs);

// ---- Planned backends (declared for the design; not implemented yet) ------------------------------
/// The medium loopback transports share: addresses are port numbers, time is simulated (Advance) so tests are
/// deterministic, and the link can be made bad on purpose (latency, jitter, loss of unreliable packets).
class LoopbackNetwork {
public:
    struct Conditions {
        float latencyMs = 0.0f;  ///< one way
        float jitterMs = 0.0f;   ///< + 0..jitter, so unreliable packets can arrive out of order (sequencing drops the old)
        float loss = 0.0f;       ///< 0..1, unreliable channels only (reliable ones are delayed, never lost)
    } conditions;
    void Advance(double ms) { m_nowMs += ms; }
    double Now() const { return m_nowMs; }

private:
    friend class LoopbackTransport;
    struct Endpoint;
    double m_nowMs = 0.0;
    std::uint64_t m_random = 0x9E3779B97F4A7C15ull;
    std::vector<Endpoint*> m_endpoints;
    float Random01();
};

/// In-process transport: endpoints on one LoopbackNetwork (tests, several local instances in one process).
class LoopbackTransport final : public INetTransport {
public:
    explicit LoopbackTransport(LoopbackNetwork& network);
    ~LoopbackTransport() override;
    bool Listen(std::uint16_t port, const TransportDesc& desc) override;
    PeerId Connect(const std::string& address, const TransportDesc& desc) override;
    void Disconnect(PeerId peer) override;
    bool Send(PeerId peer, std::uint8_t channel, std::span<const std::byte> bytes) override;
    void Broadcast(std::uint8_t channel, std::span<const std::byte> bytes) override;
    void Poll(std::vector<NetEvent>& out) override;
    TransportStats Stats(PeerId peer) const override;

private:
    LoopbackNetwork* m_network;
    LoopbackNetwork::Endpoint* m_self;
};
// WebSocketTransport (browser <-> server, and its native server side): macro/net/WebSocketTransport.hpp
/// Browser <-> browser (peer-to-peer): WebRTC data channels, ordered/reliable and unordered/unreliable.
class WebRtcTransport final : public INetTransport {
public:
    bool Listen(std::uint16_t port, const TransportDesc& desc) override; ///< waits for offers from the signalling server
    PeerId Connect(const std::string& address, const TransportDesc& desc) override;
    void Disconnect(PeerId peer) override;
    bool Send(PeerId peer, std::uint8_t channel, std::span<const std::byte> bytes) override;
    void Broadcast(std::uint8_t channel, std::span<const std::byte> bytes) override;
    void Poll(std::vector<NetEvent>& out) override;
    TransportStats Stats(PeerId peer) const override;
private:
    std::string m_signallingUrl;
};
} // namespace macro::net
