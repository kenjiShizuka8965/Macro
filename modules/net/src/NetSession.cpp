// Client-server sessions (Session.hpp). Channel 0 (reliable): Hello, Welcome, Roster, Bye. Channel 1 (unreliable
// sequenced): Input (client -> authority, the last 4 ticks per message), Snapshot (authority -> client).
#include <algorithm>
#include <cstring>

#include "macro/net/Replication.hpp"
#include "macro/net/Session.hpp"

namespace macro::net {

namespace {
enum Msg : std::uint8_t { kHello = 1, kWelcome, kRoster, kBye, kInput, kSnapshot };
constexpr std::uint32_t kProtocol = 0x4d4e0001; // "MN" v1: clients of another version are refused

template <typename T> void Put(std::vector<std::byte>& out, T v) {
    const auto* p = reinterpret_cast<const std::byte*>(&v);
    out.insert(out.end(), p, p + sizeof(T));
}
void PutString(std::vector<std::byte>& out, const std::string& s) {
    Put(out, std::uint8_t(std::min<std::size_t>(s.size(), 63)));
    out.insert(out.end(), reinterpret_cast<const std::byte*>(s.data()), reinterpret_cast<const std::byte*>(s.data()) + std::min<std::size_t>(s.size(), 63));
}
struct In {
    const std::vector<std::byte>& b;
    std::size_t at = 1; // past the message type
    bool ok = true;
    template <typename T> T Get() {
        T v{};
        if (at + sizeof(T) > b.size()) { ok = false; return v; }
        std::memcpy(&v, b.data() + at, sizeof(T)), at += sizeof(T);
        return v;
    }
    std::string String() {
        const std::size_t n = Get<std::uint8_t>();
        if (!ok || at + n > b.size()) { ok = false; return {}; }
        std::string s(reinterpret_cast<const char*>(b.data() + at), n);
        at += n;
        return s;
    }
};
void PutInput(std::vector<std::byte>& out, const PlayerInputFrame& f) {
    Put(out, f.tick), Put(out, f.player), Put(out, std::uint8_t(std::min<std::size_t>(f.actions.size(), 32)));
    for (std::size_t i = 0; i < f.actions.size() && i < 32; ++i) { Put(out, std::uint64_t(f.actions[i].first.value)), Put(out, f.actions[i].second); }
}
} // namespace

NetSession::NetSession(INetTransport& transport, IReplicator* replicator) : m_transport(&transport), m_replicator(replicator) {}
NetSession::~NetSession() { delete m_recentInputs; }

bool NetSession::Host(const SessionDesc& desc) {
    if (desc.topology != Topology::ClientServer || !m_transport->Listen(desc.port, {})) { return false; }
    m_desc = desc, m_role = Role::Server, m_players.clear(), m_localPlayer = 0xff;
    return true;
}

bool NetSession::Join(const SessionDesc& desc) {
    if (desc.topology != Topology::ClientServer) { return false; }
    m_server = m_transport->Connect(desc.address.empty() ? "127.0.0.1:" + std::to_string(desc.port) : desc.address, {});
    if (!m_server.IsValid()) { return false; }
    m_desc = desc, m_role = Role::Client, m_localPlayer = 0xff;
    return true;
}

void NetSession::Leave() {
    if (m_role == Role::Client && m_server.IsValid()) {
        std::vector<std::byte> bye{std::byte{kBye}};
        m_transport->Send(m_server, 0, bye), m_transport->Disconnect(m_server);
    }
    m_role = Role::Offline, m_players.clear(), m_localPlayer = 0xff;
    delete m_recentInputs, m_recentInputs = nullptr;
}

void NetSession::Roster() {
    std::vector<std::byte> out{std::byte{kRoster}};
    Put(out, std::uint8_t(m_players.size()));
    for (const SessionPlayer& p : m_players) { Put(out, p.id), PutString(out, p.name); }
    m_transport->Broadcast(0, out);
}

bool NetSession::Poll() {
    if (m_role == Role::Offline) { return false; }
    std::vector<NetEvent> events;
    m_transport->Poll(events);
    const bool authority = m_role == Role::Server || m_role == Role::ListenServer;
    for (const NetEvent& e : events) {
        if (e.type == NetEvent::Type::Disconnected) {
            if (authority) {
                const auto it = std::find_if(m_players.begin(), m_players.end(), [&](const SessionPlayer& p) { return p.peer == e.peer; });
                if (it != m_players.end()) { m_players.erase(it), Roster(); }
            } else if (e.peer == m_server) {
                m_endReason = m_endReason.empty() ? "the server closed the connection" : m_endReason;
                m_role = Role::Offline, m_players.clear(), m_localPlayer = 0xff;
                return false;
            }
            continue;
        }
        if (e.type != NetEvent::Type::Message || e.payload.empty()) {
            if (e.type == NetEvent::Type::Connected && !authority) { // say hello once the connection is up
                std::vector<std::byte> hello{std::byte{kHello}};
                Put(hello, kProtocol), PutString(hello, m_name);
                m_transport->Send(m_server, 0, hello);
            }
            continue;
        }
        In in{e.payload};
        const auto type = std::uint8_t(e.payload[0]);
        if (authority && type == kHello) {
            const std::uint32_t version = in.Get<std::uint32_t>();
            const std::string name = in.String();
            if (!in.ok || version != kProtocol || m_players.size() >= 8) { m_transport->Disconnect(e.peer); continue; } // wrong version / full
            std::uint8_t id = 0;
            while (std::any_of(m_players.begin(), m_players.end(), [&](const SessionPlayer& p) { return p.id == id; })) { ++id; }
            m_players.push_back({id, e.peer, 0, name});
            std::vector<std::byte> welcome{std::byte{kWelcome}};
            Put(welcome, id), Put(welcome, m_desc.seed), Put(welcome, m_desc.tickRate), Put(welcome, m_tick);
            m_transport->Send(e.peer, 0, welcome);
            Roster();
        } else if (authority && type == kInput && m_replicator) {
            // Only the sender's own player ids are accepted (no driving someone else's car).
            const auto owner = std::find_if(m_players.begin(), m_players.end(), [&](const SessionPlayer& p) { return p.peer == e.peer; });
            const std::uint8_t count = in.Get<std::uint8_t>();
            for (std::uint8_t k = 0; k < count && k < 8 && in.ok; ++k) {
                PlayerInputFrame f;
                f.tick = in.Get<std::uint32_t>(), f.player = in.Get<std::uint8_t>();
                const std::uint8_t n = in.Get<std::uint8_t>();
                for (std::uint8_t a = 0; a < n && a < 32 && in.ok; ++a) {
                    const std::uint64_t name = in.Get<std::uint64_t>();
                    const float value = in.Get<float>();
                    f.actions.push_back({NameId{name}, std::clamp(value, -1.0f, 1.0f)}); // (validity: actions are -1..1)
                }
                if (!in.ok || owner == m_players.end() || f.player != owner->id) { break; }
                std::vector<PlayerInputFrame> have;
                m_replicator->InputsForTick(f.tick, have);
                if (std::none_of(have.begin(), have.end(), [&](const PlayerInputFrame& h) { return h.player == f.player; })) { m_replicator->SubmitLocalInput(f); }
            }
        } else if (!authority && type == kWelcome) {
            m_localPlayer = in.Get<std::uint8_t>(), m_desc.seed = in.Get<std::uint64_t>(), m_desc.tickRate = in.Get<std::uint32_t>(), m_tick = in.Get<std::uint32_t>();
            if (!in.ok) { m_localPlayer = 0xff; }
        } else if (!authority && type == kRoster) {
            m_players.clear();
            const std::uint8_t n = in.Get<std::uint8_t>();
            for (std::uint8_t k = 0; k < n && in.ok; ++k) {
                SessionPlayer p;
                p.id = in.Get<std::uint8_t>(), p.name = in.String();
                if (in.ok) { m_players.push_back(std::move(p)); }
            }
        } else if (!authority && type == kSnapshot && m_replicator) {
            BitReader reader(std::span(e.payload).subspan(1));
            if (m_replicator->ReadSnapshot(reader)) { m_confirmedTick = m_tick; }
        } else if (authority && type == kBye) {
            m_transport->Disconnect(e.peer);
        }
    }
    return true;
}

void NetSession::SendInput(const PlayerInputFrame& frame) {
    if (m_role != Role::Client || m_localPlayer == 0xff) { return; }
    if (!m_recentInputs) { m_recentInputs = new std::vector<PlayerInputFrame>(); }
    m_recentInputs->push_back(frame);
    if (m_recentInputs->size() > 4) { m_recentInputs->erase(m_recentInputs->begin()); } // the last 4 ticks: loss-tolerant
    std::vector<std::byte> out{std::byte{kInput}};
    Put(out, std::uint8_t(m_recentInputs->size()));
    for (const PlayerInputFrame& f : *m_recentInputs) { PutInput(out, f); }
    m_transport->Send(m_server, 1, out);
}

void NetSession::SendSnapshots(std::uint32_t tick) {
    if ((m_role != Role::Server && m_role != Role::ListenServer) || !m_replicator) { return; }
    m_tick = tick;
    for (const SessionPlayer& p : m_players) {
        if (!p.peer.IsValid()) { continue; }
        BitWriter w;
        m_replicator->WriteSnapshot(p.peer, tick, w);
        std::vector<std::byte> out{std::byte{kSnapshot}};
        out.insert(out.end(), w.Bytes().begin(), w.Bytes().end());
        m_transport->Send(p.peer, 1, out);
    }
}

} // namespace macro::net
