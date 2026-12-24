// WebSocket transport (RFC 6455): browsers reach a server over it, since pages cannot send UDP. One class, two
// backends: in the browser it drives the page's WebSocket objects (apps/web/macro_web.js: ws_*); natively it
// is a small non-blocking TCP implementation, both ends - Listen() serves ws:// (macro_relay, a hosting app) and
// Connect() dials ws://host:port/path (tests, native tools).
//
// Each WebSocket binary message carries one transport message: [channel byte][payload]. TCP delivers everything in
// order, so every channel is reliable here (voice's jitter buffer copes; a lost Wi-Fi packet stalls the stream
// briefly instead of dropping a frame). Natively Connect also dials wss:// through the operating system's TLS
// (net/src/tls: OpenSSL / SChannel / Secure Transport); Listen serves plain ws:// - put a TLS front before it
// (the page must be https for the microphone anyway; tools/web/serve_https.py).
#pragma once
#include <memory>
#include "macro/net/INetTransport.hpp"

namespace macro::net {

class WebSocketTransport final : public INetTransport {
public:
    WebSocketTransport();
    ~WebSocketTransport() override;
    /// ws:// on TCP `port` (0: any; LocalPort() says which). Always false in a browser.
    bool Listen(std::uint16_t port, const TransportDesc& desc) override;
    /// "ws://host[:port]/path", "wss://host[:port]/path" (TLS, checked against the system's trust store + extraCaPem),
    /// "host:port" (path "/"); in a browser also a path relative to the page.
    PeerId Connect(const std::string& address, const TransportDesc& desc) override;
    void Disconnect(PeerId peer) override;
    bool Send(PeerId peer, std::uint8_t channel, std::span<const std::byte> bytes) override;
    void Broadcast(std::uint8_t channel, std::span<const std::byte> bytes) override;
    void Poll(std::vector<NetEvent>& out) override;
    TransportStats Stats(PeerId peer) const override;
    std::string PeerAddress(PeerId peer) const override;
    void WaitHandles(std::vector<std::intptr_t>& out) const override;
    std::uint16_t LocalPort() const;
    std::string extraCaPem; ///< wss://: also trust these PEM certificates (a private server, tests)
    /// Plain RFC 6455 messages, for servers that are not ours (chat services, APIs): no channel byte, no keepalive of
    /// our own; received messages come on channel 0 (text) or 1 (binary), Send's channel 0 sends text, else binary.
    /// Native builds; set before Listen / Connect.
    bool raw = false;

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};

/// Several transports as one (a relay serving UDP peers and browsers in the same rooms): Listen / Poll / Send go to
/// the transport a peer came from; Connect picks by address ("ws://" -> the WebSocket one, else the first).
/// PeerIds are remapped (transport index in the top 4 bits), so the parts' ids never collide.
class MultiTransport final : public INetTransport {
public:
    /// Not owned. `parts[0]` is the default for Connect.
    explicit MultiTransport(std::vector<INetTransport*> parts) : m_parts(std::move(parts)) {}
    bool Listen(std::uint16_t port, const TransportDesc& desc) override; ///< every part on `port` (each its own protocol)
    PeerId Connect(const std::string& address, const TransportDesc& desc) override;
    void Disconnect(PeerId peer) override;
    bool Send(PeerId peer, std::uint8_t channel, std::span<const std::byte> bytes) override;
    void Broadcast(std::uint8_t channel, std::span<const std::byte> bytes) override;
    void Poll(std::vector<NetEvent>& out) override;
    TransportStats Stats(PeerId peer) const override;
    std::string PeerIdentity(PeerId peer) const override;
    std::string PeerAddress(PeerId peer) const override;
    std::string LocalIdentity() const override { return m_parts.empty() ? std::string() : m_parts[0]->LocalIdentity(); }
    void WaitHandles(std::vector<std::intptr_t>& out) const override { for (const INetTransport* t : m_parts) { t->WaitHandles(out); } }

private:
    static constexpr int kShift = 28;
    PeerId Outer(std::size_t part, PeerId inner) const { return PeerId{inner.value | std::uint32_t(part) << kShift}; }
    std::pair<INetTransport*, PeerId> Inner(PeerId outer) const {
        const std::size_t part = outer.value >> kShift;
        if (part >= m_parts.size()) { return {nullptr, PeerId{}}; }
        return {m_parts[part], PeerId{outer.value & ((1u << kShift) - 1)}};
    }
    std::vector<INetTransport*> m_parts;
    std::vector<NetEvent> m_scratch;
};

} // namespace macro::net
