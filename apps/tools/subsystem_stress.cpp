// Subsystem stress test: each subsystem on a doubling ladder of load until a step takes longer than the budget (or
// the ladder's top), with per-step time, time per item, heap allocations, bytes allocated, peak live heap and
// process peak RSS - and after every subsystem a leak check (live heap back to where it started).
//
//   subsystem_stress                      every subsystem, 0.5 s budget per step
//   subsystem_stress --only ecs,json      some of them
//   subsystem_stress --budget 2 --json out.json
//
// Heap figures come from this binary's own operator new / delete (every C++ allocation in it, the engine's
// included): counts, bytes, live and peak live. RSS from /proc/self/status (Linux) or getrusage.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <new>
#include <string>
#include <vector>

#if defined(__linux__) || defined(__APPLE__)
#include <sys/resource.h>
#endif

#include "macro/core/Bvh.hpp"
#include "macro/core/ui/Imui.hpp"
#include "macro/core/Ecs.hpp"
#include "macro/core/EventQueue.hpp"
#include "macro/core/JobSystem.hpp"
#include "macro/core/Json.hpp"
#include "macro/net/Datagram.hpp"
#include "macro/net/PeerTransport.hpp"

namespace {

// ---- heap accounting (every operator new / delete in the process) ----
std::atomic<std::uint64_t> g_allocs{0}, g_frees{0}, g_bytes{0};
std::atomic<std::int64_t> g_live{0}, g_peak{0};

// (portable over-aligned blocks: malloc'd with room to align; the size and the malloc'd pointer sit just in front)
void* Allocate(std::size_t n, std::size_t align) {
    const std::size_t a = std::max<std::size_t>(align, 16);
    void* raw = std::malloc(n + a + 16);
    if (!raw) { throw std::bad_alloc(); }
    const std::uintptr_t user = (reinterpret_cast<std::uintptr_t>(raw) + 16 + a - 1) & ~std::uintptr_t(a - 1);
    reinterpret_cast<std::size_t*>(user)[-2] = n, reinterpret_cast<void**>(user)[-1] = raw;
    g_allocs.fetch_add(1, std::memory_order_relaxed), g_bytes.fetch_add(n, std::memory_order_relaxed);
    const std::int64_t live = g_live.fetch_add(std::int64_t(n), std::memory_order_relaxed) + std::int64_t(n);
    std::int64_t peak = g_peak.load(std::memory_order_relaxed);
    while (live > peak && !g_peak.compare_exchange_weak(peak, live, std::memory_order_relaxed)) {}
    return reinterpret_cast<void*>(user);
}
void Free(void* p, std::size_t) {
    if (!p) { return; }
    g_frees.fetch_add(1, std::memory_order_relaxed), g_live.fetch_sub(std::int64_t(static_cast<std::size_t*>(p)[-2]), std::memory_order_relaxed);
    std::free(static_cast<void**>(p)[-1]);
}

double PeakRssMb() {
#if defined(__linux__)
    if (std::FILE* f = std::fopen("/proc/self/status", "r")) {
        char line[256];
        double kb = 0;
        while (std::fgets(line, sizeof line, f)) {
            if (std::strncmp(line, "VmHWM:", 6) == 0) { kb = std::atof(line + 6); }
        }
        std::fclose(f);
        return kb / 1024.0;
    }
#endif
#if defined(__linux__) || defined(__APPLE__)
    rusage u{};
    getrusage(RUSAGE_SELF, &u);
#if defined(__APPLE__)
    return double(u.ru_maxrss) / (1024.0 * 1024.0);
#else
    return double(u.ru_maxrss) / 1024.0;
#endif
#else
    return 0.0;
#endif
}

struct Step {
    std::string subsystem, what;
    std::uint64_t items = 0;
    double ms = 0, nsPerItem = 0, peakLiveMb = 0, rssMb = 0;
    std::uint64_t allocs = 0, bytes = 0;
};
std::vector<Step> g_steps;
struct Leak { std::string subsystem; std::int64_t bytes; };
std::vector<Leak> g_leaks;

/// Runs fn(items) on a doubling ladder from `start` to `top` while a step stays under the budget.
void Ladder(const std::string& subsystem, const std::string& what, std::uint64_t start, std::uint64_t top, double budgetMs,
            const std::function<void(std::uint64_t)>& fn) {
    for (std::uint64_t n = start; n <= top; n *= 2) {
        const std::uint64_t a0 = g_allocs.load(), b0 = g_bytes.load();
        const std::int64_t live0 = g_live.load();
        g_peak.store(live0);
        const auto t0 = std::chrono::steady_clock::now();
        fn(n);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        Step s{subsystem, what, n, ms, ms * 1e6 / double(n), double(g_peak.load() - live0) / (1024.0 * 1024.0), PeakRssMb(), g_allocs.load() - a0, g_bytes.load() - b0};
        std::printf("%-8s %-28s %10llu items %9.2f ms %8.1f ns/item %9llu allocs %9.1f MB alloc'd %8.1f MB peak live %8.1f MB RSS\n", subsystem.c_str(), what.c_str(),
                    (unsigned long long)n, ms, s.nsPerItem, (unsigned long long)s.allocs, double(s.bytes) / (1024.0 * 1024.0), s.peakLiveMb, s.rssMb);
        g_steps.push_back(s);
        if (ms > budgetMs) { break; }
    }
}

struct Position { float x, y, z; };
struct Velocity { float x, y, z; };
struct Health { int hp; };
struct Hit { std::uint32_t target; float amount; };

} // namespace

