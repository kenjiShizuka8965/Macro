#pragma once
// Our own transport (docs/design/Networking-P2P.md section 7): encrypted, connection-oriented messages over UDP for
// both client-server and peer-to-peer, up to 1024 connections on one socket.
//
//   auto t = std::make_unique<PeerTransport>();       // a real UDP socket (or PeerTransport(simulated socket) in tests)
//   t->Listen(27015, desc);                            // accept connections (every peer in a mesh listens)
//   PeerId host = t->Connect("192.168.1.20:27015", desc);  // or "host.example:27015" (looked up without blocking)
//   t->Send(host, 0, bytes);  t->Poll(events);         // once a frame
//
// Per connection: an X25519 handshake with a stateless cookie (no state for spoofed addresses), XChaCha20-Poly1305 on
// every packet (the packet number is the nonce; replays are dropped), acks with a 64-packet bitmap, reliable ordered
// messages per channel up to 16 MB (fragmented), unreliable / sequenced ones, lanes by priority and weight, NewReno
// congestion control, keepalive and a timeout. Identity: the static key's fingerprint ("mcr:..."), which an invite
// code can pin (Connect with "...#mcr:..." refuses any other host).
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include "macro/net/Datagram.hpp"
#include "macro/net/INetTransport.hpp"

namespace macro::net {

struct PeerTransportOptions {
    double timeoutMs = 10000;     ///< no packet from a peer for this long: disconnected
    double keepaliveMs = 1000;    ///< idle: a ping this often (keeps NAT mappings open too)
    std::size_t mtu = 1200;       ///< starting datagram size (safe on every IPv6 path)
    /// Path MTU probing (RFC 8899 style): padded probes at 1280 / 1400 / maxMtu; an acknowledged one raises the
    /// connection's datagram size (bigger fragments, fewer packets). Probes never count as congestion.
    bool mtuProbing = true;
    std::size_t maxMtu = 1452;    ///< 1500 Ethernet - 40 IPv6 - 8 UDP
    std::array<std::uint8_t, 32> secretKey{}; ///< static X25519 key (identity); zero: a fresh random one
};

class PeerTransport final : public INetTransport {
public:
    explicit PeerTransport(std::unique_ptr<IDatagramSocket> socket = nullptr, PeerTransportOptions options = {}); ///< null: UDP
    ~PeerTransport() override;
    bool Listen(std::uint16_t port, const TransportDesc& desc) override;
    PeerId Connect(const std::string& address, const TransportDesc& desc) override;
    void Disconnect(PeerId peer) override;
    bool Send(PeerId peer, std::uint8_t channel, std::span<const std::byte> bytes) override;
    void Broadcast(std::uint8_t channel, std::span<const std::byte> bytes) override;
    void Poll(std::vector<NetEvent>& out) override;
    TransportStats Stats(PeerId peer) const override;
    std::string PeerIdentity(PeerId peer) const override;
    std::string PeerAddress(PeerId peer) const override;
    std::string LocalIdentity() const override;
    std::size_t PathMtu(PeerId peer) const; ///< a connection's datagram size now (after probing; 0: unknown peer)
    void WaitHandles(std::vector<std::intptr_t>& out) const override {
        if (const std::intptr_t h = m_socket ? m_socket->WaitHandle() : -1; h != -1) { out.push_back(h); }
    }
    std::uint16_t LocalPort() const;
    /// Sends what is queued now (Poll does it too).
    void Flush();
    /// Hole punching: one tiny datagram to an address we expect a connection from, so our NAT lets its Hello in
    /// (the other side's handshake does the rest). Ignored by whoever receives it.
    void Punch(const std::string& address);
    /// Fuzzing: decrypted frames from a connected peer, straight into the frame parser (a hostile but authenticated peer).
    void FuzzFrames(std::span<const std::byte> plain);

    struct Connection; // (PeerTransport.cpp)
private:
    void Receive(const Datagram& d);
    void Handshake(const Datagram& d, std::uint8_t type);
    void HandleFrames(Connection& c, std::span<const std::byte> plain, double now);
    void Service(Connection& c, double now);
    void SendMtuProbe(Connection& c, double now);
    void SendPackets(Connection& c, double now);
    void Close(Connection& c, std::string reason, bool tellPeer);
    bool EnsureSocket(std::uint16_t port);
    Connection* Find(PeerId peer) const;

    std::unique_ptr<IDatagramSocket> m_socket;
    PeerTransportOptions m_options;
    TransportDesc m_desc;
    bool m_listening = false;
    std::array<std::uint8_t, 32> m_secret{}, m_public{}, m_cookieKey{};
    std::uint32_t m_nextPeer = 1;
    std::unordered_map<std::uint32_t, std::unique_ptr<Connection>> m_byPeer;       ///< PeerId -> connection
    std::unordered_map<std::uint32_t, Connection*> m_byLocalId;                   ///< our connection id -> connection
    std::unordered_map<NetAddress, Connection*, NetAddressHash> m_pendingByAddress; ///< handshakes in flight (client side)
    NetPayloadArena m_rx; ///< message bytes handed out by Poll (valid until the next one)
    std::vector<NetEvent> m_events;
    std::vector<Datagram> m_datagrams;
    std::vector<std::byte> m_packet;
    std::vector<std::byte> m_sendPlain, m_recvPlain; ///< (reused: no allocation per packet)
    std::vector<std::size_t> m_order;
    std::vector<std::byte> m_batch;  ///< encrypted packets for one address, back to back (sent in one call: GSO)
    std::size_t m_batchSegment = 0;
    /// Flush: every connection's runs collected here, then handed to the socket in one SendMany (sendmmsg)
    struct OutRecord { NetAddress local, to; std::size_t offset, size, segment; };
    std::vector<std::byte> m_outBytes;
    std::vector<OutRecord> m_outRecords;
    std::vector<IDatagramSocket::OutRun> m_outRuns;
    bool m_deferSends = false;
    void EmitBatch(const NetAddress& local, const NetAddress& to);
    std::uint64_t m_random;
    std::uint32_t Random32();
};

} // namespace macro::net
