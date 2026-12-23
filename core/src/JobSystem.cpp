#include "macro/core/JobSystem.hpp"
#include <algorithm>
#include "macro/core/Threading.hpp"

#if MACRO_WEB_THREADS
#include <cstdlib>
#include <deque>
#include <new>
#endif
#if MACRO_HAS_STD_THREADS
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>
#endif

namespace macro {

#if MACRO_HAS_STD_THREADS
namespace {

/// Fixed pool of worker threads fed by one locked queue. Work items are either ParallelFor
/// "helpers" (pull chunks from a shared cursor) or single Run() tasks.
class ThreadPoolJobSystem final : public IJobSystem {
public:
    explicit ThreadPoolJobSystem(std::uint32_t threads) {
        m_threads.reserve(threads);
        for (std::uint32_t i = 0; i < threads; ++i) {
            m_threads.emplace_back([this, worker = i + 1] { WorkerLoop(worker); });
        }
    }
    ~ThreadPoolJobSystem() override {
        {
            std::lock_guard lock(m_mutex);
            m_stop = true;
        }
        m_wake.notify_all();
        for (std::thread& t : m_threads) { t.join(); }
    }

    std::uint32_t WorkerCount() const override { return static_cast<std::uint32_t>(m_threads.size()); }

    void ParallelFor(std::uint32_t count, std::uint32_t grain, RangeFn fn) override { ParallelForCapped(count, grain, 0xffffffffu, fn); }

    void ParallelForCapped(std::uint32_t count, std::uint32_t grain, std::uint32_t threads, RangeFn fn) override {
        if (count == 0) { return; }
        grain = std::max<std::uint32_t>(grain, 1);
        const std::uint32_t chunks = (count + grain - 1) / grain;
        if (chunks <= 1 || m_threads.empty() || threads <= 1) {
            fn(0, count, 0);
            return;
        }
        Range range{fn, count, grain};
        range.remaining.store(chunks, std::memory_order_relaxed);
        // Wake as many helpers as there are chunks beyond the caller's own (capped by the pool and the caller's budget).
        const std::uint32_t helpers = std::min({chunks - 1, WorkerCount(), threads - 1});
        {
            std::lock_guard lock(m_mutex);
            for (std::uint32_t i = 0; i < helpers; ++i) { m_queue.push_back(Item{&range, nullptr, nullptr, nullptr}); }
        }
        // Exactly as many wakes as helper items: notify_all woke every worker (31 on a 5950X) for a 3-chunk job, the
        // rest only to find the queue empty and sleep again (wake-ups cost latency and power).
        for (std::uint32_t i = 0; i < helpers; ++i) { m_wake.notify_one(); }
        Drain(range, 0); // the caller works too; afterwards every chunk has been claimed
        {
            // Helpers that never started still point at `range` (on this stack frame): remove them
            // first, under the lock, so no new helper can pick it up after this point...
            std::lock_guard lock(m_mutex);
            std::erase_if(m_queue, [&](const Item& item) { return item.range == &range; });
        }
        // ...then wait for the chunks still running and for every helper to let go of `range`.
        while (range.remaining.load(std::memory_order_acquire) != 0 || range.users.load(std::memory_order_acquire) != 0) {
            std::this_thread::yield();
        }
    }

    JobHandle Run(TaskFn fn, void* context) override {
        if (m_threads.empty()) {
            fn(context);
            return {};
        }
        std::atomic<bool>* done = nullptr;
        {
            std::lock_guard lock(m_mutex);
            // Completion flags are recycled (audit F-024: no allocation per task once warmed up).
            if (m_freeFlags.empty()) {
                m_flagStore.push_back(std::make_unique<std::atomic<bool>>(false));
                done = m_flagStore.back().get();
            } else {
                done = m_freeFlags.back(), m_freeFlags.pop_back();
            }
            done->store(false, std::memory_order_relaxed);
            m_queue.push_back(Item{nullptr, fn, context, done});
        }
        m_wake.notify_one();
        return JobHandle{done};
    }

