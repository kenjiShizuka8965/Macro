#include "macro/core/Ecs.hpp"
#include <algorithm>

namespace macro {

ComponentPool::ComponentPool(TypeId type, std::string name, std::size_t elementSize, std::size_t alignment)
    : m_type(type), m_name(std::move(name)), m_elementSize(std::max<std::size_t>(elementSize, 1)), m_alignment(alignment) {}

bool ComponentPool::Has(std::uint32_t entityIndex) const noexcept {
    return entityIndex < m_sparse.size() && m_sparse[entityIndex] != kEmpty;
}

void ComponentPool::Reserve(std::size_t count) {
    if (count <= m_capacity) { return; }
    const std::size_t newCapacity = std::max<std::size_t>(count, std::max<std::size_t>(16, m_capacity * 2));
    auto data = std::make_unique<std::byte[]>(newCapacity * m_elementSize); // new[] is max_align_t aligned
    if (m_data) { std::memcpy(data.get(), m_data.get(), m_dense.size() * m_elementSize); }
    m_data = std::move(data);
    m_capacity = newCapacity;
}

void* ComponentPool::Emplace(std::uint32_t entityIndex) {
    if (Has(entityIndex)) { return Get(entityIndex); }
    if (entityIndex >= m_sparse.size()) { m_sparse.resize(static_cast<std::size_t>(entityIndex) + 1, kEmpty); }
    Reserve(m_dense.size() + 1);
    m_sparse[entityIndex] = static_cast<std::uint32_t>(m_dense.size());
    m_dense.push_back(entityIndex);
    void* slot = DataAt(m_dense.size() - 1);
    std::memset(slot, 0, m_elementSize);
    return slot;
}

void* ComponentPool::Get(std::uint32_t entityIndex) noexcept {
    return Has(entityIndex) ? DataAt(m_sparse[entityIndex]) : nullptr;
}

const void* ComponentPool::Get(std::uint32_t entityIndex) const noexcept {
    return Has(entityIndex) ? m_data.get() + m_sparse[entityIndex] * m_elementSize : nullptr;
}

bool ComponentPool::Remove(std::uint32_t entityIndex) noexcept {
    if (!Has(entityIndex)) { return false; }
    const std::uint32_t dense = m_sparse[entityIndex];
    const std::uint32_t last = static_cast<std::uint32_t>(m_dense.size() - 1);
    if (dense != last) { // swap-remove keeps storage packed
        std::memcpy(DataAt(dense), DataAt(last), m_elementSize);
        m_dense[dense] = m_dense[last];
        m_sparse[m_dense[dense]] = dense;
    }
    m_dense.pop_back();
    m_sparse[entityIndex] = kEmpty;
    return true;
}

void ComponentPool::Clear() noexcept {
    m_dense.clear();
    std::ranges::fill(m_sparse, kEmpty);
}

// ---- World -------------------------------------------------------------------------------

Entity World::Create() {
    std::uint32_t index;
    if (!m_freeList.empty()) {
        index = m_freeList.back();
        m_freeList.pop_back();
    } else {
        index = static_cast<std::uint32_t>(m_generations.size());
        m_generations.push_back(0);
        m_alive.push_back(0);
    }
    m_alive[index] = 1;
    ++m_aliveCount;
    return Entity{index, m_generations[index]};
}

bool World::IsAlive(Entity e) const noexcept {
    return e.index < m_generations.size() && m_alive[e.index] && m_generations[e.index] == e.generation;
}

void World::Destroy(Entity e) {
    if (!IsAlive(e)) { return; }
    for (auto& [type, pool] : m_pools) { pool->Remove(e.index); }
    m_alive[e.index] = 0;
    ++m_generations[e.index];
    m_freeList.push_back(e.index);
    --m_aliveCount;
    if (e == m_resourceEntity) { m_resourceEntity = {}; }
}

void World::DestroyDeferred(Entity e) {
    if (IsAlive(e)) { m_pendingDestroy.push_back(e); }
}

void World::FlushDestroyed() {
    auto pending = std::move(m_pendingDestroy);
    m_pendingDestroy.clear();
    for (Entity e : pending) { Destroy(e); }
}

void World::Clear() {
    for (std::uint32_t i = 0; i < m_generations.size(); ++i) {
        if (m_alive[i]) { Destroy(Entity{i, m_generations[i]}); }
    }
    m_pendingDestroy.clear();
    m_resourceEntity = {};
}

ComponentPool* World::FindPool(TypeId type) noexcept {
    auto it = m_pools.find(type);
    return it == m_pools.end() ? nullptr : it->second.get();
}

const ComponentPool* World::FindPool(TypeId type) const noexcept {
    auto it = m_pools.find(type);
    return it == m_pools.end() ? nullptr : it->second.get();
}

ComponentPool& World::CreatePool(TypeId type, std::string name, std::size_t size, std::size_t align) {
    auto pool = std::make_unique<ComponentPool>(type, std::move(name), size, align);
    ComponentPool& ref = *pool;
    m_pools.emplace(type, std::move(pool));
    return ref;
}

std::vector<const ComponentPool*> World::Pools() const {
    std::vector<const ComponentPool*> out;
    for (const auto& [type, pool] : m_pools) { out.push_back(pool.get()); }
    return out;
}

Entity World::ResourceEntity() {
    if (!IsAlive(m_resourceEntity)) { m_resourceEntity = Create(); }
    return m_resourceEntity;
}

} // namespace macro
