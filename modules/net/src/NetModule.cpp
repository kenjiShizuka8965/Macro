// The net module: our UDP transport and the World's replicator with a NetSession (or a RollbackSession: UseRollback),
// started from the engine config (--server / --connect). Polls every frame; games find ISession (and IReplicator) in
// the services. A headless host with --server is the dedicated server (no window, renderer or audio: net + physics +
// files + game logic).
#include "macro/net/PeerTransport.hpp"
#include "macro/net/NetModule.hpp"
#include <algorithm>

#include "macro/core/Log.hpp"
#include "macro/core/Services.hpp"

namespace macro::net {

NetModule::NetModule(std::unique_ptr<INetTransport> transport) : m_transport(std::move(transport)) {}
NetModule::~NetModule() = default;

void NetModule::UseRollback(IRollbackGame& game, std::size_t inputBytes, std::function<void(std::span<std::byte>)> readInput) {
    m_rollbackGame = &game, m_inputBytes = std::min(inputBytes, RollbackSession::kMaxInputBytes), m_readInput = std::move(readInput);
}

bool NetModule::Initialize(EngineContext& ctx) {
    const EngineConfig& config = *ctx.config;
    if (config.netServerPort == 0 && config.netConnect.empty()) { return true; } // offline: nothing to do
    if (!m_transport) {
#if defined(__wasm__)
        if (ctx.log) { ctx.log->Error("Net", "no UDP transport in the browser (WebSocket / WebRTC transports: not yet)"); }
        return true;
#else
        m_transport = std::make_unique<PeerTransport>(); // (our own UDP stack: encrypted, client-server and P2P)
#endif
    }
    if (m_rollbackGame) { // peer-to-peer rollback: no replicated world
        m_rollback = std::make_unique<RollbackSession>(*m_transport, *m_rollbackGame, m_inputBytes);
        SessionDesc desc;
        desc.topology = Topology::PeerToPeer, desc.seed = config.seed;
        m_tickRate = desc.tickRate;
        const bool ok = config.netServerPort ? (desc.port = config.netServerPort, m_rollback->Host(desc)) : (desc.address = config.netConnect, m_rollback->Join(desc));
        if (ctx.log) { ctx.log->Info("Net", "rollback: {} {}", ok ? (config.netServerPort ? "hosting on port" : "joining") : "cannot start", config.netServerPort ? std::to_string(config.netServerPort) : config.netConnect); }
        if (!ok) { m_rollback.reset(); return true; }
        m_input.assign(m_inputBytes, std::byte{0});
        if (ctx.services) { ctx.services->Provide<ISession>(m_rollback.get()); }
        return true;
    }
    if (!ctx.world) { return false; }
    m_replicator = std::make_unique<EcsReplicator>(*ctx.world, *m_transport);
    m_session = std::make_unique<NetSession>(*m_transport, m_replicator.get());
    SessionDesc desc;
    desc.seed = config.seed;
    m_tickRate = desc.tickRate;
    bool ok;
    if (config.netServerPort) {
        desc.port = config.netServerPort;
        ok = m_session->Host(desc);
        if (ctx.log) { ctx.log->Info("Net", "{} UDP port {}{}", ok ? "hosting on" : "cannot host on (in use?)", desc.port, config.headless ? " (dedicated server)" : ""); }
    } else {
        desc.address = config.netConnect;
        ok = m_session->Join(desc);
        if (ctx.log) { ctx.log->Info("Net", "{} {}", ok ? "joining" : "cannot reach", desc.address); }
    }
    if (!ok) { m_session.reset(), m_replicator.reset(); return true; } // (the game still runs, offline)
    if (ctx.services) {
        ctx.services->Provide<ISession>(m_session.get());
        ctx.services->Provide<IReplicator>(m_replicator.get());
    }
    return true;
}

void NetModule::Shutdown(EngineContext& ctx) {
    if (ctx.services && m_session) { ctx.services->Revoke<ISession>(), ctx.services->Revoke<IReplicator>(); }
    if (ctx.services && m_rollback) { ctx.services->Revoke<ISession>(); }
    if (m_session) { m_session->Leave(); }
    if (m_rollback) { m_rollback->Leave(); }
    m_session.reset(), m_replicator.reset(), m_rollback.reset(), m_transport.reset();
}

void NetModule::TickRollback(EngineContext& ctx) {
    RollbackSession& r = *m_rollback;
    const bool alive = r.Poll();
    if (!alive && !r.EndReason().empty() && !m_reported) {
        m_reported = true;
        if (ctx.log) { ctx.log->Warn("Net", "session ended: {}", r.EndReason()); }
        if (ctx.events) { ctx.events->Publish(SessionEndedEvent{r.EndReason()}); }
    }
    ReportPlayers(ctx, r);
    if (!alive || !r.Started() || !ctx.time) { return; }
    m_rollbackClock += ctx.time->unscaledDeltaTime;
    const double period = (1.0 / double(std::max<std::uint32_t>(m_tickRate, 1))) * (1.0 + 0.01 * double(std::max(0, r.TicksAhead() - 2)));
    if (m_rollbackClock > period * 8) { m_rollbackClock = period * 8; } // (after a hitch: catch up a little, not a burst)
    while (m_rollbackClock >= period) {
        std::fill(m_input.begin(), m_input.end(), std::byte{0});
        if (m_readInput) { m_readInput(m_input); }
        r.SetLocalInput(m_input);
        if (!r.Tick()) { break; } // (waiting for a slow peer: the clock keeps its debt)
        m_rollbackClock -= period;
    }
}

void NetModule::ReportPlayers(EngineContext& ctx, const ISession& session) {
    // Who came and went since the last frame -> PlayerJoinedEvent / PlayerLeftEvent (and a log line for tests).
    std::vector<std::uint8_t> now;
    for (const SessionPlayer& p : session.Players()) {
        now.push_back(p.id);
        if (std::find(m_known.begin(), m_known.end(), p.id) == m_known.end()) {
            if (ctx.log) { ctx.log->Info("Net", "player {} joined{}{}", p.id, p.name.empty() ? "" : ": ", p.name); }
            if (ctx.events) { ctx.events->Publish(PlayerJoinedEvent{p}); }
        }
    }
    for (std::uint8_t id : m_known) {
        if (std::find(now.begin(), now.end(), id) == now.end()) {
            if (ctx.log) { ctx.log->Info("Net", "player {} left", id); }
            if (ctx.events) { ctx.events->Publish(PlayerLeftEvent{id}); }
        }
    }
    m_known = std::move(now);
}

void NetModule::BeginFrame(EngineContext& ctx) {
    if (m_rollback) { TickRollback(ctx); return; }
    if (!m_session) { return; }
    if (!m_session->Poll() && !m_session->EndReason().empty() && !m_reported) {
        m_reported = true;
        if (ctx.log) { ctx.log->Warn("Net", "session ended: {}", m_session->EndReason()); }
        if (ctx.events) { ctx.events->Publish(SessionEndedEvent{m_session->EndReason()}); }
    }
    ReportPlayers(ctx, *m_session);
    if (!m_welcomed && m_session->Connected() && m_session->GetRole() == Role::Client) {
        m_welcomed = true;
        if (ctx.log) { ctx.log->Info("Net", "connected as player {}", m_session->LocalPlayer()); }
    }
    // The authority sends snapshots of the replicated world at the session's tick rate.
    const Role role = m_session->GetRole();
    if ((role == Role::Server || role == Role::ListenServer) && ctx.time) {
        m_snapshotClock += ctx.time->unscaledDeltaTime;
        const double period = 1.0 / double(std::max<std::uint32_t>(m_tickRate, 1));
        if (m_snapshotClock > period * 4) { m_snapshotClock = period; } // (after a stall: one snapshot, not a burst)
        while (m_snapshotClock >= period) {
            m_snapshotClock -= period;
            m_session->SendSnapshots(++m_tick);
        }
    }
}

} // namespace macro::net
