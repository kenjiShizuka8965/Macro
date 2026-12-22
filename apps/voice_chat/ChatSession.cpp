#include "ChatSession.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include "macro/net/Datagram.hpp"
#include "macro/net/Invite.hpp"
#include "macro/net/Serialize.hpp"

namespace chat {
using namespace macro;
using namespace macro::net;

ChatSession::ChatSession(const IMediaCodecs& codecs) : m_codecs(codecs) {
    m_desc.sampleRate = 48000, m_desc.channels = 1, m_desc.frameMs = 20, m_desc.bitrate = 24000, m_desc.expectedLossPercent = 5;
}

ChatSession::~ChatSession() { Leave(); }

bool ChatSession::Host(const std::string& name, const std::string& room, std::uint16_t port) {
    m_serverT = std::make_unique<PeerTransport>();
    if (!m_serverT->Listen(port, RendezvousDesc()) && !m_serverT->Listen(0, RendezvousDesc())) { m_serverT.reset(); return false; }
    m_serverMesh = std::make_unique<MeshNode>(*m_serverT, 0);
    m_server = std::make_unique<RendezvousServer>(*m_serverT, *m_serverMesh);
    net::Invite invite;
    ParseIdentity(m_serverT->LocalIdentity(), invite.fingerprint);
    invite.port = m_serverT->LocalPort(), invite.addresses = NetAddress::Local();
    if (invite.addresses.empty()) { invite.addresses.push_back(NetAddress::V4(127, 0, 0, 1, 0)); }
    m_invite = EncodeInvite(invite);
    return Join("127.0.0.1:" + std::to_string(m_serverT->LocalPort()) + "#" + m_serverT->LocalIdentity(), name, room);
}

bool ChatSession::Join(const std::string& target, const std::string& name, const std::string& room) {
    m_name = name, m_room = room, m_target = target;
    if (net::Invite invite; DecodeInvite(target, invite) && !invite.Targets().empty()) { m_target = invite.Targets()[0]; }
    m_t = std::make_unique<PeerTransport>();
    if (!m_t->Listen(0, RendezvousDesc())) { return false; }
    MeshOptions o;
    PeerTransport* t = m_t.get();
    o.punch = [t](const std::string& a) { t->Punch(a); };
    m_mesh = std::make_unique<MeshNode>(*m_t, 0xffff, o);
    m_rv = std::make_unique<RendezvousClient>(*m_t, *m_mesh);
    m_rv->onJoined = [this](const RendezvousMember& m) { m_events.push_back({ChatEvent::Type::System, m.name, m.name + " joined"}); };
    m_rv->onLeft = [this](const RendezvousMember& m) {
        m_events.push_back({ChatEvent::Type::System, m.name, m.name + " left"});
        m_peers.erase(m.id);
        if (m_rx) { m_rx->Forget(m.id); }
    };
    std::vector<std::string> candidates;
    for (NetAddress a : NetAddress::Local()) { a.port = m_t->LocalPort(); candidates.push_back(a.ToString()); }
    m_rv->Join(m_target, room, name, candidates);
    m_tx = std::make_unique<VoiceSender>(m_codecs, m_desc);
    m_rx = std::make_unique<VoiceReceiver>(m_codecs, m_desc, 32, 2000);
    return m_tx->Ok();
}

void ChatSession::Leave() {
    if (m_rv) { m_rv->Leave(); }
    if (m_t) { m_t->Flush(); }
    m_rv.reset(), m_mesh.reset(), m_t.reset(), m_tx.reset(), m_rx.reset();
    m_server.reset(), m_serverMesh.reset(), m_serverT.reset();
    m_peers.clear(), m_pending.clear();
}

bool ChatSession::Joined() const { return m_rv && m_rv->Joined(); }

std::string ChatSession::Status() const {
    if (!m_rv) { return "not connected"; }
    if (m_rv->Joined()) { return "in " + m_room + " as " + m_name + " (" + std::to_string(m_rv->Members().size()) + " others)"; }
    return "connecting to " + m_target.substr(0, m_target.find('#')) + "...";
}

void ChatSession::Broadcast(std::span<const std::byte> bytes, bool reliable) {
    if (!Joined()) { return; }
    for (const auto& [id, m] : m_rv->Members()) {
        if (!m_mesh->Send(id, bytes, reliable) && reliable) { m_pending.push_back({id, {bytes.begin(), bytes.end()}}); } // no route yet: retried
    }
}

void ChatSession::SendText(const std::string& text) {
    if (text.empty()) { return; }
    BitWriter w;
    w.Bits('C', 8), w.String(text);
    Broadcast(w.Bytes(), true);
    m_events.push_back({ChatEvent::Type::Text, m_name, text});
}

void ChatSession::OnMessage(MeshNodeId from, std::span<const std::byte> bytes, double nowMs) {
    if (bytes.empty() || !m_rv) { return; }
    BitReader r(bytes);
    const char type = char(r.Bits(8));
    const auto member = m_rv->Members().find(from);
    const std::string who = member == m_rv->Members().end() ? "?" : member->second.name;
    if (type == 'C') {
        const std::string text = r.String(2000);
        if (r.Ok()) { m_events.push_back({ChatEvent::Type::Text, who, text}); }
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

void ChatSession::Update(double nowMs, std::span<const float> mic) {
    m_now = nowMs;
    if (m_server) { m_serverMesh->Update(nowMs), m_server->Update(), m_serverT->Flush(); }
    if (!m_mesh) { return; }
    m_mesh->Update(nowMs);
    m_rv->Update();
    if (Joined() && !m_wasJoined) { m_events.push_back({ChatEvent::Type::System, m_name, "joined " + m_room}); }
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
        const float dx = (p.x - m_x) / 100, dy = (p.y - m_y) / 100; // metres
        const float dist = std::sqrt(dx * dx + dy * dy);
        const float pan = std::clamp(dx / 4.0f, -0.85f, 0.85f);            // mostly to one side 4 m off-centre (some reaches the far ear)
        const float angle = (pan + 1) * 0.785398f;                          // equal-power: cos / sin of 0..pi/2
        const float gain = 1.0f / (1.0f + 0.15f * dist * dist);             // softened inverse square (no blow-up close by)
        const float cutoff = std::max(1500.0f, 16000.0f / (1.0f + 0.5f * dist)); // far voices lose their highs
        const float a = 1.0f - std::exp(-2.0f * 3.14159265f * cutoff / 48000.0f);
        const float l = std::cos(angle) * gain, r = std::sin(angle) * gain;
        for (std::size_t i = 0; i < n; ++i) {
            p.lowpass[0] += a * (mono[i] - p.lowpass[0]);
            p.stereo.push_back(p.lowpass[0] * l), p.stereo.push_back(p.lowpass[0] * r);
        }
        if (p.stereo.size() > 48000 * 2) { p.stereo.erase(p.stereo.begin(), p.stereo.begin() + std::ptrdiff_t(p.stereo.size() - 48000 * 2)); }
    }
}

std::size_t ChatSession::ReadAudio(MeshNodeId speaker, std::span<float> out) {
    const auto it = m_peers.find(speaker);
    if (it == m_peers.end()) { return 0; }
    const std::size_t n = std::min(out.size(), it->second.stereo.size()) & ~std::size_t(1);
    std::copy_n(it->second.stereo.begin(), n, out.begin());
    it->second.stereo.erase(it->second.stereo.begin(), it->second.stereo.begin() + std::ptrdiff_t(n));
    return n;
}

std::vector<MeshNodeId> ChatSession::Speakers() const {
    std::vector<MeshNodeId> out;
    for (const auto& [id, p] : m_peers) { if (!p.stereo.empty()) { out.push_back(id); } }
    return out;
}

std::vector<Member> ChatSession::Members() const {
    std::vector<Member> out;
    if (!m_rv) { return out; }
    for (const auto& [id, m] : m_rv->Members()) {
        Member x;
        x.id = id, x.name = m.name;
        if (const auto p = m_peers.find(id); p != m_peers.end()) { x.x = p->second.x, x.y = p->second.y, x.talking = m_now - p->second.lastVoiceMs < 300; }
        const MeshRoute r = m_mesh->Route(id);
        x.route = r.kind == MeshRoute::Kind::Direct ? "direct" : r.kind == MeshRoute::Kind::Relay ? (r.via == 0 ? "through the server" : "through a player") : "connecting";
        out.push_back(x);
    }
    return out;
}

VoiceReceiver::Stats ChatSession::VoiceStats() const { return m_rx ? m_rx->GetStats() : VoiceReceiver::Stats{}; }

} // namespace chat