    void Wait(JobHandle handle) override {
        if (!handle.IsValid()) { return; }
        auto* done = static_cast<std::atomic<bool>*>(handle.slot);
        // Spin briefly (tasks are short), then yield. Never run other work here: Box2D tasks
        // synchronise with each other and must each own a thread.
        for (int spin = 0; !done->load(std::memory_order_acquire); ++spin) {
            if (spin > 64) { std::this_thread::yield(); }
        }
        std::lock_guard lock(m_mutex);
        m_freeFlags.push_back(done); // the handle is spent: Wait exactly once per Run (documented)
    }

private:
    struct Range {
        RangeFn fn;
        std::uint32_t count, grain;
        // The chunk cursor every worker bumps gets its own cache line; the completion counters share another (they
        // are touched once per chunk too, but not in the claim's critical path).
        char padBefore[64]; // (explicit padding, not alignas: MSVC's C4324 "padded due to alignment")
        std::atomic<std::uint32_t> next{0};
        char padAfter[64];
        std::atomic<std::uint32_t> remaining{0};
        std::atomic<std::uint32_t> users{0};
        Range(RangeFn f, std::uint32_t c, std::uint32_t g) : fn(f), count(c), grain(g) {}
    };
    struct Item {
        Range* range;
        TaskFn fn;
        void* context;
        std::atomic<bool>* done;
    };

    static void Drain(Range& range, std::uint32_t worker) {
        for (;;) {
            const std::uint32_t begin = range.next.fetch_add(range.grain, std::memory_order_relaxed);
            if (begin >= range.count) { return; }
            const std::uint32_t end = std::min(begin + range.grain, range.count);
            range.fn(begin, end, worker);
            range.remaining.fetch_sub(1, std::memory_order_release);
        }
    }

    void WorkerLoop(std::uint32_t worker) {
        for (;;) {
            Item item{};
            {
                std::unique_lock lock(m_mutex);
                m_wake.wait(lock, [this] { return m_stop || !m_queue.empty(); });
                if (m_stop && m_queue.empty()) { return; }
                item = m_queue.front();
                m_queue.pop_front();
                if (item.range) { item.range->users.fetch_add(1, std::memory_order_acquire); } // under the lock
            }
            if (item.range) {
                Drain(*item.range, worker);
                item.range->users.fetch_sub(1, std::memory_order_release);
            } else {
                item.fn(item.context);
                item.done->store(true, std::memory_order_release);
            }
        }
    }

    std::vector<std::thread> m_threads;
    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::deque<Item> m_queue;
    std::vector<std::unique_ptr<std::atomic<bool>>> m_flagStore; ///< every completion flag ever made (stable addresses)
    std::vector<std::atomic<bool>*> m_freeFlags;                  ///< flags of finished, waited-for tasks
    bool m_stop = false;
};

} // namespace
#endif

} // namespace macro

#if MACRO_WEB_THREADS
// ------------------------------------------------------------------------------------------------ Web Workers
// The page (macro_web.js) creates one Web Worker per thread; each instantiates this same module with the same
// shared memory and calls macro_web_worker_entry, which switches to a stack of its own, sets up its
// thread-local storage and runs WorkerLoop. Workers sleep with memory.atomic.wait32; the main browser thread
// may not block, so it never waits on a futex - it works on the jobs itself and spins.
extern "C" {
__attribute__((import_module("macro"), import_name("spawn_worker"))) void macro_web_spawn_worker(int index, void* stackTop, void* tls, void* shared);
__attribute__((import_module("macro"), import_name("hardware_concurrency"))) int macro_web_hardware_concurrency();
void __wasm_init_tls(void* memory); // synthesised by wasm-ld for shared-memory builds
}

namespace macro {

SpinLock& HeapLock() noexcept {
    static SpinLock s_lock; // constant-initialised: usable before static constructors run
    return s_lock;
}

namespace {

struct WebTask {
    TaskFn fn;
    void* context;
    std::atomic<int> state{0}; // 0 queued, 1 running, 2 done
};

struct WebRange {
    RangeFn fn;
    std::uint32_t count, grain;
    std::atomic<std::uint32_t> next{0};
    std::atomic<std::uint32_t> remaining{0};
    std::atomic<std::uint32_t> users{0};
    WebRange(RangeFn f, std::uint32_t c, std::uint32_t g) : fn(f), count(c), grain(g) {}
};

struct WebItem {
    WebRange* range;
    WebTask* task;
};

/// State shared with the workers. It is never freed: a worker that is still being instantiated by the
/// browser when the job system shuts down must find valid memory (and the stop flag) when it starts.
struct WebShared {
    SpinLock lock;
    std::deque<WebItem> queue;
    std::atomic<std::uint32_t> signal{0}; // futex word: bumped whenever work is queued (or on stop)
    std::atomic<bool> stop{false};
    std::atomic<std::uint32_t> started{0};

