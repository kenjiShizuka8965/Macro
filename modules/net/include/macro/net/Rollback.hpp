#pragma once
// Peer-to-peer rollback (GGPO-style) for small, fast games (racing, fighting, 2..8 players): every machine runs the
// whole simulation from everyone's inputs. Your own input is applied a few ticks late (inputDelayTicks) to hide most
// latency; a remote input that has not arrived yet is predicted (= that player's last known input); when the real
// one differs, the game is rewound to that tick (LoadState) and re-simulated to now. Needs a deterministic game: the
// same inputs from the same state give the same state on every machine (fixed tick, no wall clock, seeded random,
// same float code; core/Random.hpp + fixed-step physics).
//
// Transport: the host relays (a star), so only the host needs an open port and peers never learn each other's
// addresses; a non-host pair pays two hops. (Direct mesh with NAT punch-through: with the online service, later.)
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "macro/net/INetTransport.hpp"
#include "macro/net/Session.hpp"

namespace macro::net {

/// What the game gives the rollback session. All three are called from RollbackSession::Tick, on one thread.
class IRollbackGame {
public:
    virtual ~IRollbackGame() = default;
    /// Copy everything the simulation reads into out (cleared already). Called once per simulated tick: keep it
    /// small and flat (a POD block or ECS component arrays), not pointers.
    virtual void SaveState(std::vector<std::byte>& out) = 0;
    virtual void LoadState(std::span<const std::byte> state) = 0;
    /// Simulate one tick. inputs holds every player's input (player id * inputBytes), in roster order by id.
    virtual void Advance(std::uint32_t tick, std::span<const std::byte> inputs) = 0;
};

struct RollbackStats {
    std::uint32_t rollbacks = 0;       ///< times the game was rewound
    std::uint32_t resimulated = 0;     ///< ticks simulated again because of rollbacks
    std::uint32_t stalls = 0;          ///< Tick() calls that waited for remote inputs (too far ahead)
    std::uint32_t desyncTick = 0;      ///< first tick whose state checksum differed between peers (0 = none)
};

class RollbackSession final : public ISession {
public:
    static constexpr std::size_t kMaxInputBytes = 32;
    static constexpr std::uint32_t kWindow = 64; ///< ticks of inputs / states kept (maxRollbackTicks is clamped to 24)

    RollbackSession(INetTransport& transport, IRollbackGame& game, std::size_t inputBytes);
    ~RollbackSession() override;
    bool Host(const SessionDesc& desc) override; ///< the host plays too (player 0)
    bool Join(const SessionDesc& desc) override;
    void Leave() override;
    Role GetRole() const override { return m_role; }
    std::span<const SessionPlayer> Players() const override { return m_players; }
    std::uint32_t CurrentTick() const override { return m_tick; }
    std::uint32_t ConfirmedTick() const override { return m_confirmed; }

    void SetLocalName(std::string name) { m_name = std::move(name); }
    std::uint8_t LocalPlayer() const { return m_local; }
    /// Host: close the lobby and start everyone at tick 0 with the roster as it is.
    void Start();
    bool Started() const { return m_started; }
    std::uint64_t Seed() const { return m_desc.seed; } ///< the host's, once welcomed
    /// Network events. Returns false once the session ended (EndReason).
    bool Poll();
    /// Each tick: this machine's input, then Tick(). Returns false when it waited instead (more than maxRollbackTicks
    /// ahead of the slowest peer's inputs): call again next frame; the input already given for that tick stands
    /// (it may have been sent), so SetLocalInput is ignored until Tick succeeds. No input given: the last one repeats.
    void SetLocalInput(std::span<const std::byte> input);
    bool Tick();
    /// Ticks this machine is ahead of the newest input received from the slowest peer: a game can slow its clock a
    /// little (e.g. 1 % per tick ahead beyond 2) so nobody keeps stalling.
    int TicksAhead() const;
    const RollbackStats& Stats() const { return m_stats; }
    std::string EndReason() const { return m_endReason; }

private:
    struct Remote { PeerId peer{}; std::uint8_t player = 0xff; };
    std::byte* InputAt(std::uint8_t player, std::uint32_t tick) { return m_inputs.data() + (std::size_t(tick % kWindow) * 8 + player) * m_inputBytes; }
    void Receive(std::uint8_t player, std::uint32_t tick, std::span<const std::byte> input);
    void SendInputs();
    void Roster();
    void Begin();
    void End(std::string reason);
    void Simulate(std::uint32_t tick);

    INetTransport* m_transport;
    IRollbackGame* m_game;
    std::size_t m_inputBytes;
    SessionDesc m_desc;
    Role m_role = Role::Offline;
    std::vector<SessionPlayer> m_players;
    std::vector<Remote> m_remotes;      ///< host: every client; client: just the host
    std::vector<std::byte> m_inputs;    ///< [kWindow][8 players][inputBytes]: known or predicted
    std::vector<std::byte> m_used;      ///< what was simulated with, to detect mispredictions
    std::array<std::uint32_t, 8> m_known{};          ///< per player: inputs known for every tick < this
    std::array<std::array<std::uint32_t, 8>, 8> m_acks{}; ///< m_acks[a][b]: player a has b's inputs below this
    std::vector<std::vector<std::byte>> m_states;    ///< [kWindow]: state before simulating that tick
    std::array<std::uint64_t, kWindow> m_hashes{};   ///< checksum of m_states[tick] once confirmed
    std::uint32_t m_tick = 0, m_confirmed = 0, m_rollbackFrom = ~0u, m_hashedUpTo = 0;
    std::uint32_t m_peerHashTick = 0;
    std::uint64_t m_peerHash = 0;
    std::uint8_t m_local = 0xff;
    bool m_started = false;
    std::string m_name = "player", m_endReason;
    RollbackStats m_stats;
};

} // namespace macro::net
