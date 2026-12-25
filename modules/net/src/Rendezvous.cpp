#include "macro/net/Rendezvous.hpp"
#include <algorithm>
#include "macro/net/Serialize.hpp"

namespace macro::net {
namespace {
void WriteMember(BitWriter& w, const RendezvousMember& m) {
    w.VarUint(m.id), w.String(m.identity), w.String(m.name), w.VarUint(m.candidates.size());
    for (const std::string& c : m.candidates) { w.String(c); }
}
bool ReadMember(BitReader& r, RendezvousMember& m) {
    m.id = MeshNodeId(r.VarUint()), m.identity = r.String(128), m.name = r.String(256);
    const std::uint64_t n = r.VarUint();
    if (n > 32) { return false; }
    m.candidates.clear();
    for (std::uint64_t i = 0; i < n; ++i) { m.candidates.push_back(r.String(128)); }
    return r.Ok();
}
}

TransportDesc RendezvousDesc(std::uint32_t maxPeers) {
    TransportDesc d;
    d.channels = {{Delivery::Reliable}, {Delivery::Unreliable}, {Delivery::Reliable, 1, 1}};
    d.maxPeers = maxPeers, d.maxMessageBytes = 256 * 1024;
    return d;
}

// ------------------------------------------------------------------------------------------------- server
RendezvousServer::RendezvousServer(INetTransport& transport, MeshNode& mesh) : m_transport(transport), m_mesh(mesh) {
    MeshOptions& o = m_mesh.Options();
    o.relay = true, o.relayBudgetKbps = 0, o.hello = false;
    o.interested = [this](MeshNodeId viewer, MeshNodeId target) { return SameRoom(viewer, target); };
}

bool RendezvousServer::SameRoom(MeshNodeId a, MeshNodeId b) const {
    const auto x = m_members.find(a), y = m_members.find(b);
    return x != m_members.end() && y != m_members.end() && x->second.room == y->second.room;
}

void RendezvousServer::Send(PeerId peer, std::span<const std::byte> bytes) { m_transport.Send(peer, kChannel, bytes); }

namespace {
/// Compares secrets in time that depends only on their lengths (no early exit to time a guess by).
bool SameSecret(std::string_view a, std::string_view b) {
    unsigned diff = unsigned(a.size() != b.size());
    for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) { diff |= unsigned(std::uint8_t(a[i]) ^ std::uint8_t(b[i])); }
    return diff == 0;
}
} // namespace

void RendezvousServer::Refuse(PeerId peer, const std::string& why) {
    BitWriter w;
    w.Bits('R', 8), w.String(why);
    Send(peer, w.Bytes());
}

void RendezvousServer::Update() {
    for (const NetEvent& e : m_mesh.OtherEvents()) {
        if (e.type == NetEvent::Type::Disconnected) {
            const auto it = m_byPeer.find(e.peer.value);
            if (it == m_byPeer.end()) { continue; }
            const MeshNodeId id = it->second;
            m_byPeer.erase(it);
            const std::string room = m_members[id].room;
            m_members.erase(id);
            m_freeIds.push_back(id);
            auto& list = m_rooms[room];
            std::erase(list, id);
            BitWriter w;
            w.Bits('L', 8), w.VarUint(id);
            for (MeshNodeId other : list) { Send(m_members[other].peer, w.Bytes()); }
            if (list.empty()) { m_rooms.erase(room), m_keys.erase(room); }
            continue;
        }
        if (e.type != NetEvent::Type::Message || e.channel != kChannel || e.payload.empty() || char(e.payload[0]) != 'J') { continue; }
        if (m_byPeer.count(e.peer.value)) { continue; } // (one room per connection)
        BitReader r(e.payload);
        r.Bits(8);
        Member m;
        m.peer = e.peer, m.room = r.String(128);
        m.info.name = r.String(256);
        const std::uint64_t n = r.VarUint();
        for (std::uint64_t i = 0; i < n && i < 16; ++i) { m.info.candidates.push_back(r.String(128)); }
        const std::string key = r.Remaining() >= 8 ? r.String(256) : std::string(); // (older clients send none)
        const std::string token = r.Remaining() >= 8 ? r.String(256) : std::string();
        if (!r.Ok() || m.room.empty()) { continue; }
        if (!limits.accessToken.empty() && !SameSecret(token, limits.accessToken)) { Refuse(e.peer, "this server needs an access token"); continue; }
        const auto existing = m_rooms.find(m.room);
        if (existing == m_rooms.end() && m_rooms.size() >= limits.maxRooms) { Refuse(e.peer, "too many rooms on this server"); continue; }
        if (existing != m_rooms.end() && existing->second.size() >= limits.maxPerRoom) { Refuse(e.peer, "room full"); continue; }
        if (existing != m_rooms.end() && !SameSecret(m_keys[m.room], key)) { Refuse(e.peer, "wrong room key"); continue; }
        if (m_freeIds.empty() && m_nextId == 0xffff) { Refuse(e.peer, "server full"); continue; }
        // what the server sees is the public address (a NAT's mapping): offered after the member's own ones
        // The address we see it at is a candidate too - unless it has no key (a browser over WebSocket: nobody can
        // dial it, so others go through us from the start instead of punching at a TCP port).
        const std::string seen = m_transport.PeerIdentity(e.peer).empty() ? std::string() : m_transport.PeerAddress(e.peer);
        if (!seen.empty() && std::find(m.info.candidates.begin(), m.info.candidates.end(), seen) == m.info.candidates.end()) { m.info.candidates.push_back(seen); }
        if (!m_freeIds.empty()) { m.info.id = m_freeIds.back(), m_freeIds.pop_back(); } else { m.info.id = m_nextId++; }
        m.info.identity = m_transport.PeerIdentity(e.peer);
        if (existing == m_rooms.end()) { m_keys[m.room] = key; } // (the room's first member sets its key)
        auto& list = m_rooms[m.room];
        BitWriter welcome;
        welcome.Bits('W', 8), welcome.VarUint(m.info.id), welcome.String(seen), welcome.VarUint(list.size());
        for (MeshNodeId other : list) { WriteMember(welcome, m_members[other].info); }
        Send(e.peer, welcome.Bytes());
        BitWriter joined;
        joined.Bits('N', 8), WriteMember(joined, m.info);
        for (MeshNodeId other : list) { Send(m_members[other].peer, joined.Bytes()); }
        list.push_back(m.info.id);
        m_byPeer[e.peer.value] = m.info.id;
        m_mesh.Adopt(e.peer, m.info.id); // (this connection is also the member's link to the relay)
        m_members[m.info.id] = std::move(m);
        std::vector<MeshNodeId> all;
        for (const auto& [id, mem] : m_members) { all.push_back(id); }
        m_mesh.SetInterest(all);
    }
    m_mesh.OtherEvents().clear();
}

