// P2P rollback sessions (Rollback.hpp). Channel 0 (reliable): Hello, Welcome, Roster, Start, Bye. Channel 1
// (unreliable): Inputs = one player's inputs from the oldest tick some peer still lacks, plus that player's view of
// everyone's progress (acks) and its newest confirmed-state checksum. The host relays each client's Inputs to the
// other clients unchanged.
#include "macro/net/Rollback.hpp"

#include <algorithm>
#include <cstring>

namespace macro::net {

namespace {
enum Msg : std::uint8_t { kHello = 1, kWelcome, kRoster, kStart, kBye, kInputs };
constexpr std::uint32_t kProtocol = 0x4d520001; // "MR" v1
constexpr std::uint32_t kMaxTicksPerMessage = 32;
constexpr std::uint32_t kNone = ~0u;

template <typename T> void Put(std::vector<std::byte>& out, T v) {
    const auto* p = reinterpret_cast<const std::byte*>(&v);
    out.insert(out.end(), p, p + sizeof(T));
}
void PutString(std::vector<std::byte>& out, const std::string& s) {
    const std::size_t n = std::min<std::size_t>(s.size(), 63);
    Put(out, std::uint8_t(n));
    out.insert(out.end(), reinterpret_cast<const std::byte*>(s.data()), reinterpret_cast<const std::byte*>(s.data()) + n);
}
struct In {
    std::span<const std::byte> b;
    std::size_t at = 1;
    bool ok = true;
    template <typename T> T Get() {
        T v{};
        if (at + sizeof(T) > b.size()) { ok = false; return v; }
        std::memcpy(&v, b.data() + at, sizeof(T)), at += sizeof(T);
        return v;
    }
    std::span<const std::byte> Bytes(std::size_t n) {
        if (at + n > b.size()) { ok = false; return {}; }
        const auto s = b.subspan(at, n);
        at += n;
        return s;
    }
    std::string String() {
        const auto s = Bytes(Get<std::uint8_t>());
        return ok ? std::string(reinterpret_cast<const char*>(s.data()), s.size()) : std::string();
    }
};
std::uint64_t Fnv(std::span<const std::byte> bytes) {
    std::uint64_t h = 1469598103934665603ull;
    for (std::byte b : bytes) { h = (h ^ std::uint64_t(b)) * 1099511628211ull; }
    return h;
}
} // namespace

RollbackSession::RollbackSession(INetTransport& transport, IRollbackGame& game, std::size_t inputBytes)
    : m_transport(&transport), m_game(&game), m_inputBytes(std::clamp<std::size_t>(inputBytes, 1, kMaxInputBytes)),
      m_inputs(kWindow * 8 * m_inputBytes), m_used(kWindow * 8 * m_inputBytes), m_states(kWindow) {}
RollbackSession::~RollbackSession() { Leave(); }

bool RollbackSession::Host(const SessionDesc& desc) {
    if (desc.topology != Topology::PeerToPeer || !m_transport->Listen(desc.port, {})) { return false; }
    m_desc = desc, m_role = Role::Peer, m_local = 0;
    m_players = {SessionPlayer{0, {}, 0, m_name}};
    return true;
}

bool RollbackSession::Join(const SessionDesc& desc) {
    if (desc.topology != Topology::PeerToPeer) { return false; }
    const PeerId host = m_transport->Connect(desc.address.empty() ? "127.0.0.1:" + std::to_string(desc.port) : desc.address, {});
    if (!host.IsValid()) { return false; }
    m_desc = desc, m_role = Role::Peer, m_local = 0xff;
    m_remotes = {Remote{host, 0}};
    return true;
}

void RollbackSession::Leave() {
    for (const Remote& r : m_remotes) { m_transport->Disconnect(r.peer); }
    m_remotes.clear(), m_players.clear(), m_role = Role::Offline, m_started = false, m_local = 0xff;
}

void RollbackSession::End(std::string reason) {
    if (m_endReason.empty()) { m_endReason = std::move(reason); }
    Leave();
}

void RollbackSession::Roster() {
    std::vector<std::byte> msg{std::byte{kRoster}};
    Put(msg, std::uint8_t(m_players.size()));
    for (const SessionPlayer& p : m_players) { Put(msg, p.id), PutString(msg, p.name); }
    for (const Remote& r : m_remotes) { m_transport->Send(r.peer, 0, msg); }
}

void RollbackSession::Start() {
    if (m_local != 0 || m_started) { return; }
    const std::vector<std::byte> msg{std::byte{kStart}};
    for (const Remote& r : m_remotes) { m_transport->Send(r.peer, 0, msg); }
    Begin();
}

void RollbackSession::Begin() {
    m_started = true;
    m_desc.inputDelayTicks = std::min<std::uint32_t>(m_desc.inputDelayTicks, 8);
    m_desc.maxRollbackTicks = std::clamp<std::uint32_t>(m_desc.maxRollbackTicks, 1, 24);
    m_known.fill(kNone);
    for (const SessionPlayer& p : m_players) { m_known[p.id] = m_desc.inputDelayTicks; } // ticks < delay: no input (zeros)
    for (auto& a : m_acks) { a = m_known; }
}

bool RollbackSession::Poll() {
    if (m_role == Role::Offline) { return m_endReason.empty(); }
    std::vector<NetEvent> events;
    m_transport->Poll(events);
    const bool host = m_local == 0;
    for (NetEvent& e : events) {
        if (e.type == NetEvent::Type::Connected) {
            if (!host) { // reached the host: introduce ourselves
                std::vector<std::byte> hello{std::byte{kHello}};
                Put(hello, kProtocol), Put(hello, std::uint8_t(m_inputBytes)), PutString(hello, m_name);
                m_transport->Send(e.peer, 0, hello);
            }
            continue;
        }
        auto remote = std::find_if(m_remotes.begin(), m_remotes.end(), [&](const Remote& r) { return r.peer == e.peer; });
        if (e.type == NetEvent::Type::Disconnected) {
            if (!host) { End(m_started ? "the host left" : "cannot reach the host"); return false; }
            if (remote == m_remotes.end()) { continue; }
            const std::uint8_t id = remote->player;
            m_remotes.erase(remote);
            if (m_started) { End("a player left"); return false; } // (a lockstep game cannot go on without their inputs)
            std::erase_if(m_players, [&](const SessionPlayer& p) { return p.id == id; });
            Roster();
            continue;
        }
        if (e.payload.empty()) { continue; }
        In in{e.payload};
        const auto type = std::uint8_t(e.payload[0]);
        if (host && type == kHello && remote == m_remotes.end()) {
            const std::uint32_t protocol = in.Get<std::uint32_t>();
            const std::size_t bytes = in.Get<std::uint8_t>();
            std::string name = in.String();
            std::uint8_t id = 0;
            while (std::any_of(m_players.begin(), m_players.end(), [&](const SessionPlayer& p) { return p.id == id; })) { ++id; }
            if (!in.ok || protocol != kProtocol || bytes != m_inputBytes || m_started || id >= 8) {
                m_transport->Send(e.peer, 0, std::vector<std::byte>{std::byte{kBye}});
                m_transport->Disconnect(e.peer);
                continue;
            }
            m_remotes.push_back(Remote{e.peer, id});
            m_players.push_back(SessionPlayer{id, e.peer, 0, std::move(name)});
            std::vector<std::byte> welcome{std::byte{kWelcome}};
            Put(welcome, id), Put(welcome, m_desc.seed), Put(welcome, m_desc.tickRate), Put(welcome, m_desc.inputDelayTicks), Put(welcome, m_desc.maxRollbackTicks);
            m_transport->Send(e.peer, 0, welcome);
            Roster();
        } else if (!host && type == kWelcome) {
            const auto id = in.Get<std::uint8_t>();
            const auto seed = in.Get<std::uint64_t>();
            const auto rate = in.Get<std::uint32_t>(), delay = in.Get<std::uint32_t>(), rollback = in.Get<std::uint32_t>();
            if (in.ok && id < 8) { m_local = id, m_desc.seed = seed, m_desc.tickRate = rate, m_desc.inputDelayTicks = delay, m_desc.maxRollbackTicks = rollback; }
        } else if (!host && type == kRoster) {
            const std::size_t n = in.Get<std::uint8_t>();
            std::vector<SessionPlayer> players;
            for (std::size_t i = 0; i < n && i < 8 && in.ok; ++i) {
                SessionPlayer p;
                p.id = in.Get<std::uint8_t>(), p.name = in.String();
                if (p.id < 8) { players.push_back(std::move(p)); }
            }
            if (in.ok && !m_started) { m_players = std::move(players); }
        } else if (!host && type == kStart && m_local != 0xff && !m_started) {
            Begin();
        } else if (type == kBye) {
            End("refused by the host (full, started, or another version)");
            return false;
        } else if (type == kInputs && m_started) {
            const auto player = in.Get<std::uint8_t>();
            const auto first = in.Get<std::uint32_t>();
            const std::uint32_t count = in.Get<std::uint8_t>();
            const auto inputs = in.Bytes(std::size_t(count) * m_inputBytes);
            std::array<std::uint32_t, 8> acks{};
            for (auto& a : acks) { a = in.Get<std::uint32_t>(); }
            const auto hashTick = in.Get<std::uint32_t>();
            const auto hash = in.Get<std::uint64_t>();
            if (!in.ok || player >= 8 || player == m_local || m_known[player] == kNone || count > kMaxTicksPerMessage) { continue; }
            if (host && (remote == m_remotes.end() || remote->player != player)) { continue; } // clients speak only for themselves
            for (std::uint32_t i = 0; i < count; ++i) { Receive(player, first + i, inputs.subspan(std::size_t(i) * m_inputBytes, m_inputBytes)); }
            for (std::size_t b = 0; b < 8; ++b) {
                if (m_known[b] != kNone && acks[b] != kNone) { m_acks[player][b] = std::max(m_acks[player][b], acks[b]); }
            }
            if (hashTick > m_peerHashTick) { m_peerHashTick = hashTick, m_peerHash = hash; }
            if (host) { // relay to the other clients
                for (const Remote& r : m_remotes) {
                    if (r.peer != e.peer) { m_transport->Send(r.peer, 1, e.payload); }
                }
            }
        }
    }
    return m_endReason.empty();
}

void RollbackSession::Receive(std::uint8_t player, std::uint32_t tick, std::span<const std::byte> input) {
    if (tick != m_known[player] || tick >= m_confirmed + kWindow - 1) { return; } // only the next one, inside the window
    std::memcpy(InputAt(player, tick), input.data(), m_inputBytes);
    if (tick < m_tick && std::memcmp(m_used.data() + (InputAt(player, tick) - m_inputs.data()), input.data(), m_inputBytes) != 0) {
        m_rollbackFrom = std::min(m_rollbackFrom, tick); // we guessed wrong: rewind there on the next Tick
    }
    m_known[player] = tick + 1;
}

void RollbackSession::SetLocalInput(std::span<const std::byte> input) {
    if (!m_started) { return; }
    const std::uint32_t tick = m_tick + m_desc.inputDelayTicks;
    if (m_known[m_local] != tick) { return; } // already given (waiting): it stands
    std::byte* slot = InputAt(m_local, tick);
    std::memset(slot, 0, m_inputBytes);
    std::memcpy(slot, input.data(), std::min(input.size(), m_inputBytes));
    m_known[m_local] = tick + 1;
}

void RollbackSession::Simulate(std::uint32_t tick) {
    std::uint8_t top = 0;
    for (const SessionPlayer& p : m_players) {
        top = std::max<std::uint8_t>(top, std::uint8_t(p.id + 1));
        if (tick >= m_known[p.id]) { std::memcpy(InputAt(p.id, tick), InputAt(p.id, m_known[p.id] - 1), m_inputBytes); } // predict
    }
    std::vector<std::byte> inputs(std::size_t(top) * m_inputBytes);
    for (const SessionPlayer& p : m_players) {
        std::memcpy(inputs.data() + std::size_t(p.id) * m_inputBytes, InputAt(p.id, tick), m_inputBytes);
        std::memcpy(m_used.data() + (InputAt(p.id, tick) - m_inputs.data()), InputAt(p.id, tick), m_inputBytes);
    }
    m_game->Advance(tick, inputs);
}

bool RollbackSession::Tick() {
    if (!m_started) { return false; }
    if (m_known[m_local] <= m_tick + m_desc.inputDelayTicks) { // no input this tick: repeat the last one
        std::vector<std::byte> last(InputAt(m_local, m_known[m_local] - 1), InputAt(m_local, m_known[m_local] - 1) + m_inputBytes);
        SetLocalInput(last);
    }
    if (m_rollbackFrom < m_tick) { // rewind to the oldest misprediction and simulate back to now
        ++m_stats.rollbacks;
        m_game->LoadState(m_states[m_rollbackFrom % kWindow]);
        for (std::uint32_t t = m_rollbackFrom; t < m_tick; ++t) {
            if (t != m_rollbackFrom) { m_states[t % kWindow].clear(), m_game->SaveState(m_states[t % kWindow]); }
            Simulate(t);
            ++m_stats.resimulated;
        }
    }
    m_rollbackFrom = kNone;
    m_confirmed = kNone;
    for (const SessionPlayer& p : m_players) { m_confirmed = std::min(m_confirmed, m_known[p.id]); }
    // Checksums of the states that no input can change any more (state t depends on inputs < t).
    for (; m_hashedUpTo <= std::min(m_confirmed, m_tick); ++m_hashedUpTo) {
        if (m_hashedUpTo == m_tick) { // (not saved yet: save it now, Simulate below reuses it)
            m_states[m_tick % kWindow].clear(), m_game->SaveState(m_states[m_tick % kWindow]);
        }
        m_hashes[m_hashedUpTo % kWindow] = Fnv(m_states[m_hashedUpTo % kWindow]);
    }
    if (m_peerHashTick && !m_stats.desyncTick && m_peerHashTick < m_hashedUpTo && m_peerHashTick + kWindow > m_hashedUpTo &&
        m_hashes[m_peerHashTick % kWindow] != m_peerHash) {
        m_stats.desyncTick = m_peerHashTick;
    }
    bool advanced = false;
    if (m_tick < m_confirmed + m_desc.maxRollbackTicks) {
        if (m_hashedUpTo <= m_tick) { m_states[m_tick % kWindow].clear(), m_game->SaveState(m_states[m_tick % kWindow]); }
        Simulate(m_tick);
        ++m_tick, advanced = true;
    } else {
        ++m_stats.stalls;
    }
    SendInputs();
    return advanced;
}

void RollbackSession::SendInputs() {
    std::uint32_t from = m_known[m_local];
    for (const SessionPlayer& p : m_players) {
        if (p.id != m_local) { from = std::min(from, m_acks[p.id][m_local]); }
    }
    from = std::max(from, m_known[m_local] > kWindow / 2 ? m_known[m_local] - kWindow / 2 : 0u);
    const std::uint32_t count = std::min(m_known[m_local] - from, kMaxTicksPerMessage);
    std::vector<std::byte> msg{std::byte{kInputs}};
    Put(msg, m_local), Put(msg, from), Put(msg, std::uint8_t(count));
    for (std::uint32_t t = from; t < from + count; ++t) { msg.insert(msg.end(), InputAt(m_local, t), InputAt(m_local, t) + m_inputBytes); }
    for (std::uint32_t k : m_known) { Put(msg, k); }
    const std::uint32_t hashTick = m_hashedUpTo ? m_hashedUpTo - 1 : 0;
    Put(msg, hashTick), Put(msg, m_hashes[hashTick % kWindow]);
    for (const Remote& r : m_remotes) { m_transport->Send(r.peer, 1, msg); }
}

int RollbackSession::TicksAhead() const {
    std::uint32_t slowest = kNone;
    for (const SessionPlayer& p : m_players) {
        if (p.id != m_local) { slowest = std::min(slowest, m_known[p.id]); }
    }
    if (slowest == kNone) { return 0; }
    return int(m_tick) - (int(slowest) - int(m_desc.inputDelayTicks));
}

} // namespace macro::net
