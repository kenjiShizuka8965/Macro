// Stars: the smallest complete MacroEngine game, and the code docs/guide/ walks through.
//
// Catch the falling stars with the paddle (A / D, the arrow keys or a gamepad's left stick); miss three and the
// round starts again. It shows the pieces nearly every game uses:
//   - the game-library entry point (MACRO_GAME_ENTRY) and its OnLoad / OnUnload
//   - entities and components (ECS), a world resource for game-wide state
//   - systems in the scheduler's phases (FixedUpdate for gameplay, Render for drawing)
//   - input actions (one "Move" axis for keys and gamepads, rebindable)
//   - the 2D renderer through IRenderer2D, a game setting, logging
//
// Run it:  zig build stars        (or: zig-out/bin/macro_host --game stars)
// Edit this file while it runs and `zig build` again: the engine hot-reloads the library, the stars stay put.
#include "macro/core/Ecs.hpp"
#include "macro/core/Format.hpp"
#include "macro/core/GameModule.hpp"
#include "macro/core/Log.hpp"
#include "macro/core/Module.hpp"
#include "macro/core/Random.hpp"
#include "macro/core/Scheduler.hpp"
#include "macro/core/Services.hpp"
#include "macro/core/Settings.hpp"
#include "macro/core/input/IInput.hpp"
#include "macro/core/render/IRenderer2D.hpp"

using namespace macro;
using namespace macro::literals; // "Move"_id: a name hashed at compile time

namespace {

// ---- Components: plain data (trivially copyable), attached to entities.
struct Star {
    Vec2 position;
    float speed = 3.0f; // metres per second, downwards
};

// ---- A resource: one per world, for state that belongs to the whole game.
struct Round {
    float paddleX = 0.0f;
    int score = 0, best = 0, missed = 0;
    float spawnTimer = 0.0f;
};

constexpr float kPaddleY = -7.5f, kPaddleWidth = 3.0f, kFloor = -9.5f;

// ---- Systems: functions the scheduler calls every frame (Update, Render) or every fixed step (FixedUpdate).
void Gameplay(EngineContext& ctx, World& world, float dt) {
    Round& round = *world.GetResource<Round>();
    // Input: the "Move" action is -1..1 whatever device drives it (see DefineActions).
    if (const IInput* input = ctx.services->Get<IInput>()) {
        const float speed = static_cast<float>(ctx.settings->Get("stars.paddleSpeed"));
        round.paddleX = std::clamp(round.paddleX + input->Action("Move"_id).value * speed * dt, -14.0f, 14.0f);
    }
    // Spawn a star now and then, faster as the score grows.
    round.spawnTimer -= dt;
    if (round.spawnTimer <= 0.0f) {
        round.spawnTimer = std::max(0.25f, 1.0f - static_cast<float>(round.score) * 0.02f);
        const Entity e = world.Create();
        world.Add<Star>(e, {{ctx.random->Range(-14.0f, 14.0f), 9.5f}, ctx.random->Range(3.0f, 6.0f)});
    }
    // Move the stars; catch or miss them. (Destroying while iterating is not allowed: collect first.)
    std::vector<Entity> gone;
    world.Each<Star>([&](Entity e, Star& s) {
        s.position.y -= s.speed * dt;
        const bool caught = std::abs(s.position.y - kPaddleY) < 0.4f && std::abs(s.position.x - round.paddleX) < kPaddleWidth * 0.5f;
        if (caught) { ++round.score, gone.push_back(e); }
        else if (s.position.y < kFloor) { ++round.missed, gone.push_back(e); }
    });
    for (Entity e : gone) { world.Destroy(e); }
    if (round.missed >= 3) {
        round.best = std::max(round.best, round.score);
        ctx.log->Info("Stars", "round over: {} caught (best {})", round.score, round.best);
        round.score = 0, round.missed = 0;
    }
}

void Draw(EngineContext& ctx, World& world) {
    IRenderer2D* r = ctx.services->Get<IRenderer2D>();
    if (!r) { return; } // headless: nothing to draw
    const Round& round = *world.GetResource<Round>();
    // World space: metres through the camera (by default 32 x 18 m visible, the origin in the middle).
    r->DrawRect({round.paddleX, kPaddleY}, {kPaddleWidth, 0.4f}, 0.0f, Color::FromHex(0x4FC3F7FF));
    world.Each<Star>([&](Entity, Star& s) { r->DrawCircle(s.position, 0.3f, Color::Yellow()); });
    // Canvas space: 0..1 across the window, (0, 0) at the bottom left. Text uses the built-in font.
    r->DrawText(Format("Score {}   Best {}   Missed {}/3", round.score, round.best, round.missed), {0.03f, 0.93f}, 0.04f, Color::White());
}

void DefineActions(EngineContext& ctx) {
    IInput* input = ctx.services->Get<IInput>();
    if (!input) { return; }
    using B = InputBinding;
    input->DefineAction({.name = "Move", .type = ActionType::Axis,
                         .bindings = {B::FromKeyAxis(Key::A, Key::D), B::FromKeyAxis(Key::Left, Key::Right), B::FromGamepadAxis(GamepadAxis::LeftX)}});
}

// ---- The game library's entry points.
bool OnLoad(EngineContext* ctx, bool isReload) {
    // A game setting: shows up in --list-settings and the settings menu, --set stars.paddleSpeed=20 changes it.
    ctx->settings->Define({.key = "stars.paddleSpeed", .label = "Paddle speed", .category = "Game", .help = "How fast the paddle moves",
                           .kind = SettingKind::Number, .defaultValue = 14, .min = 4, .max = 30, .step = 1, .unit = "m/s"});
    DefineActions(*ctx);
    if (!isReload) { ctx->world->SetResource<Round>(); } // a hot reload keeps the world (and the round) as it was
    // Systems registered with ctx->owner are removed by the engine when the library unloads.
    EngineContext c = *ctx;
    ctx->scheduler->Add("Stars.Gameplay", Phase::FixedUpdate, [c](World& w, const FrameTime& t) mutable { Gameplay(c, w, t.fixedDeltaTime); }, ctx->owner);
    ctx->scheduler->Add("Stars.Draw", Phase::Render, [c](World& w, const FrameTime&) mutable { Draw(c, w); }, ctx->owner);
    ctx->log->Info("Stars", "ready{}", isReload ? " (reloaded)" : "");
    return true;
}

void OnUnload(EngineContext*, bool) {} // nothing outside the world to release

const GameModuleApi kApi{.name = "Stars", .onLoad = &OnLoad, .onUnload = &OnUnload};

} // namespace

MACRO_GAME_ENTRY(kApi)
