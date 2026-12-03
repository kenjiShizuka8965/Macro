// Minimal self-contained test runner for the core module (no external framework).
#include <cstdio>
#include "macro/core/Components.hpp"
#include "macro/core/Events.hpp"
#include "macro/core/FileSystem.hpp"
#include "macro/core/GameModule.hpp"
#include "macro/core/Random.hpp"
#include "macro/core/Scheduler.hpp"
#include "macro/core/Units.hpp"

using namespace macro;
using namespace macro::literals;

static int g_failures = 0;
#define CHECK(cond) do { if (!(cond)) { ++g_failures; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)

// ---- compile-time checks ------------------------------------------------------------------
constexpr ReferenceResolution kRef{1920, 1080};
using Ui = Canvas<kRef>;
static_assert(Ui::Point(960_px, 50_pct) == Vec2{0.5f, 0.5f});
static_assert(Ui::Size(1920_px, 100_pct) == Vec2{1.0f, 1.0f});
static_assert(Ui::Width(0.25_n) == 0.25f);
static_assert(TypeIdOf<Transform>() != TypeIdOf<Parent>());
static_assert(TypeIdOf<Transform>() == TypeIdOf<Transform>());
static_assert(Component<Transform> && Component<Name>);
static_assert("jump"_id == "jump"_id && !("jump"_id == "fire"_id));
static_assert([] { Random r(42); Random s(42); return r.NextU32() == s.NextU32(); }());

struct Velocity { Vec2 v; };
struct Hit { int damage; };

int main() {
    // ECS
    World world;
    Entity a = world.Create();
    Entity b = world.Create();
    world.Add<Transform>(a);
    world.Add<Velocity>(a, {{1, 0}});
    world.Add<Transform>(b);
    int visited = 0;
    world.Each<Transform, Velocity>([&](Entity, Transform& t, Velocity& v) { t.local.position += v.v; ++visited; });
    CHECK(visited == 1);
    CHECK(world.Get<Transform>(a)->local.position.x == 1.0f);
    world.Destroy(a);
    CHECK(!world.IsAlive(a));
    Entity c = world.Create(); // reuses a's slot with a new generation
    CHECK(c.index == a.index && c.generation != a.generation);
    CHECK(world.Get<Transform>(a) == nullptr);
    // removal during iteration
    for (int i = 0; i < 100; ++i) { world.Add<Velocity>(world.Create()); }
    world.Each<Velocity>([&](Entity e, Velocity&) { world.Destroy(e); });
    CHECK(world.Pool<Velocity>().Size() == 0);

    // Events: immediate, deferred, owner removal
    EventBus bus;
    int hits = 0;
    bus.Subscribe<Hit>([&](const Hit& h) { hits += h.damage; }, 7);
    bus.Publish(Hit{2});
    bus.Enqueue(Hit{3});
    CHECK(hits == 2);
    bus.Flush();
    CHECK(hits == 5);
    bus.UnsubscribeOwner(7);
    bus.Publish(Hit{10});
    CHECK(hits == 5);

    // Scheduler order & owner removal
    SystemScheduler sched;
    std::string order;
    sched.Add("b", Phase::Update, [&](World&, const FrameTime&) { order += 'b'; }, 1, 10);
    sched.Add("a", Phase::Update, [&](World&, const FrameTime&) { order += 'a'; }, 2, 0);
    FrameTime ft;
    sched.Run(Phase::Update, world, ft);
    CHECK(order == "ab");
    sched.RemoveOwner(2);
    sched.Run(Phase::Update, world, ft);
    CHECK(order == "abb");

    // URIs / VFS
    CHECK(Uri("game://textures/car.png").Extension() == "png");
    CHECK(!Uri("game://../secret").IsValid());
    CHECK(Uri("textures\\a.png").ToString() == "game://textures/a.png");
    VirtualFileSystem vfs;
    vfs.Mount("mem", std::make_unique<MemoryMount>());
    vfs.WriteText(Uri("mem://x/y.txt"), "hello");
    CHECK(vfs.ReadText(Uri("mem://x/y.txt")).value_or("") == "hello");

    // Random determinism & range
    Random r(1234);
    for (int i = 0; i < 1000; ++i) { int v = r.Range(-3, 3); CHECK(v >= -3 && v <= 3); }

    // Canvas scaler: 21:9 window shows more width, reference canvas fully visible
    CanvasScaler s(kRef, {2560, 1080});
    CHECK(s.VisibleCanvas().min.x < 0.0f && s.VisibleCanvas().max.x > 1.0f);
    CHECK(s.ToPixels({0.5f, 0.5f}) == Vec2(1280, 540));

    std::printf(g_failures ? "%d core test(s) FAILED\n" : "all core tests passed\n", g_failures);
    return g_failures ? 1 : 0;
}
