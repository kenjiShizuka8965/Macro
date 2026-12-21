# 2. Your first game

This chapter reads [`examples/stars/stars.cpp`](../../examples/stars/stars.cpp) from top to bottom. Have it open
next to this page. Run it with `zig build stars` and keep it running: every change you make reloads live.

## A game is a library

Your game isn't a program with a `main()`. It's a **shared library** (`stars.dll` / `libstars.so`) that the
engine host loads. That's what makes hot reload possible, and it's why the same game runs in the desktop host,
the browser host and the headless training host without changes.

The library tells the engine about itself through one exported function. The macro writes it for you:

```cpp
const GameModuleApi kApi{.name = "Stars", .onLoad = &OnLoad, .onUnload = &OnUnload};

MACRO_GAME_ENTRY(kApi)
```

- `onLoad` runs when the library is loaded, and again after every hot reload (`isReload == true`).
- `onUnload` runs before the library goes away. Release anything that *isn't* in the world here.
- There's an optional `onReset(ctx, seed)` for starting a new episode, used by reinforcement-learning tools.

## The context: everything the engine gives you

`OnLoad` receives an `EngineContext*`. It's a bag of pointers to the engine's shared pieces:

```cpp
bool OnLoad(EngineContext* ctx, bool isReload) {
    ctx->world;      // the ECS: entities and their components
    ctx->scheduler;  // where your systems (per-frame functions) go
    ctx->services;   // interfaces the modules provide: IRenderer2D, IInput, IAudioDevice, ...
    ctx->events;     // publish / subscribe messages
    ctx->assets;     // textures, sounds, fonts, models, loaded by URI
    ctx->files;      // the virtual file system (game://, save://, config://)
    ctx->settings;   // player-facing settings
    ctx->log;        // logging
    ctx->random;     // a seeded random generator (replays and tests stay reproducible)
    ...
}
```

## Data: components and resources

Game state lives in the **world** as plain structs. A **component** belongs to one entity:

```cpp
struct Star {
    Vec2 position;
    float speed = 3.0f; // metres per second, downwards
};
```

Components must be plain data: trivially copyable, no `std::string` or `std::vector` inside. The compiler checks
this for you. That rule is what lets the world survive a hot reload and lets replays and networking copy
components around.

A **resource** is a component that exists once per world. It's handy for game-wide state such as the score:

```cpp
struct Round {
    float paddleX = 0.0f;
    int score = 0, best = 0, missed = 0;
    float spawnTimer = 0.0f;
};

ctx->world->SetResource<Round>();               // create it (in OnLoad)
Round& round = *world.GetResource<Round>();     // use it (anywhere)
```

Creating, querying and destroying entities:

```cpp
const Entity e = world.Create();
world.Add<Star>(e, {{x, 9.5f}, speed});

world.Each<Star>([&](Entity e, Star& s) {       // every entity that has a Star
    s.position.y -= s.speed * dt;
});

world.Destroy(e);                               // (not inside Each: collect first, destroy after)
```

`Each<A, B>` visits entities that have *both* components, so you can have many component types and query any
combination of them.

## Behaviour: systems

A **system** is a function the scheduler calls at a certain point of every frame. Stars has two:

```cpp
EngineContext c = *ctx;
ctx->scheduler->Add("Stars.Gameplay", Phase::FixedUpdate,
                    [c](World& w, const FrameTime& t) mutable { Gameplay(c, w, t.fixedDeltaTime); }, ctx->owner);
ctx->scheduler->Add("Stars.Draw", Phase::Render,
                    [c](World& w, const FrameTime&) mutable { Draw(c, w); }, ctx->owner);
```

The **phase** decides when a system runs:

| Phase | Runs | Use it for |
|---|---|---|
| `Input` | once per frame, first | reading devices (the input module lives here) |
| `FixedUpdate` | at a fixed rate (120 Hz by default), 0 to several times per frame | gameplay, physics: same result on every machine |
| `Update` | once per frame, variable `deltaTime` | cameras, animation, things that should be smooth |
| `LateUpdate` | after `Update` | following things that moved this frame |
| `Render` | last | drawing |

Passing `ctx->owner` matters: when your library unloads, the engine removes every system, event handler and
service you registered under that owner. You don't have to clean them up yourself.

