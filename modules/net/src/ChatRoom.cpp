#include "macro/net/ChatRoom.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#if defined(MACRO_CHAT_UDP)
#include "macro/net/Datagram.hpp"
#include "macro/net/Invite.hpp"
#endif
#include "macro/net/Serialize.hpp"

namespace macro::net {

ChatRoom::ChatRoom(const IMediaCodecs& codecs) : m_codecs(codecs) {
    m_desc.sampleRate = 48000, m_desc.channels = 1, m_desc.frameMs = 20, m_desc.bitrate = 24000, m_desc.expectedLossPercent = 5;
}

ChatRoom::~ChatRoom() { Leave(); }

bool ChatRoom::Host(const std::string& name, const std::string& room, std::uint16_t port, bool announceOnLan, int webPort) {
#if defined(MACRO_CHAT_UDP)
    Leave();
    m_serverUdp = std::make_unique<PeerTransport>();
    if (!m_serverUdp->Listen(port, RendezvousDesc()) && !m_serverUdp->Listen(0, RendezvousDesc())) { m_serverUdp.reset(); return false; }
    std::vector<INetTransport*> parts{m_serverUdp.get()};
    if (webPort >= 0) {
        m_serverWs = std::make_unique<WebSocketTransport>();
        if (m_serverWs->Listen(std::uint16_t(webPort), RendezvousDesc()) || m_serverWs->Listen(0, RendezvousDesc())) { parts.push_back(m_serverWs.get()); }
        else { m_serverWs.reset(); }
    }
    m_serverT = std::make_unique<MultiTransport>(parts);
    m_serverMesh = std::make_unique<MeshNode>(*m_serverT, 0);
    m_server = std::make_unique<RendezvousServer>(*m_serverT, *m_serverMesh);
    net::Invite invite;
    ParseIdentity(m_serverUdp->LocalIdentity(), invite.fingerprint);
    invite.port = m_serverUdp->LocalPort(), invite.addresses = NetAddress::Local();
    if (invite.addresses.empty()) { invite.addresses.push_back(NetAddress::V4(127, 0, 0, 1, 0)); }
    m_invite = EncodeInvite(invite);
    if (mapPort) { m_portMap = std::make_unique<PortMapper>(), m_portMap->Start(m_serverUdp->LocalPort()), m_portMapReported = false; }
    if (announceOnLan) { m_lan.Announce({m_serverUdp->LocalIdentity(), m_serverUdp->LocalPort(), room + " (" + name + ")"}); }
    return Join("127.0.0.1:" + std::to_string(m_serverUdp->LocalPort()) + "#" + m_serverUdp->LocalIdentity(), name, room);
#else
    (void)name, (void)room, (void)port, (void)announceOnLan, (void)webPort;
    return false;
#endif
}

std::uint16_t ChatRoom::HostWebPort() const {
#if defined(MACRO_CHAT_UDP)
    return m_serverWs ? m_serverWs->LocalPort() : 0;
#else
    return 0;
#endif
}

bool ChatRoom::Join(const std::string& target, const std::string& name, const std::string& room) {
    m_name = name, m_room = room, m_target = target;
    const bool web = target.rfind("ws://", 0) == 0 || target.rfind("wss://", 0) == 0 || target.rfind('/', 0) == 0;
    MeshOptions o;
    std::vector<std::string> candidates;
#if defined(MACRO_CHAT_UDP)
    m_udp = nullptr;
    if (!web) {
        if (net::Invite invite; DecodeInvite(target, invite) && !invite.Targets().empty()) { m_target = invite.Targets()[0]; }
        auto udp = std::make_unique<PeerTransport>();
        if (!udp->Listen(0, RendezvousDesc())) { return false; }
        m_udp = udp.get();
        o.punch = [t = m_udp](const std::string& a) { t->Punch(a); };
        for (NetAddress a : NetAddress::Local()) { a.port = m_udp->LocalPort(); candidates.push_back(a.ToString()); }
        m_t = std::move(udp);
    }
#endif
    if (web || !m_t) {
        m_t = std::make_unique<WebSocketTransport>();
        o.direct = false; // everything through the server
    }
    m_mesh = std::make_unique<MeshNode>(*m_t, 0xffff, o);
    m_rv = std::make_unique<RendezvousClient>(*m_t, *m_mesh);
    m_rv->onJoined = [this](const RendezvousMember& m) { m_events.push_back({ChatEvent::Type::Joined, m.id, m.name, m.name + " joined"}); };
    m_rv->onLeft = [this](const RendezvousMember& m) {
        m_events.push_back({ChatEvent::Type::Left, m.id, m.name, m.name + " left"});
        m_peers.erase(m.id), m_volumes.erase(m.id);
        if (m_rx) { m_rx->Forget(m.id); }
    };
    m_rv->onRefused = [this](const std::string& why) { m_events.push_back({ChatEvent::Type::System, 0, m_name, "the server refused the join: " + why}); };
    m_rv->Join(m_target, room, name, candidates, roomKey);
    m_tx = std::make_unique<VoiceSender>(m_codecs, m_desc);
    m_rx = std::make_unique<VoiceReceiver>(m_codecs, m_desc, 32, 2000);
    return m_tx->Ok();
}

void ChatRoom::Leave() {
    if (m_rv) { m_rv->Leave(); }
    if (m_t) { std::vector<NetEvent> ignored; m_t->Poll(ignored); } // (sends the leave)
    m_rv.reset(), m_mesh.reset(), m_t.reset(), m_tx.reset(), m_rx.reset();
    m_server.reset(), m_serverMesh.reset(), m_serverT.reset();
#if defined(MACRO_CHAT_UDP)
    m_portMap.reset(); // (removes the router's mapping)
    m_serverWs.reset(), m_serverUdp.reset(), m_udp = nullptr;
    m_lan.Announce({});
#endif
    m_peers.clear(), m_pending.clear();
}

bool ChatRoom::Joined() const { return m_rv && m_rv->Joined(); }

std::string ChatRoom::Status() const {
    if (!m_rv) { return "not connected"; }
    if (m_rv->Joined()) { return "in " + m_room + " as " + m_name + " (" + std::to_string(m_rv->Members().size()) + " others)"; }
    if (!m_rv->Refused().empty()) { return "refused: " + m_rv->Refused(); }
    return "connecting to " + m_target.substr(0, m_target.find('#')) + "...";
}

void ChatRoom::Broadcast(std::span<const std::byte> bytes, bool reliable) {
    if (!Joined()) { return; }
    for (const auto& [id, m] : m_rv->Members()) {
        if (!m_mesh->Send(id, bytes, reliable) && reliable) { m_pending.push_back({id, {bytes.begin(), bytes.end()}}); } // no route yet: retried
    }
}

void ChatRoom::SendText(const std::string& text) {
    if (text.empty()) { return; }
    BitWriter w;
    w.Bits('C', 8), w.String(text);
    Broadcast(w.Bytes(), true);
    m_events.push_back({ChatEvent::Type::Text, 0, m_name, text});
}

void ChatRoom::OnMessage(MeshNodeId from, std::span<const std::byte> bytes, double nowMs) {
    if (bytes.empty() || !m_rv) { return; }
    BitReader r(bytes);
    const char type = char(r.Bits(8));
    const auto member = m_rv->Members().find(from);
    const std::string who = member == m_rv->Members().end() ? "?" : member->second.name;
    if (type == 'C') {
        const std::string text = r.String(2000);
        if (r.Ok()) { m_events.push_back({ChatEvent::Type::Text, from, who, text}); }
    } else if (type == 'P') {
        Peer& p = m_peers[from];
        p.x = r.F32(), p.y = r.F32();
    } else if (type == 'V' && bytes.size() > 7) {
        const auto b = [&](int i) { return std::uint32_t(std::to_integer<std::uint8_t>(bytes[std::size_t(i)])); };
        const auto seq = std::uint16_t(b(1) | b(2) << 8);
        const std::uint32_t ts = b(3) | b(4) << 8 | b(5) << 16 | b(6) << 24;
        m_rx->OnPacket(from, seq, ts, bytes.subspan(7), nowMs);
        m_peers[from].lastVoiceMs = nowMs;
    }
}

void ChatRoom::Update(double nowMs, std::span<const float> mic) {
    m_now = nowMs;
#if defined(MACRO_CHAT_UDP)
    m_lan.Update(nowMs);
    if (m_server) { m_serverMesh->Update(nowMs), m_server->Update(), m_serverUdp->Flush(); }
    if (m_portMap && !m_portMapReported && m_portMap->State() != PortMapper::Status::Trying) {
        m_portMapReported = true;
        if (m_portMap->State() == PortMapper::Status::Mapped) {
            const NetAddress ext = m_portMap->External();
            std::string note = "the router forwards " + ext.ToString() + " to this room (" + m_portMap->Protocol() + ")";
            if (net::Invite invite; ext.port == m_serverUdp->LocalPort() && DecodeInvite(m_invite, invite)) { // (an invite carries one port)
                invite.addresses.insert(invite.addresses.begin(), ext), m_invite = EncodeInvite(invite), note += "; the invite now includes it";
            } else { note += "; join from outside with " + ext.ToString() + "#" + m_serverUdp->LocalIdentity(); }
            m_events.push_back({ChatEvent::Type::System, 0, m_name, note});
        }
    }
#endif
    if (!m_mesh) { return; }
    m_mesh->Update(nowMs);
    m_rv->Update();
    if (Joined() && !m_wasJoined) {
        m_events.push_back({ChatEvent::Type::System, 0, m_name, "joined " + m_room});
        for (const auto& [id, m] : m_rv->Members()) { m_events.push_back({ChatEvent::Type::Joined, id, m.name, m.name + " is here"}); }
    }
    m_wasJoined = Joined();
    std::erase_if(m_pending, [&](const auto& p) { return !m_rv->Members().contains(p.first) || m_mesh->Send(p.first, p.second, true); });
    for (MeshMessage& m : m_mesh->Received()) { OnMessage(m.from, m.bytes, nowMs); }
    m_mesh->Received().clear();
    // our position, 10 times a second
    if (Joined() && nowMs >= m_nextPosition) {
        BitWriter w;
        w.Bits('P', 8), w.F32(m_x), w.F32(m_y);
        Broadcast(w.Bytes(), false);
        m_nextPosition = nowMs + 100;
    }
    // our voice: frames with voice (the sender gates silence) to everyone
    if (m_tx) {
        if (!muted) { m_tx->Push(mic); }
        while (auto p = m_tx->Next()) {
            std::vector<std::byte> packet(7 + p->bytes.size());
            packet[0] = std::byte('V');
            packet[1] = std::byte(p->seq), packet[2] = std::byte(p->seq >> 8);
            for (int i = 0; i < 4; ++i) { packet[std::size_t(3 + i)] = std::byte(p->timestamp >> (8 * i)); }
            std::memcpy(packet.data() + 7, p->bytes.data(), p->bytes.size());
            Broadcast(packet, false);
        }
        talking = !muted && m_tx->Talking();
    }
    // their voices: decoded, then placed by 2D DSP relative to us
    m_rx->Update(nowMs);
    std::vector<float> mono(4096);
    for (MeshNodeId s : m_rx->Speakers()) {
        Peer& p = m_peers[s];
        const std::size_t n = m_rx->Read(s, mono);
        p.pan.Process(std::span<const float>(mono.data(), n), (p.x - m_x) / 100, (p.y - m_y) / 100, p.stereo); // 100 px = 1 m
        if (p.stereo.size() > 48000 * 2) { p.stereo.erase(p.stereo.begin(), p.stereo.begin() + std::ptrdiff_t(p.stereo.size() - 48000 * 2)); }
    }
}

std::size_t ChatRoom::ReadAudio(MeshNodeId speaker, std::span<float> out) {
    const auto it = m_peers.find(speaker);
    if (it == m_peers.end()) { return 0; }
    const std::size_t n = std::min(out.size(), it->second.stereo.size()) & ~std::size_t(1);
    const float gain = Volume(speaker);
    if (gain == 1.0f) { std::copy_n(it->second.stereo.begin(), n, out.begin()); }
    else { for (std::size_t i = 0; i < n; ++i) { out[i] = std::clamp(it->second.stereo[i] * gain, -1.0f, 1.0f); } }
    it->second.stereo.erase(it->second.stereo.begin(), it->second.stereo.begin() + std::ptrdiff_t(n));
    return n;
}

void ChatRoom::SetVolume(MeshNodeId member, float volume) {
    volume = std::clamp(volume, 0.0f, 4.0f);
    if (volume == 1.0f) { m_volumes.erase(member); } else { m_volumes[member] = volume; }
}
float ChatRoom::Volume(MeshNodeId member) const {
    const auto it = m_volumes.find(member);
    return it == m_volumes.end() ? 1.0f : it->second;
}

std::vector<MeshNodeId> ChatRoom::Speakers() const {
    std::vector<MeshNodeId> out;
    for (const auto& [id, p] : m_peers) { if (!p.stereo.empty()) { out.push_back(id); } }
    return out;
}

std::vector<ChatMember> ChatRoom::Members() const {
    std::vector<ChatMember> out;
    if (!m_rv) { return out; }
    for (const auto& [id, m] : m_rv->Members()) {
        ChatMember x;
        x.id = id, x.name = m.name, x.volume = Volume(id);
        if (const auto p = m_peers.find(id); p != m_peers.end()) { x.x = p->second.x, x.y = p->second.y, x.talking = m_now - p->second.lastVoiceMs < 300; }
        const MeshRoute r = m_mesh->Route(id);
        x.route = r.kind == MeshRoute::Kind::Direct ? "direct" : r.kind == MeshRoute::Kind::Relay ? (r.via == 0 ? "through the server" : "through a player") : "connecting";
        out.push_back(x);
    }
    return out;
}

VoiceReceiver::Stats ChatRoom::VoiceStats() const { return m_rx ? m_rx->GetStats() : VoiceReceiver::Stats{}; }

} // namespace macro::net
