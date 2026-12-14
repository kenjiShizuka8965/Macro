#include "macro/core/Events.hpp"
#include <algorithm>

namespace macro {

SubscriptionId EventBus::SubscribeErased(TypeId type, OwnerId owner, ErasedHandler fn) {
    const SubscriptionId id{m_nextId++};
    m_handlers[type].push_back(Entry{id, owner, std::make_shared<ErasedHandler>(std::move(fn))});
    return id;
}

void EventBus::DispatchErased(TypeId type, const void* event) {
    auto it = m_handlers.find(type);
    if (it == m_handlers.end()) { return; }
    ++m_dispatchDepth;
    // Index loop: handlers may subscribe (push_back) during dispatch; new ones are not called this time.
    const std::size_t count = it->second.size();
    for (std::size_t i = 0; i < count; ++i) {
        auto& list = m_handlers[type];
        if (i >= list.size() || list[i].removed) { continue; }
        // Keep the handler alive and in place even if the list reallocates or the entry is removed during
        // the call. (Copying the std::function instead would lose a mutable lambda's state.)
        const std::shared_ptr<ErasedHandler> fn = list[i].fn;
        (*fn)(event);
    }
    --m_dispatchDepth;
    if (m_dispatchDepth == 0 && m_needsCompact) { Compact(); }
}

void EventBus::Unsubscribe(SubscriptionId id) {
    for (auto& [type, list] : m_handlers) {
        for (auto& e : list) {
            if (e.id == id) { e.removed = true; m_needsCompact = true; }
        }
    }
    if (m_dispatchDepth == 0) { Compact(); }
}

void EventBus::UnsubscribeOwner(OwnerId owner) {
    for (auto& [type, list] : m_handlers) {
        for (auto& e : list) {
            if (e.owner == owner) { e.removed = true; m_needsCompact = true; }
        }
    }
    if (m_dispatchDepth == 0) { Compact(); }
}

void EventBus::Compact() {
    for (auto& [type, list] : m_handlers) {
        std::erase_if(list, [](const Entry& e) { return e.removed; });
    }
    m_needsCompact = false;
}

void EventBus::Flush() {
    constexpr int kMaxPasses = 16; // events queued by handlers are delivered in later passes
    for (int pass = 0; pass < kMaxPasses && !m_queue.empty(); ++pass) {
        std::vector<Queued> batch;
        batch.swap(m_queue);
        for (const auto& q : batch) { DispatchErased(q.type, q.payload.get()); }
    }
}

std::size_t EventBus::HandlerCount() const noexcept {
    std::size_t n = 0;
    for (const auto& [type, list] : m_handlers) { n += list.size(); }
    return n;
}

} // namespace macro