> **Why FixedUpdate for gameplay?** The game behaves the same at 30 fps and at 240 fps, recorded replays play
> back exactly, and scripted tests (chapter 5) give the same answer every run.

## Input: actions, not keys

Rather than asking "is D pressed?", Stars defines a **Move** action once, and every device feeds it:

```cpp
using B = InputBinding;
input->DefineAction({.name = "Move", .type = ActionType::Axis,
                     .bindings = {B::FromKeyAxis(Key::A, Key::D),
                                  B::FromKeyAxis(Key::Left, Key::Right),
                                  B::FromGamepadAxis(GamepadAxis::LeftX)}});
```

Then the gameplay code reads one number between -1 and 1:

```cpp
using namespace macro::literals;   // for "Move"_id: the name is hashed at compile time
round.paddleX += input->Action("Move"_id).value * speed * dt;
```

Players can rebind actions in a controls screen, and the game code never changes. A `Button` action has
`.down`, `.pressed` (this frame) and `.released` instead of a value.

## Drawing

`IRenderer2D` is the 2D drawing interface. Ask for it, and check for null, because a headless run has no renderer:

```cpp
IRenderer2D* r = ctx.services->Get<IRenderer2D>();
if (!r) { return; }

// World space: metres through the camera (32 x 18 m visible by default, the origin in the middle).
r->DrawRect({round.paddleX, kPaddleY}, {kPaddleWidth, 0.4f}, 0.0f, Color::FromHex(0x4FC3F7FF));
world.Each<Star>([&](Entity, Star& s) { r->DrawCircle(s.position, 0.3f, Color::Yellow()); });

// Canvas space: 0..1 across the window, (0, 0) at the bottom left. Good for HUDs.
r->DrawText(Format("Score {}   Best {}", round.score, round.best), {0.03f, 0.93f}, 0.04f, Color::White());
```

The renderer collects draws and submits them in batches at the end of the frame. Calling `DrawCircle` a thousand
times is fine. There are also `DrawSprite`, `DrawLine`, `DrawPolygon`, `DrawRoundedRect`, `DrawMesh` and text in
font assets. Chapter 4 shows sprites.

`Format` works like `std::format`: `Format("{} of {}", a, b)`.

## A setting the player can change

```cpp
ctx->settings->Define({.key = "stars.paddleSpeed", .label = "Paddle speed", .category = "Game",
                       .help = "How fast the paddle moves", .kind = SettingKind::Number,
                       .defaultValue = 14, .min = 4, .max = 30, .step = 1, .unit = "m/s"});

const float speed = static_cast<float>(ctx.settings->Get("stars.paddleSpeed"));
```

Once it's defined, the setting appears in `--list-settings`, can be changed with `--set stars.paddleSpeed=25`,
gets saved with the player's other settings, and shows up in settings screens built by the UI module. Settings can
be `Toggle`, `Number` or `Choice`.

## Hot reload, and what survives it

When you rebuild while the game runs:

1. The engine calls your `OnUnload(ctx, true)` and removes your systems and handlers.
2. It swaps the library file.
3. It calls the new `OnLoad(ctx, true)`.

**The world is kept**: entities, components and resources stay as they were. That's why `OnLoad` only creates the
round the first time:

```cpp
if (!isReload) { ctx->world->SetResource<Round>(); }
```

Changing a component's *layout* (adding a field to `Star`) while the game runs needs a restart. Changing code
doesn't.

## Logging

```cpp
ctx->log->Info("Stars", "round over: {} caught (best {})", round.score, round.best);
ctx->log->Warn("Stars", "no gamepad");
ctx->log->Error("Stars", "could not load {}", path);
```

Log lines go to the console and to `logs://`. Scripted tests wait for them too, which is how
`tests/tas/example_stars.tas` knows a round ended.

## Try it yourself

All of these are small changes to `stars.cpp`:

1. **Bigger paddle as you score:** make `kPaddleWidth` a field of `Round` and grow it every 10 points.
2. **A jump button:** define a `Button` action on Space and make the paddle hop when `.pressed`.
3. **Bad stars:** add a `bool bad` to `Star`, draw those red, and end the round when one is caught.
4. **Pause:** a `Toggle` setting `stars.paused` that makes `Gameplay` return early.

**Next:** [3. How the engine fits together](03-core-concepts.md).
