// UDP transport through ENet (vendor/enet, MIT): reliable and unreliable-sequenced channels, connection handshake,
// round-trip time and packet loss per peer. Desktop builds (the web uses WebSocket / WebRTC transports).
#include "macro/net/INetTransport.hpp"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <mutex>
#include <string>
#include <unordered_map>

#include "enet/enet.h"

namespace macro::net {

namespace {
std::once_flag g_init;
bool g_ready = false;
bool Init() {
    std::call_once(g_init, [] { g_ready = enet_initialize() == 0; });
    return g_ready;
}
struct State {
    ENetHost* host = nullptr;
    TransportDesc desc;
    std::uint32_t nextId = 1;
    std::unordered_map<std::uint32_t, ENetPeer*> peers;
};
State& S(void* p) { return *static_cast<State*>(p); }
} // namespace

EnetTransport::~EnetTransport() {
    if (!m_host) { return; }
    State& s = S(m_host);
    if (s.host) {
        for (auto& [id, peer] : s.peers) { enet_peer_disconnect_now(peer, 0); }
        enet_host_flush(s.host);
        enet_host_destroy(s.host);
    }
    delete &s;
}

static bool Create(void*& handle, const ENetAddress* address, const TransportDesc& desc) {
    if (!Init()) { return false; }
    if (!handle) { handle = new State; }
    State& s = S(handle);
    if (s.host) { return false; } // (one host per transport)
    s.desc = desc;
    s.host = enet_host_create(address, std::max<std::uint32_t>(desc.maxPeers, 1), std::max<std::size_t>(desc.channels.size(), 1), 0, 0);
    return s.host != nullptr;
}

bool EnetTransport::Listen(std::uint16_t port, const TransportDesc& desc) {
    ENetAddress address{};
    address.host = ENET_HOST_ANY, address.port = port;
    return Create(m_host, &address, desc);
}

PeerId EnetTransport::Connect(const std::string& address, const TransportDesc& desc) {
    if (!m_host || !S(m_host).host) {
        if (!Create(m_host, nullptr, desc)) { return {}; }
    }
    State& s = S(m_host);
    std::string host = address;
    std::uint16_t port = 27015;
    if (const std::size_t colon = address.rfind(':'); colon != std::string::npos && address.find(']') == std::string::npos) {
        host = address.substr(0, colon), port = std::uint16_t(std::strtoul(address.c_str() + colon + 1, nullptr, 10));
    }
    ENetAddress a{};
    a.port = port;
    if (enet_address_set_host(&a, host.c_str()) != 0) { return {}; }
    ENetPeer* peer = enet_host_connect(s.host, &a, std::max<std::size_t>(s.desc.channels.size(), 1), 0);
    if (!peer) { return {}; }
    const std::uint32_t id = s.nextId++;
    peer->data = reinterpret_cast<void*>(std::uintptr_t(id));
    s.peers[id] = peer;
    return PeerId{id};
}

void EnetTransport::Disconnect(PeerId peer) {
    if (!m_host) { return; }
    State& s = S(m_host);
    if (auto it = s.peers.find(peer.value); it != s.peers.end()) { enet_peer_disconnect(it->second, 0); }
}

static ENetPacket* Packet(const State& s, std::uint8_t channel, std::span<const std::byte> bytes) {
    if (channel >= s.desc.channels.size() || bytes.size() > s.desc.maxMessageBytes) { return nullptr; }
    const bool reliable = s.desc.channels[channel].delivery == Delivery::Reliable;
    return enet_packet_create(bytes.data(), bytes.size(), reliable ? ENET_PACKET_FLAG_RELIABLE : 0); // 0 = unreliable, sequenced
}

bool EnetTransport::Send(PeerId peer, std::uint8_t channel, std::span<const std::byte> bytes) {
    if (!m_host) { return false; }
    State& s = S(m_host);
    const auto it = s.peers.find(peer.value);
    if (it == s.peers.end()) { return false; }
    ENetPacket* p = Packet(s, channel, bytes);
    if (!p) { return false; }
    if (enet_peer_send(it->second, channel, p) != 0) { enet_packet_destroy(p); return false; }
    return true;
}

void EnetTransport::Broadcast(std::uint8_t channel, std::span<const std::byte> bytes) {
    if (!m_host || !S(m_host).host) { return; }
    if (ENetPacket* p = Packet(S(m_host), channel, bytes)) { enet_host_broadcast(S(m_host).host, channel, p); }
}

void EnetTransport::Poll(std::vector<NetEvent>& out) {
    if (!m_host || !S(m_host).host) { return; }
    State& s = S(m_host);
    ENetEvent e;
    while (enet_host_service(s.host, &e, 0) > 0) {
        NetEvent ev;
        switch (e.type) {
        case ENET_EVENT_TYPE_CONNECT: {
            std::uint32_t id = std::uint32_t(reinterpret_cast<std::uintptr_t>(e.peer->data));
            if (!id) { id = s.nextId++, e.peer->data = reinterpret_cast<void*>(std::uintptr_t(id)), s.peers[id] = e.peer; } // (an incoming peer)
            ev.type = NetEvent::Type::Connected, ev.peer = PeerId{id};
            out.push_back(std::move(ev));
            break;
        }
        case ENET_EVENT_TYPE_DISCONNECT: {
            const std::uint32_t id = std::uint32_t(reinterpret_cast<std::uintptr_t>(e.peer->data));
            s.peers.erase(id), e.peer->data = nullptr;
            ev.type = NetEvent::Type::Disconnected, ev.peer = PeerId{id};
            out.push_back(std::move(ev));
            break;
        }
        case ENET_EVENT_TYPE_RECEIVE:
            ev.type = NetEvent::Type::Message, ev.peer = PeerId{std::uint32_t(reinterpret_cast<std::uintptr_t>(e.peer->data))}, ev.channel = e.channelID;
            ev.payload.assign(reinterpret_cast<const std::byte*>(e.packet->data), reinterpret_cast<const std::byte*>(e.packet->data) + e.packet->dataLength);
            enet_packet_destroy(e.packet);
            out.push_back(std::move(ev));
            break;
        default: break;
        }
    }
}

TransportStats EnetTransport::Stats(PeerId peer) const {
    TransportStats t;
    if (!m_host) { return t; }
    const State& s = S(m_host);
    if (const auto it = s.peers.find(peer.value); it != s.peers.end()) {
        t.roundTripMs = float(it->second->roundTripTime);
        t.packetLoss = float(it->second->packetLoss) / float(ENET_PEER_PACKET_LOSS_SCALE);
        t.bytesSent = it->second->outgoingDataTotal, t.bytesReceived = it->second->incomingDataTotal;
    }
    return t;
}

} // namespace macro::net
