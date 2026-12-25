#include "macro/core/ThreadBudget.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include "macro/core/Threading.hpp"
#if MACRO_HAS_STD_THREADS
#include <thread>
#endif
#if MACRO_WEB_THREADS
extern "C" __attribute__((import_module("macro"), import_name("hardware_concurrency"))) int macro_web_hardware_concurrency();
#endif

#if defined(__APPLE__)
#include <sys/sysctl.h>
#elif defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86))
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#endif

namespace macro {

namespace {

/// The pool seen through one budget: ParallelFor capped to the budget's thread count and timed.
class BudgetJobs final : public IJobSystem {
public:
    BudgetJobs(ThreadBudget& budget, IJobSystem& pool) : m_budget(budget), m_pool(pool) {}
    std::uint32_t WorkerCount() const override { return m_pool.WorkerCount(); } // worker indices still go up to this
    void ParallelFor(std::uint32_t count, std::uint32_t grain, RangeFn fn) override { ParallelForCapped(count, grain, 0xffffffffu, fn); }
    void ParallelForCapped(std::uint32_t count, std::uint32_t grain, std::uint32_t threads, RangeFn fn) override {
        const auto t0 = std::chrono::steady_clock::now();
        m_pool.ParallelForCapped(count, grain, std::min(threads, m_budget.Threads()), fn);
        m_budget.AddTime(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }
    JobHandle Run(TaskFn fn, void* context) override { return m_pool.Run(fn, context); }
    void Wait(JobHandle handle) override { m_pool.Wait(handle); }

private:
    ThreadBudget& m_budget;
    IJobSystem& m_pool;
};

std::string CpuName() {
    std::string name;
#if defined(__APPLE__)
    char buffer[256] = {};
    std::size_t size = sizeof(buffer);
    if (sysctlbyname("machdep.cpu.brand_string", buffer, &size, nullptr, 0) == 0) { name = buffer; }
#elif defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86))
    unsigned int regs[12] = {};
    for (unsigned int i = 0; i < 3; ++i) {
#if defined(_MSC_VER)
        __cpuid(reinterpret_cast<int*>(regs + i * 4), static_cast<int>(0x80000002u + i));
#else
        __get_cpuid(0x80000002u + i, &regs[i * 4], &regs[i * 4 + 1], &regs[i * 4 + 2], &regs[i * 4 + 3]);
#endif
    }
    char text[49] = {};
    std::memcpy(text, regs, 48);
    name = text;
#elif defined(__linux__)
    if (std::FILE* f = std::fopen("/proc/cpuinfo", "r")) {
        char line[512];
        while (std::fgets(line, sizeof(line), f)) {
            if (std::strncmp(line, "model name", 10) == 0 || std::strncmp(line, "Hardware", 8) == 0) {
                if (const char* colon = std::strchr(line, ':')) { name = colon + 1; }
                break;
            }
        }
        std::fclose(f);
    }
#endif
    // trim + collapse whitespace
    std::string out;
    for (char c : name) {
        const bool space = c == ' ' || c == '\t' || c == '\n' || c == '\r';
        if (space) {
            if (!out.empty() && out.back() != ' ') { out += ' '; }
        } else {
            out += c;
        }
    }
    while (!out.empty() && out.back() == ' ') { out.pop_back(); }
    return out.empty() ? std::string("unknown CPU") : out;
}

} // namespace

ThreadBudget::ThreadBudget(std::string name, int setting, IJobSystem& pool)
    : m_name(std::move(name)), m_label("threads: " + m_name), m_setting(setting), m_max(pool.WorkerCount() + 1), m_threads(m_max),
      m_jobs(std::make_unique<BudgetJobs>(*this, pool)) {
    if (setting != kAuto) {
        SetThreads(static_cast<std::uint32_t>(std::max(setting, 1)));
        m_decided = true;
    }
}

ThreadBudget::~ThreadBudget() = default;

void ThreadBudget::SetThreads(std::uint32_t threads) { m_threads.store(std::clamp<std::uint32_t>(threads, 1, m_max), std::memory_order_relaxed); }

void ThreadBudget::AddTime(double ms) noexcept {
    if (ms > 0.0) { m_nanoseconds.fetch_add(static_cast<std::uint64_t>(ms * 1e6), std::memory_order_relaxed); }
}

double ThreadBudget::TakeTime() noexcept { return static_cast<double>(m_nanoseconds.exchange(0, std::memory_order_relaxed)) * 1e-6; }

ThreadBudget& ThreadBudgets::Get(std::string_view name, int defaultSetting) {
    for (auto& b : m_budgets) {
        if (b->Name() == name) { return *b; }
    }
    int setting = defaultSetting;
    for (const Entry& e : m_configured) {
        if (e.name == name) { setting = e.value; }
    }
    auto budget = std::make_unique<ThreadBudget>(std::string(name), setting, m_pool);
    if (setting == ThreadBudget::kAuto) {
        for (const Entry& e : m_saved) {
            if (e.name == name) {
                budget->SetThreads(static_cast<std::uint32_t>(e.value));
                budget->SetDecided(true);
            }
        }
    }
    m_budgets.push_back(std::move(budget));
    return *m_budgets.back();
}

void ThreadBudgets::Configure(std::string name, int setting) {
    std::erase_if(m_configured, [&](const Entry& e) { return e.name == name; });
    m_configured.push_back({std::move(name), setting < 1 ? ThreadBudget::kAuto : setting});
}

void ThreadBudgets::Load(std::string_view text) {
    m_saved.clear();
    const std::string machine = MachineKey();
    bool sameMachine = false;
    std::vector<Entry> entries;
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t end = text.find('\n', pos);
        if (end == std::string_view::npos) { end = text.size(); }
        std::string_view line = text.substr(pos, end - pos);
        pos = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) { line.remove_suffix(1); }
        if (line.empty() || line.front() == '#') { continue; }
        if (line.starts_with("machine:")) {
            std::string_view key = line.substr(8);
            while (!key.empty() && key.front() == ' ') { key.remove_prefix(1); }
            sameMachine = key == machine;
            continue;
        }
        const std::size_t space = line.rfind(' ');
        if (space == std::string_view::npos) { continue; }
        int value = 0;
        for (char c : line.substr(space + 1)) {
            if (c < '0' || c > '9' || value > 99999) { value = -1; break; } // (a long number: not a thread count, and no int overflow)
            value = value * 10 + (c - '0');
        }
        if (value >= 1) { entries.push_back({std::string(line.substr(0, space)), value}); }
    }
    if (sameMachine) { m_saved = std::move(entries); }
}

