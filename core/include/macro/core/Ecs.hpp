#pragma once
// Entity-Component-System world.
//
// * Entity  = 32-bit index + 32-bit generation (stale handles are detected, never reused silently).
// * Component = plain struct. Components must be trivially copyable & destructible: the storage is
//   raw bytes owned by the engine, so a hot-reloaded game DLL never leaves dangling vtables or
//   destructors behind, and a world can be snapshotted/cloned with memcpy (useful for RL resets).
// * Storage = one sparse set (ComponentPool) per component type: O(1) add/remove/lookup and
//   tightly packed arrays for iteration.
// * Systems are free functions/lambdas registered with the SystemScheduler (see Scheduler.hpp).
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>
#include "macro/core/Hash.hpp"

namespace macro {

struct Entity {
    static constexpr std::uint32_t kInvalidIndex = 0xFFFFFFFFu;
    std::uint32_t index = kInvalidIndex;
    std::uint32_t generation = 0;

    constexpr bool IsValid() const noexcept { return index != kInvalidIndex; }
    constexpr bool operator==(const Entity&) const noexcept = default;
    constexpr std::uint64_t Packed() const noexcept { return (std::uint64_t{generation} << 32u) | index; }
    static constexpr Entity FromPacked(std::uint64_t v) noexcept {
        return {static_cast<std::uint32_t>(v), static_cast<std::uint32_t>(v >> 32u)};
    }
};
inline constexpr Entity kNullEntity{};

template <typename T>
concept Component = std::is_trivially_copyable_v<T> && std::is_trivially_destructible_v<T> &&
                    std::is_default_constructible_v<T> && (alignof(T) <= alignof(std::max_align_t));

/// Type-erased sparse set holding components of one type as raw bytes.
class ComponentPool {
public:
    ComponentPool(TypeId type, std::string name, std::size_t elementSize, std::size_t alignment);

    TypeId Type() const noexcept { return m_type; }
    const std::string& Name() const noexcept { return m_name; }
    std::size_t ElementSize() const noexcept { return m_elementSize; }
    std::size_t Alignment() const noexcept { return m_alignment; }
    std::size_t Size() const noexcept { return m_dense.size(); }

    bool Has(std::uint32_t entityIndex) const noexcept { return entityIndex < m_sparse.size() && m_sparse[entityIndex] != kEmpty; }
    /// Returns storage for the entity's component (existing or newly appended, zero-initialised).
    void* Emplace(std::uint32_t entityIndex);
    /// The component's bytes, or null (one probe of the sparse array; inline: Each calls it per entity).
    void* Get(std::uint32_t entityIndex) noexcept {
        if (entityIndex >= m_sparse.size()) { return nullptr; }
        const std::uint32_t dense = m_sparse[entityIndex];
        return dense == kEmpty ? nullptr : m_data.get() + std::size_t(dense) * m_elementSize;
    }
    const void* Get(std::uint32_t entityIndex) const noexcept { return const_cast<ComponentPool*>(this)->Get(entityIndex); }
    bool Remove(std::uint32_t entityIndex) noexcept;
    void Clear() noexcept;

    std::uint32_t EntityAt(std::size_t denseIndex) const noexcept { return m_dense[denseIndex]; }
    void* DataAt(std::size_t denseIndex) noexcept { return m_data.get() + denseIndex * m_elementSize; }

private:
    void Reserve(std::size_t count);
    static constexpr std::uint32_t kEmpty = 0xFFFFFFFFu;

    TypeId m_type;
    std::string m_name;
    std::size_t m_elementSize;
    std::size_t m_alignment;
    std::vector<std::uint32_t> m_sparse; // entity index -> dense index
    std::vector<std::uint32_t> m_dense;  // dense index  -> entity index
    std::unique_ptr<std::byte[]> m_data;
    std::size_t m_capacity = 0;
};

class World {
public:
    World() = default;
    World(const World&) = delete;
    World& operator=(const World&) = delete;

    // ---- entities -------------------------------------------------------------------------
    Entity Create();
    /// Destroys immediately (removes every component). Not safe while iterating that entity's pools;
    /// prefer DestroyDeferred inside systems.
    void Destroy(Entity e);
    void DestroyDeferred(Entity e);
    void FlushDestroyed();
    bool IsAlive(Entity e) const noexcept;
    std::size_t AliveCount() const noexcept { return m_aliveCount; }
    /// The live entity in slot `index` (with its generation), or kNullEntity (tools: scene files, the editor).
    Entity EntityAt(std::uint32_t index) const noexcept {
        return index < m_alive.size() && m_alive[index] ? Entity{index, m_generations[index]} : kNullEntity;
    }
    std::uint32_t SlotCount() const noexcept { return std::uint32_t(m_alive.size()); }
    /// The hidden entity that holds resources (SetResource): tools skip it.
    bool IsResourceEntity(Entity e) const noexcept { return m_resourceEntity.IsValid() && e == m_resourceEntity; }
    /// Destroys every entity and component (pools and their type registrations are kept).
    void Clear();

