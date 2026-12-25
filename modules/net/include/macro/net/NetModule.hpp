#pragma once
#include <functional>
#include <memory>
#include <span>
#include <vector>

#include "macro/core/Module.hpp"
#include "macro/net/INetTransport.hpp"
#include "macro/net/Replication.hpp"
#include "macro/net/Rollback.hpp"
#include "macro/net/Session.hpp"

namespace macro::net {

/// Networking for a host: --server [port] / --connect host:port (EngineConfig). Registers ISession and IReplicator.
class NetModule final : public IModule {
public:
    explicit NetModule(std::unique_ptr<INetTransport> transport = nullptr); ///< null: ENet (desktop)
    ~NetModule() override;
    std::string_view Name() const override { return "Net"; }
    bool Initialize(EngineContext& ctx) override;
    void Shutdown(EngineContext& ctx) override;
    void BeginFrame(EngineContext& ctx) override;
    NetSession* Session() const { return m_session.get(); }

    /// Peer-to-peer rollback instead of client-server replication (call before Initialize). The module then runs a
    /// RollbackSession (registered as ISession): it polls it every frame and, once started, ticks it at the session's
    /// tick rate - `readInput` fills this machine's input for the next tick (inputBytes), the game's Advance runs
    /// inside. The clock slows by 1 % per tick beyond 2 that this machine is ahead of the slowest peer, so nobody
    /// keeps stalling. The host starts the match with Rollback()->Start().
    void UseRollback(IRollbackGame& game, std::size_t inputBytes, std::function<void(std::span<std::byte>)> readInput);
    RollbackSession* Rollback() const { return m_rollback.get(); }

private:
    void ReportPlayers(EngineContext& ctx, const ISession& session);
    void TickRollback(EngineContext& ctx);
    std::unique_ptr<INetTransport> m_transport;
    std::unique_ptr<EcsReplicator> m_replicator;
    std::unique_ptr<NetSession> m_session;
    bool m_reported = false;
    std::vector<std::uint8_t> m_known;   ///< player ids seen last frame (PlayerJoined / PlayerLeft events)
    double m_snapshotClock = 0.0;        ///< authority: time towards the next snapshot (SessionDesc::tickRate)
    std::uint32_t m_tick = 0;
    std::uint32_t m_tickRate = 60;
    bool m_welcomed = false;
    // rollback mode (UseRollback)
    IRollbackGame* m_rollbackGame = nullptr;
    std::size_t m_inputBytes = 0;
    std::function<void(std::span<std::byte>)> m_readInput;
    std::unique_ptr<RollbackSession> m_rollback;
    std::vector<std::byte> m_input;
    double m_rollbackClock = 0.0;
};

} // namespace macro::net
