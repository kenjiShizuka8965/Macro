#include "macro/core/Scheduler.hpp"
#include <algorithm>

namespace macro {

SystemId SystemScheduler::Add(std::string name, Phase phase, SystemFn fn, OwnerId owner, int order) {
    const SystemId id{m_nextId++};
    m_systems.push_back(Entry{id, std::move(name), phase, std::move(fn), owner, order});
    m_dirtyOrder = true;
    return id;
}

void SystemScheduler::Remove(SystemId id) {
    std::erase_if(m_systems, [id](const Entry& e) { return e.id == id; });
}

void SystemScheduler::RemoveOwner(OwnerId owner) {
    std::erase_if(m_systems, [owner](const Entry& e) { return e.owner == owner; });
}

void SystemScheduler::SetEnabled(SystemId id, bool enabled) {
    for (auto& e : m_systems) { if (e.id == id) { e.enabled = enabled; } }
}

void SystemScheduler::Run(Phase phase, World& world, const FrameTime& time) {
    if (m_dirtyOrder) {
        std::ranges::stable_sort(m_systems, [](const Entry& a, const Entry& b) {
            return a.phase != b.phase ? a.phase < b.phase : a.order < b.order;
        });
        m_dirtyOrder = false;
    }
    // Copy ids first: systems may add/remove systems while running.
    std::vector<SystemId> ids;
    for (const auto& e : m_systems) { if (e.phase == phase && e.enabled) { ids.push_back(e.id); } }
    for (SystemId id : ids) {
        auto it = std::ranges::find_if(m_systems, [id](const Entry& e) { return e.id == id; });
        if (it == m_systems.end()) { continue; }
        SystemFn fn = it->fn;
        fn(world, time);
    }
}

std::vector<SystemScheduler::Info> SystemScheduler::List() const {
    std::vector<Info> out;
    for (const auto& e : m_systems) { out.push_back({e.id, e.name, e.phase, e.owner, e.order, e.enabled}); }
    return out;
}

} // namespace macro
