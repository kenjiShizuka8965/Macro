#include "macro/gfx/Switches.hpp"

namespace macro::gfx {

namespace {
Switches g_switches;
std::uint64_t g_planEpoch = 0;
} // namespace

const Switches& GetSwitches() noexcept { return g_switches; }

void SetSwitches(const Switches& s) {
    if (s.reorder != g_switches.reorder || s.fullBarriers != g_switches.fullBarriers) { ++g_planEpoch; }
    g_switches = s;
}

std::uint64_t PlanEpoch() noexcept { return g_planEpoch; }

} // namespace macro::gfx
