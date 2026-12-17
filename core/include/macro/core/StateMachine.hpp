#pragma once
// A small state machine with deferred transitions: a handler requests a change, it applies at the next Update().
//
//   Fsm ai{kIdle};
//   ai.OnEnter(kChase, [&] { StartPursuing(); });
//   ai.OnExit(kChase, [&] { StopPursuing(); });
//   ai.Request(kChase);                  // from any code (also from inside enter / exit callbacks)
//   ai.Update();                         // exit(old) -> enter(new), at most one transition per update
//
// Semantics follow Bevy's States (bevy_ecs state, MIT/Apache): a transition requested in a handler - including in
// an exit / enter callback that a transition is running right now - is applied on the NEXT Update, never
// re-entrantly inside the current one; several requests between updates leave the last one standing; requesting the
// state the machine is already in does nothing. Each state's enter / exit callbacks run once per transition.
#include <functional>
#include <unordered_map>
#include <vector>

namespace macro {

class Fsm {
public:
    using Id = std::uint32_t;
    using Callback = std::function<void()>;

    explicit Fsm(Id initial) : m_current(initial) {}
    void OnEnter(Id state, Callback callback) { m_enter[state].push_back(std::move(callback)); }
    void OnExit(Id state, Callback callback) { m_exit[state].push_back(std::move(callback)); }

    /// Requests a transition to `state`, applied at the next Update() (the last request between updates wins;
    /// a request for the current state is dropped unless one is already pending).
    void Request(Id state) { m_requested = state, m_hasRequest = true; }
    /// Applies a pending transition: exit(old), current = new, enter(new). Requests made by the callbacks (or by
    /// anything else running now) wait for the next Update.
    void Update() {
        if (!m_hasRequest || m_requested == m_current) { m_hasRequest = false; return; }
        const Id next = m_requested;
        m_hasRequest = false; // a request made right now (by the callbacks below) is for the following update
        for (Callback& c : m_exit[m_current]) { c(); }
        m_current = next;
        for (Callback& c : m_enter[m_current]) { c(); }
    }
    Id Current() const noexcept { return m_current; }
    bool Pending() const noexcept { return m_hasRequest && m_requested != m_current; }

private:
    Id m_current;
    Id m_requested = 0;
    bool m_hasRequest = false;
    std::unordered_map<Id, std::vector<Callback>> m_enter, m_exit;
};

} // namespace macro
