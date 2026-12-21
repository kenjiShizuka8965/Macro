# 3. How the engine fits together

Chapter 2 used the pieces. This chapter explains how they connect, so you know where to look when you want to do
something new.

```
            ┌───────────────── your game library ─────────────────┐
            │  components · systems · OnLoad / OnUnload           │
            └──────────────┬──────────────────────────┬───────────┘
                 interfaces (services)           events · components
            ┌──────────────┴──────────────────────────┴───────────┐
 runtime    │ Engine: main loop, fixed timestep, game-library host│
            ├──────┬───────┬────────┬───────┬─────────┬─────┬─────┤
 modules    │platfm│ input │ render │ audio │ physics │ ui  │ ... │   each: interface + backends
            └──────┴───────┴────────┴───────┴─────────┴─────┴─────┘
 core         ECS · events · scheduler · services · files · assets · maths   (no dependencies)
```

## Modules and the one rule

Each subsystem is a **module**: a class implementing `IModule` with `Initialize` and `Shutdown`. The host program
decides which modules exist. The desktop host adds a window, input, audio and rendering. A headless training run
leaves them out.

**The rule:** a module may include only `core/` and its own headers. The build enforces this through include
paths, so if the render module tried to include an audio header, it wouldn't compile. Modules can still work
together in three ways:

1. **Services.** A module provides an interface and others ask for it.
2. **Events.** A module publishes a message and anyone may listen.
3. **Components.** A module reads and writes components in the shared world.

Your game follows the same rule. It sees interfaces and plain structs, never a module's internals.

## Services: "who can draw for me?"

```cpp
// a module, in its Initialize:
ctx.services->Provide<IRenderer2D>(m_renderer.get(), ctx.owner);

// anyone, later:
if (IRenderer2D* r = ctx.services->Get<IRenderer2D>()) { ... }
```

`Get` returns `nullptr` when nobody provides that interface, for example the renderer in a headless run. Checking
for null is what keeps one game working in every host.

Services you'll meet most: `IRenderer2D`, `IRenderer3D`, `IInput`, `IAudioDevice`, `IPhysicsWorld`, `IWindow`,
`IVrSystem`.

## Events: "something happened"

```cpp
struct ScoredEvent { int points; };                      // any plain struct is an event

ctx->events->Subscribe<ScoredEvent>([](const ScoredEvent& e) { /* ... */ }, ctx->owner);
ctx->events->Publish(ScoredEvent{10});                   // handlers run right now, in order
```

The engine and modules publish plenty you can listen to: `KeyEvent`, `WindowResizedEvent`, `SettingChangedEvent`,
`CollisionEnterEvent` from physics, `UiActionEvent` from the UI, and more. You can also publish to modules. The
audio module plays a sound when it sees a `PlaySoundEvent` (chapter 4).

## The world (ECS)

The world stores entities (just ids) and components (plain structs) in packed arrays, so going through thousands
of them is fast. A few components are understood by the engine itself:

| Component | Meaning |
|---|---|
| `Transform` | an entity's position / rotation / scale (`Transform2D local`) |
| `WorldTransform` | written by the engine every frame: the final pose, also between fixed steps for smooth drawing |
| `Parent` | attach an entity to another; its `Transform` becomes relative |
| `Sprite` | the render module draws it at the entity's `WorldTransform` |
| `RigidBody` | the physics module moves the entity's `Transform` with the body |
| `Name` | a short debug name |

So you often don't draw anything yourself: give an entity a `Transform` and a `Sprite` and it appears.

## The frame

Every frame the engine:

1. polls the window and devices (`Input` phase),
2. runs `FixedUpdate` as many times as real time requires (0, 1 or more steps of 1/120 s),
3. runs `Update` and `LateUpdate` once with the frame's `deltaTime`,
4. updates `WorldTransform`s,
5. runs `Render`, then the render module submits everything to the GPU.

`FrameTime` tells your systems where they are: `deltaTime`, `fixedDeltaTime`, `elapsed`, `frame`, and
`interpolation` (0..1 between the last two fixed steps).

## Files: URIs instead of paths

Game code never builds OS paths. It names files by what they are, and the engine maps each name to the right place
on each platform (and to IndexedDB in the browser):

| URI | Where it is |
|---|---|
| `game://textures/car.png` | your game's `assets/` folder |
| `engine://fonts/NotoSans-Regular.ttf` | assets shipped with the engine |
| `save://slot1.sav` | the player's save folder |
| `config://settings.txt` | settings |
| `screenshots://`, `exports://` | folders the player can see (Pictures, Documents) |
| `mem://...` | in-memory files |

```cpp
ctx->files->WriteText(Uri("save://progress.txt"), Format("best={}", round.best));
if (auto text = ctx->files->ReadText(Uri("save://progress.txt"))) { /* parse *text */ }
```

`--portable` keeps all of the player's files in a `user/` folder next to the program, which is handy for
development and USB sticks.

## Assets

```cpp
TextureHandle car = ctx->assets->Load<Texture>("game://textures/car.png");
```

`Load` reads and decodes the file before returning the handle. `LoadAsync` returns the handle at once and loads on
a background thread, using a fallback until the asset is ready (good for big files during play). The same file
loaded twice is the same asset. Modules register **loaders** for their
types (the render module for `Texture` and `Font`, audio for `SoundClip` and `MusicClip`, models for glTF), so
the asset manager itself knows nothing about file formats. Assets reload when their file changes while the game
runs, just like code.

## Settings and localisation

`ctx->settings` (chapter 2) holds every player-facing option with its metadata: label, help, range and category.
Menus, `--list-settings` and `--set` are all built from it. `ctx->localisation` holds translated text, loaded
from `game://locale/<language>/*.ftl` (the Fluent format).

## Determinism

`ctx->random` is seeded (`--seed N`), gameplay runs at a fixed step, and the engine can record a run's input
(`--record`) and replay it exactly (`--replay`), reporting where the replay starts to differ. If gameplay only uses
these, bugs can be replayed and tests give the same result every time.

**Next:** [4. Recipes](04-recipes.md).
