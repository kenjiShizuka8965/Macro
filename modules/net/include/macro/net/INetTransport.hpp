#pragma once
// Networking, layer 1: moving bytes between peers. Backends: Loopback, ENet (the rest below is declared only).
// Being redesigned for P2P + Steam: docs/design/Networking-P2P.md.
//
// A transport only knows peers, channels and byte messages. It does not know about entities, the
// game or who is in charge; that is Session (topology) and Replication (ECS state). Planned backends:
//   LoopbackTransport  - in-process pairs; tests and several local instances in one process
//   ENetTransport      - UDP with reliable/unreliable channels (desktop)
//   WebSocketTransport - browser <-> server (centralised)
//   WebRtcTransport    - browser <-> browser data channels (peer-to-peer, via the page's JavaScript)
// Like every backend, the third-party library stays inside its .cpp file (NFR-02).
#include <cstdint>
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
    Reliable,           ///< arrives, in order (events, joins, RPCs)
    UnreliableSequenced ///< may be lost; older packets are dropped (snapshots, input streams)
};

struct ChannelDesc {
    Delivery delivery = Delivery::Reliable;
};

struct TransportDesc {
    std::vector<ChannelDesc> channels{{Delivery::Reliable}, {Delivery::UnreliableSequenced}};
    std::uint32_t maxPeers = 8;
    std::uint32_t maxMessageBytes = 64 * 1024; ///< larger messages are refused, not fragmented silently
};

struct NetEvent {
    enum class Type : std::uint8_t { Connected, Disconnected, Message } type = Type::Message;
    PeerId peer{};
    std::uint8_t channel = 0;
    std::vector<std::byte> payload; ///< Message only
};

struct TransportStats {
    float roundTripMs = 0.0f;
    float packetLoss = 0.0f; ///< 0..1
    std::uint64_t bytesSent = 0, bytesReceived = 0;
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
    /// frame by the net module, so events are handled at a defined point of the frame.
    virtual void Poll(std::vector<NetEvent>& out) = 0;
    virtual TransportStats Stats(PeerId peer) const = 0;
};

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
/// UDP through ENet (reliable + unreliable-sequenced channels); desktop.
class EnetTransport final : public INetTransport {
public:
    EnetTransport() = default;
    ~EnetTransport() override;
    bool Listen(std::uint16_t port, const TransportDesc& desc) override;
    PeerId Connect(const std::string& address, const TransportDesc& desc) override;
    void Disconnect(PeerId peer) override;
    bool Send(PeerId peer, std::uint8_t channel, std::span<const std::byte> bytes) override;
    void Broadcast(std::uint8_t channel, std::span<const std::byte> bytes) override;
    void Poll(std::vector<NetEvent>& out) override;
    TransportStats Stats(PeerId peer) const override;
private:
    void* m_host = nullptr; ///< ENetHost*, kept opaque (NFR-02)
};
/// Browser <-> server (centralised); the page's WebSocket through imported JavaScript functions.
class WebSocketTransport final : public INetTransport {
public:
    bool Listen(std::uint16_t port, const TransportDesc& desc) override; ///< always false in a browser
    PeerId Connect(const std::string& address, const TransportDesc& desc) override;
    void Disconnect(PeerId peer) override;
    bool Send(PeerId peer, std::uint8_t channel, std::span<const std::byte> bytes) override;
    void Broadcast(std::uint8_t channel, std::span<const std::byte> bytes) override;
    void Poll(std::vector<NetEvent>& out) override;
    TransportStats Stats(PeerId peer) const override;
private:
    int m_socket = -1; ///< handle owned by the page
};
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
