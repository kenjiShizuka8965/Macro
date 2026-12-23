#pragma once
// A double-buffered event queue for one producer-consumer system inside a module (the cross-module bus is
// Events.hpp): events published between two Update() calls stay readable for TWO updates, then drop.
//
//   EventQueue<Damage> queue;
//   queue.Publish({amount});            // any time, in any order
//   queue.Update();                     // once per frame, before the readers
//   queue.Drain([&](const Damage& d) { Apply(d); });   // re-entrant safe: events published inside Drain are kept
//
// Semantics follow Bevy's Events (bevy_ecs events, MIT/Apache): after Update() N the readers see what was published
// since Update() N-1 and since Update() N-2; at Update() N+1 the N-1 events drop. Drain walks by index up to a
// count captured up front (Godot's MessageQueue trick, MIT - the read offset is pre-advanced), so a handler that
// publishes (even into this same queue) cannot be re-entered on its own events; those events stay queued for the
// next update. Not thread-safe: publish and drain on one thread (the engine's main one) or guard outside.
#include <cstddef>
#include <utility>
#include <vector>

namespace macro {

template <typename T>
class EventQueue {
public:
    /// Publishes an event; readers see it after the next Update() and through the one after that.
    void Publish(T event) { m_newest.push_back(std::move(event)); }
    /// Ages the buffers: call once per update, before the readers. Events from two updates ago are dropped.
    void Update() {
        std::swap(m_older, m_newest); // (the dropped buffer becomes the new one: its capacity is kept - no
        m_newest.clear();             //  allocation per update once the busiest frame's size is reached)
    }
    /// Calls `handler` for every readable event, oldest first. Events published inside a handler are not delivered
    /// within this Drain call (a later Drain, or the next update, sees them). Returns the number delivered.
    template <typename F>
    std::size_t Drain(F&& handler) {
        const std::size_t older = m_older.size(), newest = m_newest.size(); // frozen counts: re-entrancy safe
        for (std::size_t i = 0; i < older; ++i) { handler(m_older[i]); }
        for (std::size_t i = 0; i < newest; ++i) { handler(m_newest[i]); }
        return older + newest;
    }
    /// The events a Drain would deliver right now.
    std::size_t Count() const noexcept { return m_older.size() + m_newest.size(); }
    void Clear() { m_older.clear(), m_newest.clear(); }

private:
    std::vector<T> m_older;  ///< published between the last two Updates
    std::vector<T> m_newest; ///< published since the last Update
};

} // namespace macro
