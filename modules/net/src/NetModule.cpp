// The net module: an ENet transport, the World's replicator and a NetSession, started from the engine config
// (--server / --connect). Polls every frame; games find ISession and IReplicator in the services. A headless host
// with --server is the dedicated server (no window, renderer or audio: net + physics + files + game logic).
#include "macro/net/NetModule.hpp"

#include "macro/core/Log.hpp"
#include "macro/core/Services.hpp"

namespace macro::net {

NetModule::NetModule(std::unique_ptr<INetTransport> transport) : m_transport(std::move(transport)) {}
NetModule::~NetModule() = default;

bool NetModule::Initialize(EngineContext& ctx) {
    const EngineConfig& config = *ctx.config;
    if (config.netServerPort == 0 && config.netConnect.empty()) { return true; } // offline: nothing to do
    if (!m_transport) {
#if defined(__wasm__)
        if (ctx.log) { ctx.log->Error("Net", "no UDP transport in the browser (WebSocket / WebRTC transports: not yet)"); }
        return true;
#else
        m_transport = std::make_unique<EnetTransport>();
#endif
    }
    if (!ctx.world) { return false; }
    m_replicator = std::make_unique<EcsReplicator>(*ctx.world, *m_transport);
    m_session = std::make_unique<NetSession>(*m_transport, m_replicator.get());
    SessionDesc desc;
    desc.seed = config.seed;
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
    if (m_session) { m_session->Leave(); }
    m_session.reset(), m_replicator.reset(), m_transport.reset();
}

void NetModule::BeginFrame(EngineContext& ctx) {
    if (m_session && !m_session->Poll() && !m_session->EndReason().empty() && !m_reported) {
        m_reported = true;
        if (ctx.log) { ctx.log->Warn("Net", "session ended: {}", m_session->EndReason()); }
    }
}

} // namespace macro::net