    void Wake(std::uint32_t count) {
        signal.fetch_add(1, std::memory_order_release);
        __builtin_wasm_memory_atomic_notify(reinterpret_cast<int*>(&signal), count);
    }
};

std::atomic<std::uint32_t> g_workerItems{0}; // work items run by workers (diagnostics, see below)

void DrainWeb(WebRange& range, std::uint32_t worker) {
    for (;;) {
        const std::uint32_t begin = range.next.fetch_add(range.grain, std::memory_order_relaxed);
        if (begin >= range.count) { return; }
        range.fn(begin, std::min(begin + range.grain, range.count), worker);
        range.remaining.fetch_sub(1, std::memory_order_release);
    }
}

__attribute__((noinline)) void WorkerLoop(WebShared& shared, std::uint32_t worker) {
    shared.started.fetch_add(1, std::memory_order_relaxed);
    for (;;) {
        const std::uint32_t seen = shared.signal.load(std::memory_order_acquire);
        if (shared.stop.load(std::memory_order_acquire)) { return; }
        WebItem item{};
        bool found = false;
        {
            LockGuard guard(shared.lock);
            while (!shared.queue.empty() && !found) {
                item = shared.queue.front();
                shared.queue.pop_front();
                if (item.range) {
                    item.range->users.fetch_add(1, std::memory_order_acquire);
                    found = true;
                } else {
                    int expected = 0; // claimed under the lock: Wait() may take a queued task back
                    found = item.task->state.compare_exchange_strong(expected, 1, std::memory_order_acq_rel);
                }
            }
        }
        if (!found) {
            __builtin_wasm_memory_atomic_wait32(reinterpret_cast<int*>(&shared.signal), static_cast<int>(seen), -1);
            continue;
        }
        g_workerItems.fetch_add(1, std::memory_order_relaxed);
        if (item.range) {
            DrainWeb(*item.range, worker);
            item.range->users.fetch_sub(1, std::memory_order_release);
        } else {
            item.task->fn(item.task->context);
            item.task->state.store(2, std::memory_order_release);
        }
    }
}

class WebJobSystem final : public IJobSystem {
public:
    explicit WebJobSystem(std::uint32_t threads) : m_shared(new WebShared), m_workers(threads) {
        constexpr std::size_t kStack = 512 * 1024;
        const std::size_t tlsAlign = std::max<std::size_t>(__builtin_wasm_tls_align(), 16);
        const std::size_t tlsSize = (std::max<std::size_t>(__builtin_wasm_tls_size(), 16) + tlsAlign - 1) / tlsAlign * tlsAlign;
        for (std::uint32_t i = 0; i < threads; ++i) {
            // Owned by the worker for the page's lifetime (a Web Worker cannot be joined).
            auto* stack = static_cast<char*>(std::aligned_alloc(16, kStack));
            void* tls = std::aligned_alloc(tlsAlign, tlsSize);
            macro_web_spawn_worker(static_cast<int>(i + 1), stack + kStack, tls, m_shared);
        }
    }
    ~WebJobSystem() override {
        m_shared->stop.store(true, std::memory_order_release);
        m_shared->Wake(0xffffffffu);
    }

    std::uint32_t WorkerCount() const override { return m_workers; }

    void ParallelFor(std::uint32_t count, std::uint32_t grain, RangeFn fn) override { ParallelForCapped(count, grain, 0xffffffffu, fn); }

    void ParallelForCapped(std::uint32_t count, std::uint32_t grain, std::uint32_t threads, RangeFn fn) override {
        if (count == 0) { return; }
        grain = std::max<std::uint32_t>(grain, 1);
        const std::uint32_t chunks = (count + grain - 1) / grain;
        if (chunks <= 1 || m_workers == 0 || threads <= 1) {
            fn(0, count, 0);
            return;
        }
        WebRange range{fn, count, grain};
        range.remaining.store(chunks, std::memory_order_relaxed);
        const std::uint32_t helpers = std::min({chunks - 1, m_workers, threads - 1});
        {
            LockGuard guard(m_shared->lock);
            for (std::uint32_t i = 0; i < helpers; ++i) { m_shared->queue.push_back(WebItem{&range, nullptr}); }
        }
        m_shared->Wake(helpers);
        DrainWeb(range, 0); // the caller works too (and does everything if no worker has started yet)
        {
            LockGuard guard(m_shared->lock);
            std::erase_if(m_shared->queue, [&](const WebItem& item) { return item.range == &range; });
        }
        while (range.remaining.load(std::memory_order_acquire) != 0 || range.users.load(std::memory_order_acquire) != 0) {}
    }