std::string ThreadBudgets::Save() const {
    std::string out = "# MacroEngine thread budgets: how many threads each part of the engine uses on this machine, chosen\n"
                      "# by calibration during play (the fewest threads within 5% of the fastest). Edit a number to pin it;\n"
                      "# delete this file or run with --calibrate-threads to calibrate again.\n"
                      "machine: " + MachineKey() + "\n";
    std::vector<std::string> written;
    for (const auto& b : m_budgets) {
        if (b->Setting() == ThreadBudget::kAuto && b->Decided()) {
            out += b->Name() + " " + std::to_string(b->Threads()) + "\n";
            written.push_back(b->Name());
        }
    }
    for (const Entry& e : m_saved) { // budgets this run did not use (another renderer, ...)
        if (std::find(written.begin(), written.end(), e.name) == written.end()) { out += e.name + " " + std::to_string(e.value) + "\n"; }
    }
    return out;
}

std::string ThreadBudgets::MachineKey() {
#if MACRO_HAS_STD_THREADS
    const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
#elif MACRO_WEB_THREADS
    const unsigned hw = static_cast<unsigned>(std::max(1, macro_web_hardware_concurrency()));
#else
    const unsigned hw = 1;
#endif
    std::string key = CpuName() + ", " + std::to_string(hw) + " hardware threads";
#if defined(NDEBUG)
    key += ", release build";
#else
    key += ", debug build";
#endif
    return key;
}

} // namespace macro
