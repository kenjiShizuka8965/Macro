// Rendezvous + relay: a small self-hostable server (apps/tools/macro_relay) that players join by room name. It tells
// every member who else is in the room and how to reach them - each member's own addresses plus its *public* one as
// the server sees it (behind a NAT, that mapping is what lets two cone-NAT players hole-punch to each other) - and,
// being linked to every member through its MeshNode (node 0), it is the relay of last resort for pairs that cannot
// link directly and have no player relay in common (strict NATs on both ends). Not Steam-only: works for any
// launcher / itch.io build; Steam builds can use Steam's own relays instead.
//
//   server: PeerTransport t; t.Listen(port, RendezvousDesc()); MeshNode mesh(t, 0);
//           RendezvousServer server(t, mesh); loop { mesh.Update(now); server.Update(); t.Flush(); }
//   client: MeshNode mesh(t, 0xffff /* assigned on join */); RendezvousClient rv(t, mesh);
//           rv.Join("relay.example.org:47800#mcr:...", "room-42", "ada"); loop { mesh.Update(now); rv.Update(); }
//           rv.Joined() -> mesh.Send(member.id, bytes, ...): direct, through a player, or through the server.
//
// Wire (channel 2, reliable; Serialize.hpp): 'J' room, name, candidates, key, token | 'W' your id, your public address, members |
// 'N' member (joined) | 'L' id (left). member = id, identity, name, candidates ("ip:port").
#pragma once
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "macro/net/INetTransport.hpp"
#include "macro/net/Mesh.hpp"

namespace macro::net {

/// Channels a rendezvous transport needs: 0 reliable + 1 unreliable (the mesh), 2 reliable (the rendezvous).
TransportDesc RendezvousDesc(std::uint32_t maxPeers = 1024);

struct RendezvousMember {
    MeshNodeId id = 0;
    std::string identity, name;
    std::vector<std::string> candidates; ///< "ip:port" (own addresses, then the public one the server saw)
};

class RendezvousServer {
public:
    static constexpr std::uint8_t kChannel = 2;
    /// Sets up `mesh` (node 0) to relay for everyone, offering each member only its own room's members.
    RendezvousServer(INetTransport& transport, MeshNode& mesh);
    void Update(); ///< handles mesh.OtherEvents() (call after mesh.Update)
    bool SameRoom(MeshNodeId a, MeshNodeId b) const;
    /// Limits: joins past them are refused with a reason ('R'): a full room, too many rooms, a wrong room key.
    struct Limits {
        std::size_t maxPerRoom = 128, maxRooms = 4096;
        std::string accessToken; ///< non-empty: only clients that give it may join (a private server)
    } limits;
    std::size_t Rooms() const { return m_rooms.size(); }
    std::size_t Members() const { return m_members.size(); }

private:
    struct Member { PeerId peer; std::string room; RendezvousMember info; };
    void Send(PeerId peer, std::span<const std::byte> bytes);
    void Refuse(PeerId peer, const std::string& why);
    INetTransport& m_transport;
    MeshNode& m_mesh;
    MeshNodeId m_nextId = 1;
    std::vector<MeshNodeId> m_freeIds;       ///< ids of members who left (reused: a long-running server never runs out)
    std::map<std::string, std::string> m_keys; ///< room -> its key (set by whoever opened the room; empty: open)
    std::map<MeshNodeId, Member> m_members;
    std::map<std::uint32_t, MeshNodeId> m_byPeer;
    std::map<std::string, std::vector<MeshNodeId>> m_rooms;
};

class RendezvousClient {
public:
    RendezvousClient(INetTransport& transport, MeshNode& mesh);
    /// Connects to the server (address "host:port[#mcr:...]") and joins `room`. `candidates`: our own addresses
    /// ("ip:port", e.g. NetAddress::Local() at the transport's port); the server adds the public one it sees.
    /// `key`: the room's key - the first member's key becomes the room's, later joins must match it (empty: open).
    void Join(const std::string& server, std::string room, std::string name, std::vector<std::string> candidates = {}, std::string key = {});
    void Update(); ///< handles mesh.OtherEvents() (call after mesh.Update)
    void Leave();  ///< disconnects from the server (the others are told at once)
    bool Connecting() const { return m_server.IsValid() && !m_joined; } ///< (false and not Joined: lost - call Join again)
    bool Joined() const { return m_joined; }
    MeshNodeId Self() const { return m_self; }
    const std::string& PublicAddress() const { return m_public; } ///< how the server sees us
    const std::map<MeshNodeId, RendezvousMember>& Members() const { return m_members; }
    std::function<void(const RendezvousMember&)> onJoined, onLeft; ///< other members coming and going
    std::string accessToken; ///< the server's access token, when it has one (set before Join)
    std::function<void(const std::string& why)> onRefused; ///< the server turned the join down ("room full", "wrong room key")
    const std::string& Refused() const { return m_refused; } ///< the last refusal's reason (empty: none)

private:
    void Track(const RendezvousMember& m);
    INetTransport& m_transport;
    MeshNode& m_mesh;
    PeerId m_server{};
    std::string m_room, m_name, m_key, m_refused;
    std::vector<std::string> m_candidates;
    bool m_joined = false;
    MeshNodeId m_self = 0xffff;
    std::string m_public;
    std::map<MeshNodeId, RendezvousMember> m_members;
};

} // namespace macro::net
