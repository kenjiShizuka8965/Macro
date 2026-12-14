#pragma once
// Publish/subscribe event bus - the only way engine modules talk to each other.
//
// * Events are plain structs; no base class is required. Types are keyed by name-hash TypeId.
// * Publish()  -> immediate dispatch (synchronous, inside the caller's stack frame).
// * Enqueue()  -> deferred; delivered at the engine's next Flush() point in the frame. Use this
//                 from physics callbacks or while iterating ECS views to avoid re-entrancy.
// * Every subscription records an OwnerId. Unsubscribing an owner removes all of its handlers at
//   once - this is how a hot-reloaded game DLL drops callbacks that point into its old code.
// * Subscriptions are safe to add/remove while an event is being dispatched.
#include <cstdint>
#include <functional>
#include <memory>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>
#include "macro/core/Hash.hpp"

namespace macro {

/// Identifies who registered a handler/system (engine module, game module, ...).
using OwnerId = std::uint32_t;
inline constexpr OwnerId kEngineOwner = 0;

class SubscriptionId {
public:
    constexpr SubscriptionId() noexcept = default;
    constexpr explicit SubscriptionId(std::uint64_t v) noexcept : m_value(v) {}
    constexpr std::uint64_t Value() const noexcept { return m_value; }
    constexpr bool IsValid() const noexcept { return m_value != 0; }
    constexpr bool operator==(const SubscriptionId&) const noexcept = default;

private:
    std::uint64_t m_value = 0;
};

class EventBus {
public:
    template <typename E>
    using Handler = std::function<void(const E&)>;

    template <typename E, typename F>
    SubscriptionId Subscribe(F&& handler, OwnerId owner = kEngineOwner) {
        static_assert(std::is_invocable_v<F, const E&>, "handler must accept const E&");
        return SubscribeErased(TypeIdOf<E>(), owner,
            [h = std::forward<F>(handler)](const void* e) mutable { h(*static_cast<const E*>(e)); });
    }

    /// Immediate dispatch.
    template <typename E>
    void Publish(const E& event) { DispatchErased(TypeIdOf<E>(), &event); }

    /// Deferred dispatch at the next Flush().
    template <typename E>
    void Enqueue(E event) {
        static_assert(std::is_copy_constructible_v<E>, "queued events must be copyable");
        auto boxed = std::make_shared<E>(std::move(event));
        m_queue.push_back({TypeIdOf<E>(), std::shared_ptr<const void>(boxed, boxed.get())});
    }

    void Unsubscribe(SubscriptionId id);
    void UnsubscribeOwner(OwnerId owner);
    /// Delivers all queued events (including ones queued by handlers during the flush, up to a safety limit).
    void Flush();
    /// Drops queued events without delivering them (e.g. when the world they refer to was reset).
    void DiscardQueued() { m_queue.clear(); }
    std::size_t QueuedCount() const noexcept { return m_queue.size(); }
    std::size_t HandlerCount() const noexcept;

private:
    using ErasedHandler = std::function<void(const void*)>;
    struct Entry {
        SubscriptionId id;
        OwnerId owner;
        std::shared_ptr<ErasedHandler> fn; // shared: dispatch holds a reference while the list may reallocate
        bool removed = false;
    };
    struct Queued {
        TypeId type;
        std::shared_ptr<const void> payload;
    };

    SubscriptionId SubscribeErased(TypeId type, OwnerId owner, ErasedHandler fn);
    void DispatchErased(TypeId type, const void* event);
    void Compact();

    std::unordered_map<TypeId, std::vector<Entry>> m_handlers;
    std::vector<Queued> m_queue;
    std::uint64_t m_nextId = 1;
    int m_dispatchDepth = 0;
    bool m_needsCompact = false;
};

/// RAII helper that unsubscribes on destruction (for objects with a shorter life than the bus).
class ScopedSubscription {
public:
    ScopedSubscription() = default;
    ScopedSubscription(EventBus& bus, SubscriptionId id) : m_bus(&bus), m_id(id) {}
    ~ScopedSubscription() { Reset(); }
    ScopedSubscription(ScopedSubscription&& o) noexcept : m_bus(std::exchange(o.m_bus, nullptr)), m_id(o.m_id) {}
    ScopedSubscription& operator=(ScopedSubscription&& o) noexcept {
        if (this != &o) { Reset(); m_bus = std::exchange(o.m_bus, nullptr); m_id = o.m_id; }
        return *this;
    }
    void Reset() { if (m_bus) { m_bus->Unsubscribe(m_id); m_bus = nullptr; } }

private:
    EventBus* m_bus = nullptr;
    SubscriptionId m_id{};
};

} // namespace macro
