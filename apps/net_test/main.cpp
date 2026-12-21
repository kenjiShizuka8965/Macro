// net_test: two real processes talking over UDP (ENet) through the engine's net module, for CI.
//
//   net_test --server 27100 --headless --movers 500              # the authority: spawns movers, sends snapshots
//   net_test --connect 127.0.0.1:27100 --headless --seconds 8    # a client: checks it receives and follows them
//
// The server moves N "movers" on known paths (position = start + velocity * time). A client counts the replicated
// movers it has and checks that they move between snapshots; at the end it logs one verdict line:
//   [NetTest] PASS: 500 / 500 movers, 61 updates per second, ...      or   [NetTest] FAIL: ...
// and exits with 0 / 1. The server logs "[Net] player N joined" for each client and quits after --seconds too.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <string>
#include <unordered_map>
#include "macro/core/Ecs.hpp"
#include "macro/core/Format.hpp"
#include "macro/core/Log.hpp"
#include "macro/core/Module.hpp"
#include "macro/core/PlatformEvents.hpp"
#include "macro/core/Scheduler.hpp"
#include "macro/core/Services.hpp"
#include "macro/core/Utf8Path.hpp"
#include "macro/net/NetModule.hpp"
#include "macro/net/Replication.hpp"
#include "macro/runtime/CommandLine.hpp"
#include "macro/runtime/Engine.hpp"

using namespace macro;
using namespace macro::net;

namespace {

struct Mover {
    Vec2 start, velocity, position;
};

int g_movers = 500;
float g_seconds = 8.0f;
int g_verdict = 2; ///< 0 pass, 1 fail, 2 not decided (exit code)

class NetTest final : public IModule {
public:
    std::string_view Name() const override { return "Net test"; }

    bool Initialize(EngineContext& ctx) override {
        m_ctx = ctx;
        m_server = ctx.config->netServerPort != 0;
        auto* replicator = ctx.services->Get<IReplicator>();
        if (!replicator) { ctx.log->Error("NetTest", "no session (pass --server PORT or --connect HOST:PORT)"); g_verdict = 1; return false; }
        replicator->RegisterComponent(RawCodec<Mover>());
        if (m_server) {
            for (int i = 0; i < g_movers; ++i) {
                const Entity e = ctx.world->Create();
                const float a = float(i) * 2.399963f; // golden-angle spiral: distinct paths
                Mover m{{std::cos(a) * float(i % 50), std::sin(a) * float(i % 50)}, {std::cos(a * 3.0f), std::sin(a * 5.0f)}, {}};
                m.position = m.start;
                ctx.world->Add<Mover>(e, m);
                replicator->Replicate(e, 0xff);
            }
            ctx.log->Info("NetTest", "server: {} movers replicated", g_movers);
        } else {
            ctx.log->Info("NetTest", "client: waiting for {} movers", g_movers);
        }
        ctx.scheduler->Add("NetTest.Step", Phase::FixedUpdate, [this](World& w, const FrameTime& t) { Step(w, t); }, ctx.owner);
        return true;
    }

    void Shutdown(EngineContext&) override {}

private:
    void Step(World& w, const FrameTime& t) {
        m_time += t.fixedDeltaTime;
        if (m_server) {
            w.Each<Mover>([&](Entity, Mover& m) { m.position = m.start + m.velocity * float(m_time); });
        } else {
            int count = 0, moved = 0;
            w.Each<Replicated, Mover>([&](Entity, Replicated& r, Mover& m) {
                ++count;
                auto [it, fresh] = m_last.try_emplace(r.id.value, m.position);
                if (!fresh && (it->second.x != m.position.x || it->second.y != m.position.y)) { ++moved, it->second = m.position; }
                // On its path? position - start must point along velocity (any time t).
                const Vec2 d = m.position - m.start;
                const float cross = d.x * m.velocity.y - d.y * m.velocity.x;
                m_maxOffPath = std::max(m_maxOffPath, std::abs(cross));
            });
            if (count == g_movers && m_allAt < 0) {
                m_allAt = m_time;
                m_ctx.log->Info("NetTest", "client: all {} movers after {:.2f} s", count, m_time);
            }
            if (moved > 0) { ++m_updates; }
            m_count = count;
        }
        if (m_time >= g_seconds && !m_done) {
            m_done = true;
            if (m_server) {
                g_verdict = 0;
                m_ctx.log->Info("NetTest", "server: done after {:.1f} s", m_time);
            } else {
                const double ups = double(m_updates) / std::max(1e-3, m_time - std::max(0.0, m_allAt));
                const bool ok = m_count == g_movers && m_allAt >= 0 && ups > 5.0 && m_maxOffPath < 1e-2f;
                g_verdict = ok ? 0 : 1;
                m_ctx.log->Info("NetTest", "{}: {} / {} movers, first all after {:.2f} s, {:.0f} updates per second, largest off-path {:.4f}",
                                ok ? "PASS" : "FAIL", m_count, g_movers, m_allAt, ups, m_maxOffPath);
            }
            m_ctx.events->Publish(QuitRequestedEvent{});
        }
    }

    EngineContext m_ctx{};
    bool m_server = false, m_done = false;
    double m_time = 0.0, m_allAt = -1.0;
    int m_updates = 0, m_count = 0;
    float m_maxOffPath = 0.0f;
    std::unordered_map<std::uint32_t, Vec2> m_last;
};

} // namespace

int main(int argc, char** argv) {
    Utf8Args utf8Args(argc, argv);
    argc = utf8Args.Count(), argv = utf8Args.Argv();
    EngineConfig config;
    config.appName = "Net test";
    CommandLine cli("net_test", "Two processes over UDP: a server replicates moving entities, a client checks it receives them.");
    cli.Option("--movers", "N", "entities the server replicates (1..20000)", g_movers, 1, 20000)
        .Option("--seconds", "S", "how long to run before the verdict (1..120)", g_seconds, 1.0f, 120.0f)
        .Example("--server 27100 --headless", "the server")
        .Example("--connect 127.0.0.1:27100 --headless", "a client (start it after the server)");
    if (const auto exit = cli.Run(argc, argv, config)) { return *exit; }
    Engine engine(config);
    engine.AddModule(std::make_unique<NetModule>());
    engine.AddModule(std::make_unique<NetTest>());
    if (!engine.Initialize()) { return 1; }
    engine.Run();
    return g_verdict == 2 ? 1 : g_verdict;
}
