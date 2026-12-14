#pragma once
// Networking, layer 2: who is in the game and who decides. DESIGNED INTERFACE - not implemented yet.
//
// Two topologies over the same transport:
//  * Centralised (client-server): one authority - a dedicated server or a player's "listen server" -
//    runs the simulation. Clients send their inputs, the authority sends back state snapshots and
//    events (Replication.hpp). Cheating-resistant; tolerant of different frame rates and late joiners.
//  * Peer-to-peer (deterministic): every peer runs the full simulation and only *inputs* travel, in a
//    full mesh. The engine's fixed step, seeded PCG32 streams and Box2D's deterministic solver
//    (NFR-05, NFR-19) make the worlds stay identical. Rollback (predict remote inputs, rewind and
//    re-simulate when they arrive) hides latency; World snapshots make rewinding cheap because
//    components are trivially copyable (NFR-07).
#include <cstdint>
#include <span>
#include <string>
#include <vector>
#include "macro/core/NonCopyable.hpp"
#include "macro/net/INetTransport.hpp"

namespace macro::net {

enum class Topology : std::uint8_t { ClientServer, PeerToPeer };
enum class Role : std::uint8_t { Offline, Server, ListenServer, Client, Peer };

/// A player taking part, local or remote. Several local players can share one peer (split-screen
/// online), so players and peers are different things.
struct SessionPlayer {
    std::uint8_t id = 0;   ///< 0..7, stable for the session
    PeerId peer{};         ///< invalid for players on this machine
    std::uint8_t localIndex = 0; ///< index among that machine's local players (LocalPlayers.hpp)
    std::string name;
};

struct SessionDesc {
    Topology topology = Topology::ClientServer;
    std::uint16_t port = 27015;
    std::string address;            ///< empty: host / listen
    std::uint32_t tickRate = 60;    ///< snapshot (client-server) or input (P2P) rate
    std::uint32_t inputDelayTicks = 2;    ///< P2P: inputs are scheduled this far ahead
    std::uint32_t maxRollbackTicks = 8;   ///< P2P: how far a late input may rewind
    std::uint64_t seed = 0;         ///< chosen by the host, sent to everyone: same tracks, same AI
};

/// Published on the engine's EventBus by the net module.
struct PlayerJoinedEvent { SessionPlayer player; };
struct PlayerLeftEvent { std::uint8_t id = 0; };
struct SessionEndedEvent { std::string reason; };

class ISession : public NonCopyable {
public:
    virtual ~ISession() = default;
    virtual bool Host(const SessionDesc& desc) = 0;
    virtual bool Join(const SessionDesc& desc) = 0;
    virtual void Leave() = 0;
    virtual Role GetRole() const = 0;
    virtual std::span<const SessionPlayer> Players() const = 0;
    /// The tick the simulation is at (equal on every peer in P2P once inputs are confirmed).
    virtual std::uint32_t CurrentTick() const = 0;
    /// P2P: the newest tick for which every player's input is known (no rollback can reach it).
    virtual std::uint32_t ConfirmedTick() const = 0;
};

// ---- Planned backend (declared for the design; not implemented yet) -------------------------------
/// Both topologies over any INetTransport: client-server (authority + snapshots) or P2P (inputs + rollback).
class NetSession final : public ISession {
public:
    explicit NetSession(INetTransport& transport);
    bool Host(const SessionDesc& desc) override;
    bool Join(const SessionDesc& desc) override;
    void Leave() override;
    Role GetRole() const override;
    std::span<const SessionPlayer> Players() const override;
    std::uint32_t CurrentTick() const override;
    std::uint32_t ConfirmedTick() const override;
private:
    INetTransport* m_transport;
    SessionDesc m_desc;
    Role m_role = Role::Offline;
    std::vector<SessionPlayer> m_players;
    std::uint32_t m_tick = 0, m_confirmedTick = 0;
};
} // namespace macro::net
