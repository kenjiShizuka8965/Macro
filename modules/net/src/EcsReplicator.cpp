// EcsReplicator (Replication.hpp): full-state snapshots of Replicated entities' registered components (World::Pool), and inputs.
#include <algorithm>
#include <cstring>

#include "macro/net/Replication.hpp"

namespace macro::net {

namespace {
constexpr std::uint16_t kMagic = 0x534D; // "MS"
constexpr std::size_t kMaxCodecs = 16;   // the component mask is 16 bits
constexpr std::uint32_t kMaxEntities = 1u << 20;

template <class T> void Put(BitWriter& w, T v) { w.Write(&v, sizeof(T)); }
template <class T> bool Get(BitReader& r, T& v) { return r.Read(&v, sizeof(T)); }
} // namespace

EcsReplicator::EcsReplicator(World& world, INetTransport& transport) : m_world(&world), m_transport(&transport) {}

void EcsReplicator::RegisterComponent(ComponentCodec codec) {
    if (m_codecs.size() >= kMaxCodecs || !codec.pool || codec.size == 0) { return; } // (both sides register the same list, in the same order)
    m_codecs.push_back(std::move(codec));
}

void EcsReplicator::RegisterEvent(TypeId, std::function<void(const void*, BitWriter&)>, std::function<bool(BitReader&, void*)>) {
    // Networked events: next step (they need the EventBus hook on the authority).
}

NetId EcsReplicator::Replicate(Entity entity, std::uint8_t ownerPlayer) {
    if (!m_world->IsAlive(entity)) { return {}; }
    if (const Replicated* r = m_world->Get<Replicated>(entity)) { return r->id; }
    const NetId id{m_nextNetId++};
    m_world->Add(entity, Replicated{id, ownerPlayer, 1});
    m_entities.push_back({id, entity});
    return id;
}

void EcsReplicator::Forget(Entity entity) {
    m_entities.erase(std::remove_if(m_entities.begin(), m_entities.end(), [&](const auto& p) { return p.second == entity; }), m_entities.end());
    m_world->Remove<Replicated>(entity);
}

Entity EcsReplicator::Find(NetId id) const {
    for (const auto& [n, e] : m_entities) {
        if (n == id) { return e; }
    }
    return {};
}

void EcsReplicator::WriteSnapshot(PeerId, std::uint32_t tick, BitWriter& out) {
    // Entities destroyed on the authority drop out here (and so get destroyed on clients).
    m_entities.erase(std::remove_if(m_entities.begin(), m_entities.end(), [&](const auto& p) { return !m_world->IsAlive(p.second); }), m_entities.end());
    Put(out, kMagic), Put(out, tick), Put(out, std::uint32_t(m_entities.size()));
    for (const auto& [id, e] : m_entities) {
        const Replicated* r = m_world->Get<Replicated>(e);
        std::uint16_t mask = 0;
        for (std::size_t c = 0; c < m_codecs.size(); ++c) {
            if (m_codecs[c].pool(*m_world).Has(e.index)) { mask |= std::uint16_t(1u << c); }
        }
        Put(out, id.value), Put(out, std::uint8_t(r ? r->ownerPlayer : 0xff)), Put(out, mask);
        for (std::size_t c = 0; c < m_codecs.size(); ++c) {
            if (mask & (1u << c)) { m_codecs[c].write(m_codecs[c].pool(*m_world).Get(e.index), out); }
        }
    }
}

bool EcsReplicator::ReadSnapshot(BitReader& in) {
    // Parse everything first (into a scratch buffer): a malformed or truncated snapshot changes nothing.
    std::uint16_t magic = 0;
    std::uint32_t tick = 0, count = 0;
    if (!Get(in, magic) || magic != kMagic || !Get(in, tick) || !Get(in, count) || count > kMaxEntities) { return false; }
    struct Item { NetId id; std::uint8_t owner; std::uint16_t mask; std::size_t offset; };
    std::vector<Item> items;
    std::vector<std::max_align_t> scratch;
    std::size_t used = 0; // bytes of scratch
    for (std::uint32_t i = 0; i < count; ++i) {
        Item it{};
        if (!Get(in, it.id.value) || !Get(in, it.owner) || !Get(in, it.mask) || it.id.value == 0) { return false; }
        if (it.mask >> m_codecs.size()) { return false; } // a component this side does not know
        it.offset = used;
        for (std::size_t c = 0; c < m_codecs.size(); ++c) {
            if (!(it.mask & (1u << c))) { continue; }
            const std::size_t size = (m_codecs[c].size + alignof(std::max_align_t) - 1) / alignof(std::max_align_t) * alignof(std::max_align_t);
            scratch.resize((used + size) / sizeof(std::max_align_t) + 1);
            if (!m_codecs[c].read(reinterpret_cast<std::byte*>(scratch.data()) + used, in)) { return false; }
            used += size;
        }
        items.push_back(it);
    }
    if (m_applied && tick <= m_lastTick) { return true; } // late: a newer state is already applied
    // Apply: create / update mirrors, destroy the ones the authority no longer has.
    std::vector<std::pair<NetId, Entity>> next;
    next.reserve(items.size());
    for (const Item& it : items) {
        Entity e = Find(it.id);
        if (!m_world->IsAlive(e)) { e = m_world->Create(); }
        m_world->Add(e, Replicated{it.id, it.owner, 1});
        const bool predicted = std::find(m_predicted.begin(), m_predicted.end(), e) != m_predicted.end();
        std::size_t at = it.offset;
        for (std::size_t c = 0; c < m_codecs.size(); ++c) {
            if (!(it.mask & (1u << c))) { continue; }
            const std::size_t size = (m_codecs[c].size + alignof(std::max_align_t) - 1) / alignof(std::max_align_t) * alignof(std::max_align_t);
            ComponentPool& pool = m_codecs[c].pool(*m_world);
            if (!predicted || !pool.Has(e.index)) { // predicted entities keep their own simulation (correction: next step)
                void* dst = pool.Has(e.index) ? pool.Get(e.index) : pool.Emplace(e.index);
                std::memcpy(dst, reinterpret_cast<const std::byte*>(scratch.data()) + at, m_codecs[c].size);
            }
            at += size;
        }
        next.push_back({it.id, e});
    }
    for (const auto& [id, e] : m_entities) {
        if (std::none_of(next.begin(), next.end(), [&](const auto& p) { return p.first == id; }) && m_world->IsAlive(e)) { m_world->Destroy(e); }
    }
    m_entities = std::move(next);
    m_lastTick = tick, m_applied = true;
    return true;
}

void EcsReplicator::SetPredicted(Entity entity, bool predicted) {
    m_predicted.erase(std::remove(m_predicted.begin(), m_predicted.end(), entity), m_predicted.end());
    if (predicted) { m_predicted.push_back(entity); }
}

void EcsReplicator::SubmitLocalInput(const PlayerInputFrame& frame) {
    m_inputs.push_back(frame);
    if (m_inputs.size() > 1024) { m_inputs.erase(m_inputs.begin(), m_inputs.begin() + 512); } // bounded history
}

bool EcsReplicator::InputsForTick(std::uint32_t tick, std::vector<PlayerInputFrame>& out) const {
    out.clear();
    for (const PlayerInputFrame& f : m_inputs) {
        if (f.tick == tick) { out.push_back(f); }
    }
    return !out.empty();
}

} // namespace macro::net
