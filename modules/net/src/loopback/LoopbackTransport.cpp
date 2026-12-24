// In-process transport over a simulated network (INetTransport.hpp): tests and several local instances.
// Reliable channels: delivered in order, delayed by latency (+jitter, never reordered). Unreliable-sequenced:
// may be lost or arrive late; a packet older than the newest one delivered on that channel is dropped.
#include <algorithm>
#include <charconv>
#include <deque>
#include <map>

#include "macro/net/INetTransport.hpp"

namespace macro::net {

struct LoopbackNetwork::Endpoint {
    struct Link {
        Endpoint* remote = nullptr;
        PeerId remoteId{};                          ///< how the remote endpoint calls us
        std::vector<std::uint64_t> sentSeq, lastSeq; ///< per channel: next to send / newest delivered (sequenced)
        double lastReliableAt = 0.0;                ///< reliable packets never overtake each other
        TransportStats stats;
    };
    struct Packet {
        double at = 0.0;
        std::uint64_t order = 0; ///< tie-break: send order
        NetEvent event;
        std::uint64_t seq = 0;
        std::vector<std::byte> bytes; ///< the message (event.payload points here once delivered by Poll)
    };
    LoopbackNetwork* network = nullptr;
    std::uint16_t port = 0; ///< listening port, 0 = not listening
    TransportDesc desc;
    std::map<std::uint32_t, Link> links; ///< by our PeerId
    std::uint32_t nextPeer = 1;
    std::deque<Packet> inbox;
    NetPayloadArena rx; ///< payloads handed out by the last Poll
    std::uint64_t nextOrder = 0;

