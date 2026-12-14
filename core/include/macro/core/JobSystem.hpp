#pragma once
// Job system: the engine's one way to use more than one core.
//
//   jobs.ParallelFor(cars.size(), 1, [&](std::uint32_t begin, std::uint32_t end, std::uint32_t worker) { ... });
//
// Two kinds of work:
//  - ParallelFor: a range split into chunks. Worker threads and the calling thread pull chunks from a
//    shared atomic cursor until none are left; returns when the whole range is done.
//  - Run/Wait: one independent task per call, for systems with their own scheduling (Box2D's solver
//    enqueues one task per worker; its tasks synchronise with each other, so they must run on
//    distinct threads - Wait() therefore never runs other tasks while it waits).
//
// Implementations:
//  - InlineJobSystem: everything runs immediately on the calling thread (EngineConfig::workerThreads
//    = 0, and every platform without threads). Results are identical, only slower.
//  - ThreadPoolJobSystem: N std::thread workers (desktop).
//  - Web Workers (WebAssembly): see apps/web - same interface.
// Worker index 0 is always the calling (main) thread; pool threads are 1..WorkerCount().
#include <atomic>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>
#include "macro/core/NonCopyable.hpp"

namespace macro {

/// Non-owning reference to a callable (no allocation; the callable must outlive the call).
template <typename Signature>
class FunctionRef;

template <typename R, typename... Args>
class FunctionRef<R(Args...)> {
public:
    template <typename F>
        requires(!std::is_same_v<std::remove_cvref_t<F>, FunctionRef>)
    FunctionRef(F&& f) noexcept // NOLINT: implicit by design
        : m_object(const_cast<void*>(static_cast<const void*>(&f))),
          m_call([](void* o, Args... args) -> R { return (*static_cast<std::remove_reference_t<F>*>(o))(std::forward<Args>(args)...); }) {}
    R operator()(Args... args) const { return m_call(m_object, std::forward<Args>(args)...); }

private:
    void* m_object;
    R (*m_call)(void*, Args...);
};

using RangeFn = FunctionRef<void(std::uint32_t begin, std::uint32_t end, std::uint32_t worker)>;
using TaskFn = void (*)(void* context);

/// Handle of a task started with Run(); pass it to Wait() exactly once.
struct JobHandle {
    void* slot = nullptr;
    bool IsValid() const noexcept { return slot != nullptr; }
};

class IJobSystem : public NonCopyable {
public:
    virtual ~IJobSystem() = default;
    /// Extra threads besides the caller (0 = single-threaded).
    virtual std::uint32_t WorkerCount() const = 0;
    /// Splits [0, count) into chunks of at least `grain` and runs them on all threads; blocks until done.
    virtual void ParallelFor(std::uint32_t count, std::uint32_t grain, RangeFn fn) = 0;
    /// ParallelFor on at most `threads` threads, the caller included (1 = all on the caller). See ThreadBudget.hpp.
    virtual void ParallelForCapped(std::uint32_t count, std::uint32_t grain, std::uint32_t threads, RangeFn fn) {
        (void)threads;
        ParallelFor(count, grain, fn);
    }
    /// Starts one task. May run it immediately (returns an invalid handle) if no worker can take it.
    virtual JobHandle Run(TaskFn fn, void* context) = 0;
    /// Waits for a task from Run(). Does not execute other tasks meanwhile. Call it exactly once per handle: the
    /// handle's slot is recycled for later tasks afterwards.
    virtual void Wait(JobHandle handle) = 0;
};

/// Single-threaded implementation: runs everything on the caller.
class InlineJobSystem final : public IJobSystem {
public:
    std::uint32_t WorkerCount() const override { return 0; }
    void ParallelFor(std::uint32_t count, std::uint32_t, RangeFn fn) override {
        if (count) { fn(0, count, 0); }
    }
    JobHandle Run(TaskFn fn, void* context) override {
        fn(context);
        return {};
    }
    void Wait(JobHandle) override {}
};

/// Creates the best job system for this platform. `threads` < 0 = hardware threads - 1, 0 = inline.
std::unique_ptr<IJobSystem> CreateJobSystem(int threads);

} // namespace macro
