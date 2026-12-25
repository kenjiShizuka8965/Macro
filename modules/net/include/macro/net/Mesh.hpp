// Networking, layer 3 for peer-to-peer: a mesh of direct links with one-hop relays, over any INetTransport.
//
// Each node knows the directory (every node's id and address, from a rendezvous server, an invite or a LAN
// beacon) and its interest set (the nodes the game needs it to talk to: everyone in a small room, the ~45 nearest
// in a big proximity game). It keeps a direct link to each node of interest. When a direct link cannot be made (two
// strict NATs) or is clearly worse than going through a neighbour (the internet's routes are not shortest paths),
// traffic goes through a relay: a neighbour linked to both ends, chosen by measured round trips.
//
//   MeshNode node(transport, myId, options);
//   node.SetDirectory(entries);            // who exists and where (MeshEntry: id, address)
//   node.SetInterest({3, 7, 12});          // who I talk to (the game decides; changes as players move)
//   each frame: node.Update(nowMs); node.Send(7, bytes, false); for (auto& m : node.Received()) ...
//
// How links are made: the lower id dials, the higher id hole-punches towards it (Punch callback, optional) so a
// cone NAT lets the Hello in. Every 2 s each node tells each neighbour which of the nodes that neighbour needs it is
// linked to, and how far (round trip). A node picks, per destination, the direct link or the relay with the lowest
// round trip through it (rtt to the relay + the relay's rtt to the destination + a load penalty), with hysteresis.
// Relays forward only traffic that came straight from its source, so routes are at most one hop and cannot loop.
//
// Wire (inside the transport's encrypted messages; channel 0 reliable, channel 1 unreliable):
//   'H' u16 node                                   hello: who this link is
//   'A' u16 forwardKbps, u16 budgetKbps (0: unlimited), u16 n, n x (u16 node, u8 rtt/2 ms)   advert: links I can relay to
//   'D' u16 src, u16 dst, payload                  data (to dst; through a relay when dst is not this link's node)
#pragma once
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>
#include "macro/net/INetTransport.hpp"