    JobHandle Run(TaskFn fn, void* context) override {
        if (m_workers == 0) {
            fn(context);
            return {};
        }
        auto* task = new WebTask{fn, context};
        {
            LockGuard guard(m_shared->lock);
            m_shared->queue.push_back(WebItem{nullptr, task});
        }
        m_shared->Wake(1);
        return JobHandle{task};
    }

    void Wait(JobHandle handle) override {
        if (!handle.IsValid()) { return; }
        auto* task = static_cast<WebTask*>(handle.slot);
        bool mine = false;
        {
            // A task no worker has picked up yet (workers still starting, or all busy) runs right here.
            // This is safe for Box2D: a late worker task only finds the "finished" signal and returns.
            LockGuard guard(m_shared->lock);
            int expected = 0;
            if (task->state.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
                mine = true;
                std::erase_if(m_shared->queue, [&](const WebItem& item) { return item.task == task; });
            }
        }
        if (mine) {
            task->fn(task->context);
        } else {
            while (task->state.load(std::memory_order_acquire) != 2) {} // the main thread may not block
        }
        delete task;
    }

private:
    WebShared* m_shared;
    std::uint32_t m_workers;
};

} // namespace
} // namespace macro

// Diagnostics for the page: workers running, and work items they have executed so far.
extern "C" __attribute__((export_name("macro_web_worker_stats"))) std::uint32_t macro_web_worker_stats(int which) {
    return which == 0 ? macro::g_workerItems.load(std::memory_order_relaxed) : 0;
}

// Runs on a freshly instantiated worker: nothing may touch the shadow stack before it is switched.
extern "C" __attribute__((export_name("macro_web_worker_entry"))) void macro_web_worker_entry(void* stackTop, void* tls, void* shared, int index) {
    __asm__ volatile("local.get %0\n\tglobal.set __stack_pointer" ::"r"(stackTop));
    __wasm_init_tls(tls);
    macro::WorkerLoop(*static_cast<macro::WebShared*>(shared), static_cast<std::uint32_t>(index));
}

// C++ allocations can happen on workers (job bodies use std::vector etc.): serialise them.
void* operator new(std::size_t size) {
    void* p;
    {
        macro::LockGuard guard(macro::HeapLock());
        p = std::malloc(size ? size : 1);
    }
    if (!p) { __builtin_trap(); }
    return p;
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    macro::LockGuard guard(macro::HeapLock());
    return std::malloc(size ? size : 1);
}
void* operator new[](std::size_t size, const std::nothrow_t& t) noexcept { return ::operator new(size, t); }
void* operator new(std::size_t size, std::align_val_t align) {
    const std::size_t a = std::max(static_cast<std::size_t>(align), sizeof(void*));
    void* p;
    {
        macro::LockGuard guard(macro::HeapLock());
        p = std::aligned_alloc(a, (std::max<std::size_t>(size, 1) + a - 1) / a * a);
    }
    if (!p) { __builtin_trap(); }
    return p;
}
void* operator new[](std::size_t size, std::align_val_t align) { return ::operator new(size, align); }
void operator delete(void* p) noexcept {
    macro::LockGuard guard(macro::HeapLock());
    std::free(p);
}
void operator delete[](void* p) noexcept { ::operator delete(p); }
void operator delete(void* p, std::size_t) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { ::operator delete(p); }
void operator delete(void* p, std::align_val_t) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::align_val_t) noexcept { ::operator delete(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { ::operator delete(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { ::operator delete(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { ::operator delete(p); }
#endif

namespace macro {

std::unique_ptr<IJobSystem> CreateJobSystem(int threads) {
#if MACRO_HAS_STD_THREADS
    if (threads < 0) {
        const unsigned hw = std::thread::hardware_concurrency();
        // Every core but the caller's: idle workers sleep, and each consumer's ThreadBudget decides how many it uses.
        threads = hw > 1 ? static_cast<int>(hw - 1) : 0;
    }
    if (threads > 0) { return std::make_unique<ThreadPoolJobSystem>(static_cast<std::uint32_t>(std::min(threads, 63))); }
#elif MACRO_WEB_THREADS
    if (threads < 0) {
        const int hw = macro_web_hardware_concurrency(); // 0 when the page cannot share memory
        threads = hw > 1 ? std::min(hw - 1, 15) : 0;
    }
    if (threads > 0) { return std::make_unique<WebJobSystem>(static_cast<std::uint32_t>(std::min(threads, 15))); }
#else
    (void)threads;
#endif
    return std::make_unique<InlineJobSystem>();
}

} // namespace macro