// ------------------------------------------------------------------------------------------------- client
RendezvousClient::RendezvousClient(INetTransport& transport, MeshNode& mesh) : m_transport(transport), m_mesh(mesh) {}

void RendezvousClient::Join(const std::string& server, std::string room, std::string name, std::vector<std::string> candidates, std::string key) {
    m_room = std::move(room), m_name = std::move(name), m_candidates = std::move(candidates), m_key = std::move(key), m_refused.clear();
    m_server = m_transport.Connect(server, RendezvousDesc());
}

void RendezvousClient::Leave() {
    if (m_server.IsValid()) { m_transport.Disconnect(m_server); }
    m_joined = false;
}

void RendezvousClient::Track(const RendezvousMember& m) {
    m_members[m.id] = m;
    MeshEntry e;
    e.id = m.id;
    for (const std::string& c : m.candidates) { e.candidates.push_back(c + "#" + m.identity); } // (pinned: only that key answers)
    m_mesh.AddEntry(std::move(e));
    std::vector<MeshNodeId> all;
    for (const auto& [id, mem] : m_members) { all.push_back(id); }
    m_mesh.SetInterest(all);
}

void RendezvousClient::Update() {
    for (const NetEvent& e : m_mesh.OtherEvents()) {
        if (e.peer != m_server) { continue; }
        if (e.type == NetEvent::Type::Connected) {
            BitWriter w;
            w.Bits('J', 8), w.String(m_room), w.String(m_name), w.VarUint(m_candidates.size());
            for (const std::string& c : m_candidates) { w.String(c); }
            w.String(m_key), w.String(accessToken);
            m_transport.Send(m_server, RendezvousServer::kChannel, w.Bytes());
        } else if (e.type == NetEvent::Type::Disconnected) { // the server went (restart, network): forget the room
            m_joined = false, m_server = {};
            for (const auto& [id, member] : m_members) { m_mesh.RemoveEntry(id); }
            m_members.clear();
            m_mesh.SetInterest({});
        } else if (e.type == NetEvent::Type::Message && e.channel == RendezvousServer::kChannel && !e.payload.empty()) {
            BitReader r(e.payload);
            const char type = char(r.Bits(8));
            if (type == 'W') {
                m_self = MeshNodeId(r.VarUint()), m_public = r.String(128);
                const std::uint64_t n = r.VarUint();
                m_mesh.SetSelf(m_self);
                m_mesh.Adopt(m_server, 0); // (the server is node 0: our relay of last resort)
                for (std::uint64_t i = 0; i < n && r.Ok(); ++i) {
                    RendezvousMember m;
                    if (ReadMember(r, m)) { Track(m); }
                }
                m_joined = r.Ok();
            } else if (type == 'R') {
                m_refused = r.String(256);
                if (onRefused) { onRefused(m_refused); }
            } else if (type == 'N') {
                RendezvousMember m;
                if (ReadMember(r, m)) { Track(m); if (onJoined) { onJoined(m); } }
            } else if (type == 'L') {
                const MeshNodeId id = MeshNodeId(r.VarUint());
                const auto it = m_members.find(id);
                if (it != m_members.end()) {
                    const RendezvousMember gone = it->second;
                    m_members.erase(it);
                    m_mesh.RemoveEntry(id);
                    std::vector<MeshNodeId> all;
                    for (const auto& [mid, mem] : m_members) { all.push_back(mid); }
                    m_mesh.SetInterest(all);
                    if (onLeft) { onLeft(gone); }
                }
            }
        }
    }
    m_mesh.OtherEvents().clear();
}

} // namespace macro::net
