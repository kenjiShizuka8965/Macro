#pragma once
#include <memory>
#include <vector>

#include "macro/core/Module.hpp"
#include "macro/net/INetTransport.hpp"
#include "macro/net/Replication.hpp"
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

private:
    std::unique_ptr<INetTransport> m_transport;
    std::unique_ptr<EcsReplicator> m_replicator;
    std::unique_ptr<NetSession> m_session;
    bool m_reported = false;
    std::vector<std::uint8_t> m_known;   ///< player ids seen last frame (PlayerJoined / PlayerLeft events)
    double m_snapshotClock = 0.0;        ///< authority: time towards the next snapshot (SessionDesc::tickRate)
    std::uint32_t m_tick = 0;
    std::uint32_t m_tickRate = 60;
    bool m_welcomed = false;
};

} // namespace macro::net