    PeerId AddLink(Endpoint* remote, PeerId remoteId) {
        const PeerId id{nextPeer++};
        Link& l = links[id.value];
        l.remote = remote, l.remoteId = remoteId;
        l.sentSeq.assign(desc.channels.size(), 0), l.lastSeq.assign(desc.channels.size(), 0);
        return id;
    }
    void Deliver(Packet p) {
        p.order = nextOrder++;
        inbox.push_back(std::move(p));
    }
};

float LoopbackNetwork::Random01() { // splitmix64: deterministic per network
    std::uint64_t z = (m_random += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return float((z ^ (z >> 31)) >> 40) / float(1 << 24);
}

LoopbackTransport::LoopbackTransport(LoopbackNetwork& network) : m_network(&network), m_self(new LoopbackNetwork::Endpoint) {
    m_self->network = &network;
    network.m_endpoints.push_back(m_self);
}

LoopbackTransport::~LoopbackTransport() {
    std::vector<std::uint32_t> peers;
    for (const auto& [id, link] : m_self->links) { peers.push_back(id); }
    for (std::uint32_t id : peers) { Disconnect(PeerId{id}); }
    auto& eps = m_network->m_endpoints;
    eps.erase(std::remove(eps.begin(), eps.end(), m_self), eps.end());
    delete m_self;
}

bool LoopbackTransport::Listen(std::uint16_t port, const TransportDesc& desc) {
    if (port == 0) { return false; }
    for (const auto* e : m_network->m_endpoints) {
        if (e != m_self && e->port == port) { return false; } // taken
    }
    m_self->port = port, m_self->desc = desc;
    return true;
}

PeerId LoopbackTransport::Connect(const std::string& address, const TransportDesc& desc) {
    // "port" or "host:port" (the host is ignored: everything is local)
    const std::string_view portText = address.find(':') == std::string::npos ? std::string_view(address) : std::string_view(address).substr(address.rfind(':') + 1);
    unsigned port = 0;
    if (std::from_chars(portText.data(), portText.data() + portText.size(), port).ec != std::errc{} || port == 0 || port > 65535) { return {}; }
    LoopbackNetwork::Endpoint* server = nullptr;
    for (auto* e : m_network->m_endpoints) {
        if (e != m_self && e->port == port) { server = e; }
    }
    if (!server || server->links.size() >= server->desc.maxPeers) { return {}; }
    m_self->desc = desc;
    // Both sides learn of each other after the latency: Connected events, like a real handshake.
    const PeerId serverSide = server->AddLink(m_self, PeerId{m_self->nextPeer});
    const PeerId ours = m_self->AddLink(server, serverSide);
    const double at = m_network->m_nowMs + m_network->conditions.latencyMs;
    m_self->Deliver({at, 0, NetEvent{NetEvent::Type::Connected, ours, 0, {}}, 0});
    server->Deliver({at, 0, NetEvent{NetEvent::Type::Connected, serverSide, 0, {}}, 0});
    return ours;
}

void LoopbackTransport::Disconnect(PeerId peer) {
    const auto it = m_self->links.find(peer.value);
    if (it == m_self->links.end()) { return; }
    LoopbackNetwork::Endpoint* remote = it->second.remote;
    const PeerId remoteId = it->second.remoteId;
    m_self->links.erase(it);
    if (remote) {
        remote->links.erase(remoteId.value);
        remote->Deliver({m_network->m_nowMs + m_network->conditions.latencyMs, 0, NetEvent{NetEvent::Type::Disconnected, remoteId, 0, {}}, 0});
    }
    m_self->Deliver({m_network->m_nowMs, 0, NetEvent{NetEvent::Type::Disconnected, peer, 0, {}}, 0});
}

bool LoopbackTransport::Send(PeerId peer, std::uint8_t channel, std::span<const std::byte> bytes) {
    const auto it = m_self->links.find(peer.value);
    if (it == m_self->links.end() || channel >= m_self->desc.channels.size() || bytes.size() > m_self->desc.maxMessageBytes) { return false; }
    auto& link = it->second;
    const LoopbackNetwork::Conditions& c = m_network->conditions;
    link.stats.bytesSent += bytes.size();
    const bool reliable = m_self->desc.channels[channel].delivery == Delivery::Reliable;
    const std::uint64_t seq = ++link.sentSeq[channel];
    if (!reliable && m_network->Random01() < c.loss) { return true; } // lost on the way (still "sent")
    double at = m_network->m_nowMs + c.latencyMs + c.jitterMs * m_network->Random01();
    if (reliable) { at = std::max(at, link.lastReliableAt), link.lastReliableAt = at; }
    NetEvent e{NetEvent::Type::Message, link.remoteId, channel, {}};
    link.remote->Deliver({at, 0, std::move(e), seq, std::vector<std::byte>(bytes.begin(), bytes.end())});
    return true;
}

void LoopbackTransport::Broadcast(std::uint8_t channel, std::span<const std::byte> bytes) {
    for (const auto& [id, link] : m_self->links) { Send(PeerId{id}, channel, bytes); }
}

void LoopbackTransport::Poll(std::vector<NetEvent>& out) {
    auto& inbox = m_self->inbox;
    m_self->rx.Reset();
    std::stable_sort(inbox.begin(), inbox.end(), [](const auto& a, const auto& b) { return a.at != b.at ? a.at < b.at : a.order < b.order; });
    while (!inbox.empty() && inbox.front().at <= m_network->m_nowMs) {
        auto p = std::move(inbox.front());
        inbox.pop_front();
        NetEvent& e = p.event;
        if (e.type == NetEvent::Type::Message) {
            const auto it = m_self->links.find(e.peer.value);
            if (it == m_self->links.end()) { continue; } // from a peer that has gone
            auto& link = it->second;
            e.payload = m_self->rx.Copy(p.bytes);
            link.stats.bytesReceived += e.payload.size();
            if (e.channel < m_self->desc.channels.size() && m_self->desc.channels[e.channel].delivery == Delivery::UnreliableSequenced) {
                if (p.seq <= link.lastSeq[e.channel]) { continue; } // older than one already delivered
                link.lastSeq[e.channel] = p.seq;
            }
        }
        out.push_back(std::move(e));
    }
}

TransportStats LoopbackTransport::Stats(PeerId peer) const {
    const auto it = m_self->links.find(peer.value);
    if (it == m_self->links.end()) { return {}; }
    TransportStats s = it->second.stats;
    s.roundTripMs = 2.0f * m_network->conditions.latencyMs + m_network->conditions.jitterMs;
    s.packetLoss = m_network->conditions.loss;
    return s;
}

} // namespace macro::net