    // ---- components -----------------------------------------------------------------------
    /// Adds (or overwrites) a component. A stale or invalid handle must never write into a slot that
    /// may later belong to another entity, so it gets a scratch object instead (the write is discarded).
    template <Component T>
    T& Add(Entity e, const T& value = T{}) {
        if (!IsAlive(e)) {
            static thread_local T scratch;
            scratch = value;
            return scratch;
        }
        void* mem = Pool<T>().Emplace(e.index);
        return *::new (mem) T(value);
    }
    template <Component T>
    T* Get(Entity e) noexcept {
        if (!IsAlive(e)) { return nullptr; }
        ComponentPool* pool = FindPool(TypeIdOf<T>());
        return pool ? static_cast<T*>(pool->Get(e.index)) : nullptr;
    }
    template <Component T>
    const T* Get(Entity e) const noexcept {
        if (!IsAlive(e)) { return nullptr; }
        const ComponentPool* pool = FindPool(TypeIdOf<T>());
        return pool ? static_cast<const T*>(pool->Get(e.index)) : nullptr;
    }
    template <Component T>
    bool Has(Entity e) const noexcept {
        const ComponentPool* pool = FindPool(TypeIdOf<T>());
        return IsAlive(e) && pool && pool->Has(e.index);
    }
    template <Component T>
    bool Remove(Entity e) noexcept {
        if (!IsAlive(e)) { return false; } // a stale handle must not remove another entity's component
        ComponentPool* pool = FindPool(TypeIdOf<T>());
        return pool && pool->Remove(e.index);
    }

    /// Calls fn(Entity, Ts&...) for every entity that has all of Ts. Iterates the smallest pool.
    /// Removing components/entities during iteration is safe; components added during iteration
    /// are not visited this pass.
    template <Component First, Component... Rest, typename Fn>
    void Each(Fn&& fn) {
        ComponentPool* pools[] = {&Pool<First>(), &Pool<Rest>()...};
        ComponentPool* driver = pools[0];
        for (ComponentPool* p : pools) { if (p->Size() < driver->Size()) { driver = p; } }
        EachIn<First, Rest...>(fn, pools, *driver, std::index_sequence_for<Rest...>{});
    }

    // ---- resources (world-global singletons, same rules as components) --------------------
    template <Component T>
    T& SetResource(const T& value = T{}) { return Add<T>(ResourceEntity(), value); }
    template <Component T>
    T* GetResource() noexcept { return Get<T>(ResourceEntity()); }

    // ---- reflection / tooling -------------------------------------------------------------
    /// Each's loop: the pools are looked up once (not per entity) and each component is found with one probe.
    template <Component First, Component... Rest, typename Fn, std::size_t... K>
    void EachIn(Fn& fn, ComponentPool* const* pools, ComponentPool& driver, std::index_sequence<K...>) {
        for (std::size_t i = driver.Size(); i-- > 0;) {
            if (i >= driver.Size()) { continue; } // (fn removed entities)
            const std::uint32_t idx = driver.EntityAt(i);
            void* first = pools[0]->Get(idx);
            if (!first) { continue; }
            [[maybe_unused]] void* rest[sizeof...(Rest) + 1] = {pools[1 + K]->Get(idx)..., nullptr};
            if ((... || (rest[K] == nullptr))) { continue; }
            fn(Entity{idx, m_generations[idx]}, *static_cast<First*>(first), *static_cast<Rest*>(rest[K])...);
        }
    }

    template <Component T>
    ComponentPool& Pool() {
        constexpr TypeId id = TypeIdOf<T>();
        if (ComponentPool* p = FindPool(id)) { return *p; }
        return CreatePool(id, std::string(TypeName<T>()), sizeof(T), alignof(T));
    }
    ComponentPool* FindPool(TypeId type) noexcept;
    const ComponentPool* FindPool(TypeId type) const noexcept;
    std::vector<const ComponentPool*> Pools() const;

private:
    ComponentPool& CreatePool(TypeId type, std::string name, std::size_t size, std::size_t align);
    Entity ResourceEntity();

    std::vector<std::uint32_t> m_generations;
    std::vector<std::uint8_t> m_alive;
    std::vector<std::uint32_t> m_freeList;
    std::vector<Entity> m_pendingDestroy;
    std::unordered_map<TypeId, std::unique_ptr<ComponentPool>> m_pools;
    Entity m_resourceEntity{};
    std::size_t m_aliveCount = 0;
};

/// Hash of component layouts (name + size + alignment). A game module reports this so the host can
/// tell a logic-only hot reload (safe) from a data-layout change (requires a world reset).
template <Component... Ts>
constexpr std::uint64_t ComponentLayoutHash() noexcept {
    std::uint64_t h = 0x9e3779b97f4a7c15ull;
    ((h = (h ^ (TypeIdOf<Ts>() + sizeof(Ts) * 0x100000001b3ull + alignof(Ts))) * 0xbf58476d1ce4e5b9ull), ...);
    return h;
}

} // namespace macro