namespace macro::net {

using MeshNodeId = std::uint16_t;

struct MeshEntry {
    MeshNodeId id = 0;
    std::string address;                 ///< what INetTransport::Connect takes
    std::vector<std::string> candidates; ///< several ways to reach it (local addresses, the public one a rendezvous saw):
                                         ///< all dialled at once, the first to connect wins. Empty: just `address`.
};

struct MeshOptions {
    bool relay = true;            ///< route around missing / bad links through neighbours
    bool hello = true;            ///< introduce ourselves on new connections (a rendezvous server does not: it adopts them)
    bool direct = true;           ///< false: no direct links to other players at all - everything through relays
                                  ///< (a rendezvous server). Hides our address from other players; also a test mode.
    double advertMs = 2000;       ///< how often neighbours hear which links this node can relay to
    double routeMs = 1000;        ///< how often routes are re-chosen
    double punchMs = 500;         ///< hole-punch interval while a link is missing
    double retryMs = 5000;        ///< a failed dial is retried after this...
    int maxDials = 3;             ///< ...this many times, then the pair lives on a relay
    float relayGain = 0.75f;      ///< a relay replaces a working direct link only below this fraction of its rtt
    float loadPenaltyMsPer100Kbps = 5; ///< busy relays look further away
    float relayBudgetKbps = 0;    ///< how much of our uplink we give to relaying others (0: unlimited); over it we stop offering
    std::vector<MeshNodeId> alwaysLink; ///< nodes we keep a link to whatever our interest (a relay server: the fallback route)
    std::function<void(const std::string&)> punch; ///< e.g. PeerTransport::Punch (no-op if unset)
    /// Optional: does `viewer` need `target`? (Adverts carry only links the neighbour needs; unset: all links.)
    std::function<bool(MeshNodeId viewer, MeshNodeId target)> interested;
};

struct MeshMessage {
    MeshNodeId from = 0;
    MeshNodeId via = 0;   ///< the relay it came through (== from when direct)
    bool reliable = false;
    NetPayload bytes;     ///< points into the node's own buffer: valid until Received() is cleared and Update runs again
};

struct MeshRoute {
    enum class Kind : std::uint8_t { None, Direct, Relay } kind = Kind::None;
    MeshNodeId via = 0;   ///< the neighbour it is sent to (the destination itself when direct)
    float rttMs = 0;      ///< expected round trip along it
};

struct MeshStats {
    std::uint64_t sentDirect = 0, sentRelayed = 0, unroutable = 0;  ///< messages
    std::uint64_t forwarded = 0, forwardedBytes = 0, forwardDropped = 0;
    std::uint64_t controlBytes = 0;                                 ///< hellos + adverts sent
    std::uint32_t dials = 0, dialFailures = 0;
};

class MeshNode {
public:
    MeshNode(INetTransport& transport, MeshNodeId self, MeshOptions options = {});
    MeshNodeId Self() const { return m_self; }
    MeshOptions& Options() { return m_options; } ///< (e.g. a rendezvous server sets relaying and its interest filter)
    void SetSelf(MeshNodeId self) { m_self = self; } ///< (assigned later, e.g. by a rendezvous; 0xffff = not yet: no hellos)
    void SetDirectory(std::vector<MeshEntry> entries);
    void AddEntry(MeshEntry entry);      ///< (a player joined)
    void RemoveEntry(MeshNodeId id);     ///< (a player left: its link is closed)
    /// Use an existing transport connection as the link to `node` (e.g. the one to a rendezvous / relay server).
    void Adopt(PeerId peer, MeshNodeId node);
    /// Transport events that are not the mesh's (other channels; every Connected / Disconnected too), for the app.
    std::vector<NetEvent>& OtherEvents() { return m_other; }
    void SetInterest(std::vector<MeshNodeId> nodes);
    void Update(double nowMs);
    /// Queue a message to `to` (direct or through a relay); false when there is no route yet.
    bool Send(MeshNodeId to, std::span<const std::byte> bytes, bool reliable);
    /// Messages for this node since the last call.
    std::vector<MeshMessage>& Received() { return m_received; }
    MeshRoute Route(MeshNodeId to) const;
    bool Linked(MeshNodeId to) const { return m_links.count(to) != 0; }
    float LinkRttMs(MeshNodeId to) const;
    /// Direct links (node -> round trip ms).
    std::vector<std::pair<MeshNodeId, float>> Links() const;
    PeerId LinkPeer(MeshNodeId to) const { const auto it = m_links.find(to); return it == m_links.end() ? PeerId{} : it->second; }
    double LinkedAt(MeshNodeId to) const { const auto it = m_linkedAt.find(to); return it == m_linkedAt.end() ? -1 : it->second; }
    const MeshStats& Stats() const { return m_stats; }

private:
    struct Want { double nextDial = 0, nextPunch = 0, punchUntil = 0; int dials = 0; bool failed = false; };
    struct Offer { float rttMs = 0; double at = 0; }; // a neighbour's advertised link to a node
    void OnConnected(PeerId peer);
    void OnMessage(PeerId peer, std::uint8_t channel, std::span<const std::byte> bytes);
    void SendControl(PeerId peer, std::uint8_t channel, const std::vector<std::byte>& bytes);
    void Advertise();
    void ChooseRoutes();
    bool Interested(MeshNodeId viewer, MeshNodeId target) const;
    std::vector<MeshNodeId> Wanted() const;

    INetTransport& m_transport;
    MeshNodeId m_self;
    MeshOptions m_options;
    double m_now = 0, m_nextAdvert = 0, m_nextRoutes = 0, m_forwardWindowStart = 0;
    std::uint64_t m_forwardWindowBytes = 0;
    float m_forwardKbps = 0;
    std::unordered_map<MeshNodeId, std::vector<std::string>> m_directory; ///< node -> candidate addresses
    std::vector<MeshNodeId> m_interest;
    std::unordered_map<MeshNodeId, Want> m_want;
    std::unordered_map<MeshNodeId, PeerId> m_links;               ///< direct links by node
    std::unordered_map<MeshNodeId, double> m_linkedAt;
    std::unordered_map<std::uint32_t, MeshNodeId> m_nodeOfPeer;   ///< PeerId.value -> node (after the hello)
    std::unordered_map<std::uint32_t, MeshNodeId> m_dialing;      ///< our dials not yet connected
    std::unordered_map<MeshNodeId, std::unordered_map<MeshNodeId, Offer>> m_offers; ///< neighbour -> (node -> offer)
    std::unordered_map<MeshNodeId, std::pair<float, float>> m_neighbourLoad; ///< neighbour -> (forwarded kbps, budget kbps; 0 unlimited)
    std::unordered_map<MeshNodeId, MeshRoute> m_routes;
    std::vector<MeshMessage> m_received;
    NetPayloadArena m_receivedBytes; ///< what m_received's views point into (reused once the app clears Received())
    std::vector<NetEvent> m_events, m_other;
    std::vector<std::byte> m_scratch;
    MeshStats m_stats;
};

} // namespace macro::net
