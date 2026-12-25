#include "macro/net/Mesh.hpp"
#include <algorithm>
#include <limits>

namespace macro::net {
namespace {
constexpr std::uint8_t kReliable = 0, kUnreliable = 1;
void Put16(std::vector<std::byte>& b, std::uint16_t v) { b.push_back(std::byte(v)), b.push_back(std::byte(v >> 8)); }
std::uint16_t Get16(const std::byte* p) { return std::uint16_t(std::uint16_t(p[0]) | std::uint16_t(p[1]) << 8); }
constexpr float kInf = std::numeric_limits<float>::infinity();
}

MeshNode::MeshNode(INetTransport& transport, MeshNodeId self, MeshOptions options)
    : m_transport(transport), m_self(self), m_options(std::move(options)) {}

void MeshNode::SetDirectory(std::vector<MeshEntry> entries) {
    m_directory.clear();
    for (MeshEntry& e : entries) { AddEntry(std::move(e)); }
}

void MeshNode::AddEntry(MeshEntry e) {
    if (e.candidates.empty()) { e.candidates.push_back(std::move(e.address)); }
    m_directory[e.id] = std::move(e.candidates);
    m_want.erase(e.id); // (new addresses: dial afresh)
}

void MeshNode::RemoveEntry(MeshNodeId id) {
    m_directory.erase(id), m_want.erase(id), m_routes.erase(id);
    if (const auto l = m_links.find(id); l != m_links.end()) { m_transport.Disconnect(l->second); }
}

void MeshNode::Adopt(PeerId peer, MeshNodeId node) {
    m_nodeOfPeer[peer.value] = node;
    m_links[node] = peer, m_linkedAt[node] = m_now;
}

void MeshNode::SetInterest(std::vector<MeshNodeId> nodes) {
    std::erase(nodes, m_self);
    m_interest = std::move(nodes);
}

std::vector<MeshNodeId> MeshNode::Wanted() const { // interest + nodes always linked (relay servers)
    std::vector<MeshNodeId> out = m_interest;
    for (MeshNodeId a : m_options.alwaysLink) { if (a != m_self && std::find(out.begin(), out.end(), a) == out.end()) { out.push_back(a); } }
    return out;
}

bool MeshNode::Interested(MeshNodeId viewer, MeshNodeId target) const {
    return m_options.interested ? m_options.interested(viewer, target) : true;
}

float MeshNode::LinkRttMs(MeshNodeId to) const {
    const auto it = m_links.find(to);
    return it == m_links.end() ? kInf : m_transport.Stats(it->second).roundTripMs;
}

std::vector<std::pair<MeshNodeId, float>> MeshNode::Links() const {
    std::vector<std::pair<MeshNodeId, float>> out;
    for (const auto& [node, peer] : m_links) { out.push_back({node, m_transport.Stats(peer).roundTripMs}); }
    std::sort(out.begin(), out.end());
    return out;
}

MeshRoute MeshNode::Route(MeshNodeId to) const {
    if (const auto it = m_routes.find(to); it != m_routes.end() && it->second.kind != MeshRoute::Kind::None) {
        // (a route through a link that has since gone is no route)
        if (m_links.count(it->second.via)) { return it->second; }
    }
    if (m_links.count(to)) { return {MeshRoute::Kind::Direct, to, LinkRttMs(to)}; }
    return {};
}

void MeshNode::SendControl(PeerId peer, std::uint8_t channel, const std::vector<std::byte>& bytes) {
    m_transport.Send(peer, channel, bytes);
    m_stats.controlBytes += bytes.size();
}

// ------------------------------------------------------------------------------------------------- per frame
void MeshNode::Update(double nowMs) {
    m_now = nowMs;
    if (m_received.empty()) { m_receivedBytes.Reset(); } // (the app took the last batch: no view into it is left)
    m_events.clear();
    m_transport.Poll(m_events);
    for (NetEvent& e : m_events) {
        if (e.type != NetEvent::Type::Message) { m_other.push_back(e); } // (the app sees connects / disconnects too)
        if (e.type == NetEvent::Type::Connected) {
            OnConnected(e.peer);
        } else if (e.type == NetEvent::Type::Disconnected) {
            if (const auto d = m_dialing.find(e.peer.value); d != m_dialing.end()) { // a dial that never connected
                const MeshNodeId node = d->second;
                m_dialing.erase(d);
                bool others = false; // (other candidates of the same node still trying?)
                for (const auto& [p, n] : m_dialing) { others = others || n == node; }
                if (!others && !m_links.count(node)) {
                    ++m_stats.dialFailures;
                    if (m_want[node].dials >= m_options.maxDials) { m_want[node].failed = true; }
                }
            }
            if (const auto n = m_nodeOfPeer.find(e.peer.value); n != m_nodeOfPeer.end()) {
                if (const auto l = m_links.find(n->second); l != m_links.end() && l->second == e.peer) { m_links.erase(l), m_linkedAt.erase(n->second); }
                m_offers.erase(n->second), m_neighbourLoad.erase(n->second);
                m_nodeOfPeer.erase(n);
            }
        } else if (e.channel <= kUnreliable) {
            OnMessage(e.peer, e.channel, e.payload);
        } else {
            m_other.push_back(std::move(e));
        }
    }
    // links we want and lack: the lower id dials, the higher id punches a hole for its Hello
    for (MeshNodeId d : Wanted()) {
        if (m_links.count(d) || !m_options.direct) { continue; }
        const auto addr = m_directory.find(d);
        if (addr == m_directory.end()) { continue; }
        Want& w = m_want[d];
        if (m_self < d) {
            bool dialing = false;
            for (const auto& [peer, node] : m_dialing) { dialing = dialing || node == d; }
            if (!dialing && !w.failed && w.dials < m_options.maxDials && m_now >= w.nextDial) {
                for (const std::string& a : addr->second) { // (every candidate at once: the first to connect wins)
                    const PeerId peer = m_transport.Connect(a, {});
                    if (peer.IsValid()) { m_dialing[peer.value] = d; }
                }
                ++w.dials, ++m_stats.dials;
                w.nextDial = m_now + m_options.retryMs;
            }
        } else if (m_options.punch) {
            if (w.punchUntil == 0) { w.punchUntil = m_now + m_options.retryMs * m_options.maxDials; }
            if (m_now >= w.nextPunch && m_now < w.punchUntil) {
                for (const std::string& a : addr->second) { m_options.punch(a); }
                w.nextPunch = m_now + m_options.punchMs;
            }
        }
    }
    if (m_now >= m_nextAdvert) { Advertise(), m_nextAdvert = m_now + m_options.advertMs; }
    if (m_now >= m_nextRoutes) { ChooseRoutes(), m_nextRoutes = m_now + m_options.routeMs; }
}

void MeshNode::OnConnected(PeerId peer) {
    if (const auto d = m_dialing.find(peer.value); d != m_dialing.end()) { // ours: we know who it is
        const MeshNodeId node = d->second;
        m_dialing.erase(d);
        if (m_links.count(node)) { m_transport.Disconnect(peer); return; } // (another candidate won)
        m_nodeOfPeer[peer.value] = node;
        m_links[node] = peer, m_linkedAt[node] = m_now;
        for (auto it = m_dialing.begin(); it != m_dialing.end();) { // the other candidates' dials are not needed now
            if (it->second == node) { m_transport.Disconnect(PeerId{it->first}), it = m_dialing.erase(it); } else { ++it; }
        }
    }
    if (m_self == 0xffff || !m_options.hello) { return; } // (no id yet / a rendezvous server: such connections are adopted)
    std::vector<std::byte> hello{std::byte('H')};
    Put16(hello, m_self);
    SendControl(peer, kReliable, hello);
}

void MeshNode::OnMessage(PeerId peer, std::uint8_t channel, std::span<const std::byte> bytes) {
    if (bytes.empty()) { return; }
    const char type = char(bytes[0]);
    if (type == 'H' && bytes.size() >= 3) {
        const MeshNodeId node = Get16(bytes.data() + 1);
        if (node == 0xffff) { return; }
        if (!m_options.direct) { m_transport.Disconnect(peer); return; } // (relays only: no player-to-player links)
        m_nodeOfPeer[peer.value] = node;
        if (!m_links.count(node)) { m_links[node] = peer, m_linkedAt[node] = m_now; }
        return;
    }
    const auto known = m_nodeOfPeer.find(peer.value);
    if (known == m_nodeOfPeer.end()) { return; } // (before its hello: nothing else is accepted)
    const MeshNodeId neighbour = known->second;
    if (type == 'A' && bytes.size() >= 7) {
        const std::size_t n = Get16(bytes.data() + 5);
        if (bytes.size() < 7 + n * 3) { return; }
        auto& offers = m_offers[neighbour];
        offers.clear();
        m_neighbourLoad[neighbour] = {float(Get16(bytes.data() + 1)), float(Get16(bytes.data() + 3))};
        for (std::size_t i = 0; i < n; ++i) {
            const std::byte* e = bytes.data() + 7 + i * 3;
            offers[Get16(e)] = {float(std::uint8_t(e[2])) * 2, m_now};
        }
    } else if (type == 'D' && bytes.size() >= 5) {
        const MeshNodeId src = Get16(bytes.data() + 1), dst = Get16(bytes.data() + 3);
        if (dst == m_self) {
            m_received.push_back({src, neighbour, channel == kReliable, m_receivedBytes.Copy(std::span<const std::byte>(bytes).subspan(5))});
        } else if (m_options.relay && neighbour == src && m_links.count(dst)) { // relay: one hop, straight from the source
            m_transport.Send(m_links[dst], channel, bytes);
            ++m_stats.forwarded, m_stats.forwardedBytes += bytes.size(), m_forwardWindowBytes += bytes.size();
        } else {
            ++m_stats.forwardDropped;
        }
    }
}

bool MeshNode::Send(MeshNodeId to, std::span<const std::byte> bytes, bool reliable) {
    const MeshRoute r = Route(to);
    if (r.kind == MeshRoute::Kind::None) { ++m_stats.unroutable; return false; }
    m_scratch.clear();
    m_scratch.push_back(std::byte('D'));
    Put16(m_scratch, m_self), Put16(m_scratch, to);
    m_scratch.insert(m_scratch.end(), bytes.begin(), bytes.end());
    const bool ok = m_transport.Send(m_links[r.via], reliable ? kReliable : kUnreliable, m_scratch);
    if (r.kind == MeshRoute::Kind::Direct) { ++m_stats.sentDirect; } else { ++m_stats.sentRelayed; }
    return ok;
}

// ------------------------------------------------------------------------------------------------- routing
void MeshNode::Advertise() {
    // (our relay load: forwarded bytes over the last advert period)
    const double window = std::max(1.0, m_now - m_forwardWindowStart);
    m_forwardKbps = float(double(m_forwardWindowBytes) * 8 / window);
    m_forwardWindowBytes = 0, m_forwardWindowStart = m_now;
    if (!m_options.relay) { return; }
    // over budget: offer nothing (routes move to other relays); traffic already on us is still forwarded
    const bool full = m_options.relayBudgetKbps > 0 && m_forwardKbps >= m_options.relayBudgetKbps;
    const auto links = full ? std::vector<std::pair<MeshNodeId, float>>{} : Links();
    for (const auto& [neighbour, peer] : m_links) {
        std::vector<std::byte> a{std::byte('A')};
        Put16(a, std::uint16_t(std::min(65535.0f, m_forwardKbps)));
        Put16(a, std::uint16_t(std::min(65535.0f, m_options.relayBudgetKbps)));
        const std::size_t countAt = a.size();
        Put16(a, 0);
        std::uint16_t n = 0;
        for (const auto& [node, rtt] : links) {
            if (node == neighbour || rtt <= 0 || !Interested(neighbour, node)) { continue; }
            Put16(a, node), a.push_back(std::byte(std::uint8_t(std::clamp(rtt / 2, 1.0f, 255.0f)))), ++n;
        }
        a[countAt] = std::byte(n), a[countAt + 1] = std::byte(n >> 8);
        SendControl(peer, kUnreliable, a);
    }
}

void MeshNode::ChooseRoutes() {
    for (MeshNodeId d : m_interest) {
        const float direct = m_links.count(d) ? std::max(LinkRttMs(d), 0.5f) : kInf;
        MeshRoute best;
        if (direct < kInf) { best = {MeshRoute::Kind::Direct, d, direct}; }
        if (m_options.relay) {
            float bestRelay = kInf;
            MeshNodeId via = 0;
            for (const auto& [neighbour, offers] : m_offers) {
                const auto o = offers.find(d);
                if (o == offers.end() || m_now - o->second.at > 3 * m_options.advertMs || !m_links.count(neighbour)) { continue; }
                const float hop = LinkRttMs(neighbour);
                if (hop <= 0) { continue; }
                // load: a mild penalty per kbps, and a steep one as the relay nears its budget (load spreads out)
                float penalty = 0;
                if (const auto load = m_neighbourLoad.find(neighbour); load != m_neighbourLoad.end()) {
                    const auto [kbps, budget] = load->second;
                    penalty = kbps / 100 * m_options.loadPenaltyMsPer100Kbps;
                    if (budget > 0) { const float u = std::min(2.0f, kbps / budget); penalty += 200 * u * u * u * u; }
                }
                const float cost = hop + o->second.rttMs + 1 + penalty;
                if (cost < bestRelay) { bestRelay = cost, via = neighbour; }
            }
            // a relay when there is no direct link, or when it is clearly closer; switching relays needs a 10% gain
            const MeshRoute& now = m_routes[d];
            if (bestRelay < kInf && (direct == kInf || bestRelay < direct * m_options.relayGain)) {
                const bool keep = now.kind == MeshRoute::Kind::Relay && now.via != via && m_links.count(now.via) && bestRelay > now.rttMs * 0.9f;
                best = keep ? now : MeshRoute{MeshRoute::Kind::Relay, via, bestRelay};
            }
        }
        m_routes[d] = best;
    }
}

} // namespace macro::net
