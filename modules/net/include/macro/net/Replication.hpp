#pragma once
// Networking, layer 3: passing ECS state and events. EcsReplicator implements state + inputs (14 Dec); networked
// events, per-peer delta encoding and prediction smoothing are still to come.
//
// The ECS makes this mostly mechanical: game state already lives in plain, trivially copyable
// components (NFR-07) keyed by entity, and gameplay already talks through events. So:
//  * State: a component type is registered once with a serialiser (with optional quantisation, e.g.
//    positions to centimetres). Entities with a Replicated component are written into per-peer
//    snapshots, delta-encoded against the last snapshot that peer acknowledged.
//  * Events: an event type registered as networked is serialised when published on the authority and
//    re-published on every peer's EventBus, so existing handlers (sounds, HUD) run unchanged.
//  * Inputs: the input module's action values (already backend-neutral floats) are sampled per fixed
//    tick into PlayerInputFrame - the only thing a client or P2P peer sends.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <span>
#include <vector>
#include "macro/core/Ecs.hpp"
#include "macro/core/Hash.hpp"
#include "macro/core/NonCopyable.hpp"
#include "macro/net/INetTransport.hpp"

namespace macro::net {

/// Network-wide entity id (local Entity handles differ between machines).
struct NetId {
    std::uint32_t value = 0;
    friend constexpr bool operator==(NetId, NetId) = default;
};

/// Component marking an entity for replication.
struct Replicated {
    NetId id{};
    std::uint8_t ownerPlayer = 0xff; ///< player whose inputs drive it (0xff = the authority)
    std::uint8_t priority = 1;       ///< higher = sent more often when bandwidth is short
};

/// Byte writer/reader used by serialisers (little-endian, bounds-checked: malformed packets are
/// rejected, never read past their end - NFR-16).
class BitWriter {
public:
    void Write(const void* data, std::size_t size) {
        const auto* p = static_cast<const std::byte*>(data);
        m_bytes.insert(m_bytes.end(), p, p + size);
    }
    std::span<const std::byte> Bytes() const noexcept { return m_bytes; }
private:
    std::vector<std::byte> m_bytes;
};
class BitReader {
public:
    explicit BitReader(std::span<const std::byte> bytes) noexcept : m_bytes(bytes) {}
    bool Read(void* out, std::size_t size) noexcept {
        if (size > m_bytes.size() - m_offset) { return false; }
        std::copy_n(m_bytes.data() + m_offset, size, static_cast<std::byte*>(out));
        m_offset += size;
        return true;
    }
private:
    std::span<const std::byte> m_bytes;
    std::size_t m_offset = 0;
};

/// How one component type travels.
struct ComponentCodec {
    TypeId type{};
    std::size_t size = 0;                     ///< bytes of the component (trivially copyable, NFR-07)
    std::function<ComponentPool&(World&)> pool; ///< the world's pool for it (World::Pool<T>), made on first use
    std::function<void(const void* component, BitWriter&)> write;
    std::function<bool(void* component, BitReader&)> read;
    /// Optional: true if two values differ enough to be worth sending (quantised comparison).
    std::function<bool(const void* a, const void* b)> changed;
};

/// One fixed tick of one player's actions (the input module's action values, by NameId).
struct PlayerInputFrame {
    std::uint32_t tick = 0;
    std::uint8_t player = 0;
    std::vector<std::pair<NameId, float>> actions;
};

class IReplicator : public NonCopyable {
public:
    virtual ~IReplicator() = default;
    virtual void RegisterComponent(ComponentCodec codec) = 0;
    /// Networked event: published on the authority, re-published on every peer.
    virtual void RegisterEvent(TypeId type, std::function<void(const void*, BitWriter&)> write,
                               std::function<bool(BitReader&, void* scratch)> readAndPublish) = 0;

    // Authority side
    virtual NetId Replicate(Entity entity, std::uint8_t ownerPlayer) = 0;
    virtual void Forget(Entity entity) = 0;
    /// Builds the snapshot for one peer, delta-encoded against its last acknowledged tick.
    virtual void WriteSnapshot(PeerId peer, std::uint32_t tick, BitWriter& out) = 0;

    // Client side
    /// Applies a snapshot: creates, updates or destroys mirrored entities. False if malformed.
    virtual bool ReadSnapshot(BitReader& in) = 0;
    /// Client-side prediction: the local player's entity is simulated ahead with its own inputs and
    /// corrected (smoothly) when the authoritative snapshot disagrees.
    virtual void SetPredicted(Entity entity, bool predicted) = 0;

    // Inputs (both topologies)
    virtual void SubmitLocalInput(const PlayerInputFrame& frame) = 0;
    /// The inputs to simulate `tick` with: confirmed remote inputs or, in P2P before they arrive,
    /// the last known ones (rollback corrects the guess).
    virtual bool InputsForTick(std::uint32_t tick, std::vector<PlayerInputFrame>& out) const = 0;
};

/// Helper for trivially copyable components (the common case): raw bytes, no quantisation.
template <Component T>
ComponentCodec RawCodec() {
    ComponentCodec c;
    c.type = TypeIdOf<T>();
    c.size = sizeof(T);
    c.pool = [](World& w) -> ComponentPool& { return w.Pool<T>(); };
    c.write = [](const void* p, BitWriter& w) { w.Write(p, sizeof(T)); };
    c.read = [](void* p, BitReader& r) { return r.Read(p, sizeof(T)); };
    c.changed = [](const void* a, const void* b) { return std::memcmp(a, b, sizeof(T)) != 0; };
    return c;
}

/// Replicates registered components of Replicated entities (full snapshots: every replicated entity, the
/// registered components it has; an entity missing from a snapshot is destroyed on the client) and player inputs.
/// Snapshot: "MS" u16, u32 tick, u32 count, then per entity u32 netId, u8 owner, u16 component mask, payloads.
/// A malformed snapshot is rejected whole (nothing applied); older ticks than the last applied are ignored.
class EcsReplicator final : public IReplicator {
public:
    EcsReplicator(World& world, INetTransport& transport);
    void RegisterComponent(ComponentCodec codec) override;
    void RegisterEvent(TypeId type, std::function<void(const void*, BitWriter&)> write,
                       std::function<bool(BitReader&, void* scratch)> readAndPublish) override;
    NetId Replicate(Entity entity, std::uint8_t ownerPlayer) override;
    void Forget(Entity entity) override;
    void WriteSnapshot(PeerId peer, std::uint32_t tick, BitWriter& out) override;
    bool ReadSnapshot(BitReader& in) override;
    void SetPredicted(Entity entity, bool predicted) override;
    void SubmitLocalInput(const PlayerInputFrame& frame) override;
    bool InputsForTick(std::uint32_t tick, std::vector<PlayerInputFrame>& out) const override;
    /// The local entity mirroring / replicating a network id (invalid if none).
    Entity Find(NetId id) const;
    std::uint32_t LastAppliedTick() const { return m_lastTick; }

private:
    World* m_world;
    INetTransport* m_transport;
    std::vector<ComponentCodec> m_codecs;
    std::vector<PlayerInputFrame> m_inputs;
    std::vector<std::pair<NetId, Entity>> m_entities; ///< authority: replicated; client: mirrors
    std::vector<Entity> m_predicted;
    std::uint32_t m_nextNetId = 1, m_lastTick = 0;
    bool m_applied = false;
};
} // namespace macro::net