void* operator new(std::size_t n) { return Allocate(n, 16); }
void* operator new[](std::size_t n) { return Allocate(n, 16); }
void* operator new(std::size_t n, std::align_val_t a) { return Allocate(n, std::size_t(a)); }
void* operator new[](std::size_t n, std::align_val_t a) { return Allocate(n, std::size_t(a)); }
void operator delete(void* p) noexcept { Free(p, 16); }
void operator delete[](void* p) noexcept { Free(p, 16); }
void operator delete(void* p, std::size_t) noexcept { Free(p, 16); }
void operator delete[](void* p, std::size_t) noexcept { Free(p, 16); }
void operator delete(void* p, std::align_val_t a) noexcept { Free(p, std::size_t(a)); }
void operator delete[](void* p, std::align_val_t a) noexcept { Free(p, std::size_t(a)); }
void operator delete(void* p, std::size_t, std::align_val_t a) noexcept { Free(p, std::size_t(a)); }
void operator delete[](void* p, std::size_t, std::align_val_t a) noexcept { Free(p, std::size_t(a)); }

int main(int argc, char** argv) {
    double budgetMs = 500.0;
    std::string only, jsonPath;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--budget" && i + 1 < argc) { budgetMs = std::atof(argv[++i]) * 1000.0; }
        else if (a == "--only" && i + 1 < argc) { only = "," + std::string(argv[++i]) + ","; }
        else if (a == "--json" && i + 1 < argc) { jsonPath = argv[++i]; }
        else { std::printf("usage: subsystem_stress [--only ecs,jobs,events,json,bvh,imui,net] [--budget seconds] [--json file]\n"); return 2; }
    }
    g_steps.reserve(4096), g_leaks.reserve(64); // (the report's own storage must not grow inside a leak check)
    auto want = [&](const char* name) { return only.empty() || only.find("," + std::string(name) + ",") != std::string::npos; };
    auto subsystem = [&](const char* name, const std::function<void()>& body) {
        if (!want(name)) { return; }
        // Twice: the first pass may leave one-time state behind (type registries, thread-locals, statics); a leak is
        // what the second pass still adds.
        const std::int64_t before = g_live.load();
        body();
        const std::int64_t mid = g_live.load();
        const std::size_t steps = g_steps.size();
        std::printf("%-8s (second pass, for the leak check)\n", name);
        body();
        g_steps.resize(steps); // (the report keeps the first pass's numbers)
        const std::int64_t after = g_live.load();
        if (after != mid) { g_leaks.push_back({name, after - mid}); }
        std::printf("%-8s live heap: first pass %+lld bytes (one-time state), second pass %+lld%s\n", name, (long long)(mid - before), (long long)(after - mid),
                    after > mid ? "  <- LEAK" : "");
    };

    subsystem("ecs", [&] {
        Ladder("ecs", "create + 3 components", 1024, 1u << 22, budgetMs, [](std::uint64_t n) {
            macro::World w;
            for (std::uint64_t i = 0; i < n; ++i) {
                const macro::Entity e = w.Create();
                w.Add(e, Position{float(i), 0, 0}), w.Add(e, Velocity{1, 0, 0}), w.Add(e, Health{100});
            }
        });
        Ladder("ecs", "iterate 2 components x10", 1024, 1u << 22, budgetMs, [](std::uint64_t n) {
            macro::World w;
            for (std::uint64_t i = 0; i < n; ++i) { const macro::Entity e = w.Create(); w.Add(e, Position{}), w.Add(e, Velocity{1, 2, 3}); }
            for (int r = 0; r < 10; ++r) { w.Each<Position, Velocity>([](macro::Entity, Position& p, const Velocity& v) { p.x += v.x, p.y += v.y, p.z += v.z; }); }
        });
        Ladder("ecs", "create + destroy churn", 1024, 1u << 22, budgetMs, [](std::uint64_t n) {
            macro::World w;
            std::vector<macro::Entity> live;
            live.reserve(1024);
            for (std::uint64_t i = 0; i < n; ++i) {
                if (live.size() == 1024) { w.Destroy(live[i % 1024]), live[i % 1024] = w.Create(); w.Add(live[i % 1024], Health{1}); continue; }
                live.push_back(w.Create()), w.Add(live.back(), Health{1});
            }
        });
    });
    subsystem("jobs", [&] {
        const std::unique_ptr<macro::IJobSystem> jobs = macro::CreateJobSystem(-1);
        Ladder("jobs", "ParallelFor tiny items", 1u << 14, 1u << 27, budgetMs, [&](std::uint64_t n) {
            std::vector<float> data(std::size_t(std::min<std::uint64_t>(n, 1u << 20)), 1.0f);
            jobs->ParallelFor(std::uint32_t(n), 4096, [&](std::uint32_t begin, std::uint32_t end, std::uint32_t) {
                for (std::uint32_t i = begin; i < end; ++i) { data[i & (data.size() - 1)] *= 1.0001f; }
            });
        });
        Ladder("jobs", "Run + Wait single jobs", 256, 1u << 22, budgetMs, [&](std::uint64_t n) {
            std::atomic<std::uint64_t> sum{0};
            for (std::uint64_t i = 0; i < n; ++i) {
                const macro::JobHandle h = jobs->Run([](void* c) { static_cast<std::atomic<std::uint64_t>*>(c)->fetch_add(1, std::memory_order_relaxed); }, &sum);
                jobs->Wait(h);
            }
        });
    });
    subsystem("events", [&] {
        Ladder("events", "publish + update + drain", 1024, 1u << 24, budgetMs, [](std::uint64_t n) {
            macro::EventQueue<Hit> q;
            float total = 0;
            for (std::uint64_t i = 0; i < n; ++i) {
                q.Publish(Hit{std::uint32_t(i), 1.0f});
                if ((i & 1023) == 1023) { q.Update(), q.Drain([&](const Hit& h) { total += h.amount; }); }
            }
        });
    });
    subsystem("json", [&] {
        Ladder("json", "parse objects", 256, 1u << 22, budgetMs, [](std::uint64_t n) {
            std::string text = "[";
            text.reserve(std::size_t(n) * 48);
            for (std::uint64_t i = 0; i < n; ++i) { text += (i ? ",{\"id\":" : "{\"id\":") + std::to_string(i) + ",\"name\":\"item\",\"v\":[1.5,2,3]}"; }
            text += "]";
            std::string error;
            const macro::Json j = macro::Json::Parse(text, &error);
            if (!error.empty()) { std::printf("json error: %s\n", error.c_str()); }
        });
    });
    subsystem("bvh", [&] {
        Ladder("bvh", "build over boxes", 1024, 1u << 23, budgetMs, [](std::uint64_t n) {
            std::vector<macro::Aabb> boxes(n);
            std::uint32_t seed = 1;
            auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return float(seed >> 8) / 16777216.0f; };
            for (macro::Aabb& b : boxes) { const macro::Vec3 c{rnd() * 100, rnd() * 100, rnd() * 100}; b.min = c, b.max = c + macro::Vec3{0.5f, 0.5f, 0.5f}; }
            macro::Bvh bvh;
            bvh.Build(boxes);
        });
    });

    subsystem("imui", [&] {
        // a tool panel of n widgets (buttons / sliders / checkboxes / text), 10 frames: layout + draw list per frame
        Ladder("imui", "widgets x10 frames", 64, 1u << 20, budgetMs, [](std::uint64_t n) {
            macro::imui::Context ui;
            float v = 0.5f;
            bool b = false;
            for (int frame = 0; frame < 10; ++frame) {
                macro::imui::Input in;
                in.viewport = {1920, 1080}, in.mouse = {100, 100};
                ui.BeginFrame(in);
                ui.Begin("stress", {10, 10}, {400, 1000});
                for (std::uint64_t i = 0; i < n; ++i) {
                    ui.PushId(int(i));
                    switch (i & 3) {
                        case 0: ui.Button("button"); break;
                        case 1: ui.SliderFloat("slider", &v, 0.0f, 1.0f); break;
                        case 2: ui.Checkbox("check", &b); break;
                        default: ui.Text("some text"); break;
                    }
                    ui.PopId();
                }
                ui.End();
                ui.EndFrame();
            }
        });
    });
    int failures = 0;
    subsystem("net", [&] {
        // receive path: 10k small messages (reliable + sequenced) through our UDP stack over real localhost sockets
        // (the simulated network copies every datagram itself); after warm-up the receiver's Poll must allocate
        // nothing: payloads are views into reused buffers
        using namespace macro::net;
        TransportDesc desc;
        PeerTransport server, client;
        std::uint16_t port = 0;
        for (std::uint16_t p = 47000; p < 47100 && !port; ++p) { if (server.Listen(p, desc)) { port = p; } }
        const PeerId to = client.Connect("127.0.0.1:" + std::to_string(port), desc);
        std::vector<NetEvent> se, ce;
        se.reserve(1024), ce.reserve(1024);
        std::uint64_t received = 0, pollAllocs = 0, pollBytes = 0;
        auto frame = [&](bool count) {
            ce.clear(), client.Poll(ce);
            se.clear();
            const std::uint64_t a0 = g_allocs.load(), b0 = g_bytes.load();
            server.Poll(se);
            if (count) { pollAllocs += g_allocs.load() - a0, pollBytes += g_bytes.load() - b0; }
            for (const NetEvent& e : se) { received += e.type == NetEvent::Type::Message; }
        };
        for (int i = 0; i < 50; ++i) { frame(false); }
        std::byte msg[48] = {};
        auto run = [&](int messages, bool count) {
            for (int i = 0; i < messages; ++i) {
                msg[0] = std::byte(i);
                client.Send(to, std::uint8_t(i & 1), msg);
                if (i % 20 == 19) { frame(count); }
            }
            for (int i = 0; i < 20; ++i) { frame(count); }
        };
        run(2000, false); // warm-up: buffers grow to their working size
        const std::uint64_t before = received;
        const auto t0 = std::chrono::steady_clock::now();
        run(10000, true);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::printf("net      receive: %llu messages, %llu allocations in the receiver's Poll (%llu bytes), %.1f ms\n",
                    (unsigned long long)(received - before), (unsigned long long)pollAllocs, (unsigned long long)pollBytes, ms);
        if (pollAllocs != 0) { std::printf("net      FAIL: the receive path allocated\n"), ++failures; }
    });
    std::printf("\nheap: %llu allocations, %llu frees, %.1f MB allocated in all, %.1f MB peak RSS\n", (unsigned long long)g_allocs.load(), (unsigned long long)g_frees.load(),
                double(g_bytes.load()) / (1024.0 * 1024.0), PeakRssMb());
    for (const Leak& l : g_leaks) { std::printf("LEAK? %s: %lld bytes still live after its tests\n", l.subsystem.c_str(), (long long)l.bytes); }
    if (!jsonPath.empty()) {
        if (std::FILE* f = std::fopen(jsonPath.c_str(), "w")) {
            std::fprintf(f, "{\"steps\": [\n");
            for (std::size_t i = 0; i < g_steps.size(); ++i) {
                const Step& s = g_steps[i];
                std::fprintf(f, "  {\"subsystem\": \"%s\", \"what\": \"%s\", \"items\": %llu, \"ms\": %.3f, \"ns_per_item\": %.2f, \"allocs\": %llu, \"bytes\": %llu, \"peak_live_mb\": %.2f, \"rss_mb\": %.1f}%s\n",
                             s.subsystem.c_str(), s.what.c_str(), (unsigned long long)s.items, s.ms, s.nsPerItem, (unsigned long long)s.allocs, (unsigned long long)s.bytes, s.peakLiveMb,
                             s.rssMb, i + 1 < g_steps.size() ? "," : "");
            }
            std::fprintf(f, "], \"leaks\": %zu}\n", g_leaks.size());
            std::fclose(f);
        }
    }
    return g_leaks.empty() && failures == 0 ? 0 : 1;
}
