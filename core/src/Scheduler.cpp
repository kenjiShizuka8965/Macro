#include "macro/core/Scheduler.hpp"
#include <utility>
#include <algorithm>
#include "macro/core/Profiler.hpp"

namespace macro {

SystemId SystemScheduler::Add(std::string name, Phase phase, SystemFn fn, OwnerId owner, int order) {
    const SystemId id{m_nextId++};
    auto label = std::make_shared<const std::string>("system: " + name);
    m_systems.push_back(Entry{id, std::move(name), phase, std::make_shared<SystemFn>(std::move(fn)), std::move(label), owner, order});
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

namespace {
thread_local const std::string* t_currentSystem = nullptr;
} // namespace

std::string_view CurrentSystemLabel() noexcept { return t_currentSystem ? std::string_view(*t_currentSystem) : std::string_view{}; }

void SystemScheduler::Run(Phase phase, World& world, const FrameTime& time) {
    if (m_dirtyOrder) {
        std::ranges::stable_sort(m_systems, [](const Entry& a, const Entry& b) {
            return a.phase != b.phase ? a.phase < b.phase : a.order < b.order;
        });
        m_dirtyOrder = false;
    }
    // Snapshot this phase first: systems may add/remove systems while running. A system removed by an
    // earlier one in the same phase is skipped; the shared_ptr keeps the running one alive regardless.
    // (Holding the function by pointer, not by copy, also preserves a mutable lambda's state.)
    std::vector<Run_> run;
    run.swap(m_runList); // reuse the buffer's capacity; nested Run() calls get their own
    run.clear();
    for (const auto& e : m_systems) { if (e.phase == phase && e.enabled) { run.push_back({e.id, e.fn, e.label}); } }
    for (const auto& r : run) {
        const SystemId id = r.id;
        const bool stillRegistered = std::ranges::any_of(m_systems, [id](const Entry& e) { return e.id == id && e.enabled; });
        if (!stillRegistered) { continue; }
        FrameProfiler::Scope scope(m_profiler, *r.label);
        const std::string* outer = std::exchange(t_currentSystem, r.label.get());
        (*r.fn)(world, time);
        t_currentSystem = outer;
    }
    run.clear();
    m_runList.swap(run);
}

std::vector<SystemScheduler::Info> SystemScheduler::List() const {
    std::vector<Info> out;
    for (const auto& e : m_systems) { out.push_back({e.id, e.name, e.phase, e.owner, e.order, e.enabled}); }
    return out;
}

} // namespace macro
