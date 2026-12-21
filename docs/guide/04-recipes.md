# 4. Recipes

Short answers to "how do I...". Each recipe assumes the setup from chapter 2: you're inside `OnLoad` or a system,
with `ctx` at hand.

A game library sees only `core/` by default. To use a module's public types (an audio event, a physics component),
add that module's `include/` folder to your game's include paths in `build.zig` (chapter 6 shows how). You still
link only `macro_core`. The module's code lives in the host.

---

## Show a sprite

Put the image in your game's `assets/textures/`, then:

```cpp
#include "macro/core/Components.hpp"
#include "macro/core/render/RenderComponents.hpp"
#include "macro/core/render/Texture.hpp"

const TextureHandle ship = ctx->assets->Load<Texture>("game://textures/ship.png");

const Entity e = ctx->world->Create();
ctx->world->Add<Transform>(e, Transform{Transform2D{{0, -5}, 0.0f}});   // position (metres), rotation
ctx->world->Add<Sprite>(e, Sprite{.texture = ship, .size = {2, 2}});    // 2 x 2 m
```

That's all: the render module draws every entity that has a `Sprite`, at its `WorldTransform`. To move it, change
`Transform::local.position` in a system. For a flip-book animation, add a `SpriteAnimation` (frames laid out in
a row).

Drawing by hand works too, for things that aren't entities:

```cpp
r->DrawSprite({.texture = textureId, .transform = {{x, y}, angle}, .size = {1, 1}, .layer = 5});
```

## Move the camera

```cpp
Camera2D cam = r->GetCamera();
cam.center = playerPosition;   // follow the player
cam.zoom = 1.5f;               // closer (the visible area is referenceExtent / zoom)
r->SetCamera(cam);
```

Do this in `LateUpdate` so it follows where things ended up this frame.

## Play a sound, play music

```cpp
#include "macro/audio/AudioAssets.hpp"       // needs modules/audio/include
#include "macro/audio/AudioComponents.hpp"

SoundHandle pop = ctx->assets->Load<SoundClip>("game://sounds/pop.wav");
MusicHandle song = ctx->assets->Load<MusicClip>("game://music/theme.ogg");

ctx->events->Publish(PlaySoundEvent{.clip = pop, .volume = 0.8f});
ctx->events->Publish(PlaySoundEvent{.clip = pop, .position = {4, 0}, .positional = true});   // from the right
ctx->events->Publish(PlayMusicEvent{.music = song, .fadeInSeconds = 2.0f});
ctx->events->Publish(StopMusicEvent{.fadeOutSeconds = 1.0f});
```

Sending events means your game never holds the audio device, and a headless run (no audio module) just ignores
them. Volumes per bus (`audio.master`, `audio.music`, `audio.sfx`, ...) are settings players can change.

## React to a key or a click directly

Prefer actions (chapter 2). For quick experiments, `IInput` also answers raw questions:

```cpp
const IInput& in = *ctx->services->Get<IInput>();
if (in.WasKeyPressed(Key::F5)) { /* quick save */ }
if (in.WasMousePressed(MouseButton::Left)) { const Vec2 where = in.MousePosition(); /* window pixels */ }
const GamepadState& pad = in.Gamepad(0);
```

## Shortcuts: key combinations

```cpp
using B = InputBinding;
input->DefineAction({.name = "Save", .type = ActionType::Button,
                     .bindings = {B::FromCombo(KeyMod::Command, Key::S)}});    // Cmd+S on macOS, Ctrl+S elsewhere
input->DefineAction({.name = "Redo", .type = ActionType::Button,
                     .bindings = {B::FromCombo(KeyMod::Command | KeyMod::Shift, Key::Z)}});
```

A plain `S` binding elsewhere waits while Ctrl+S is held, so saving doesn't also move you backwards. Holding a
modifier on its own never blocks other keys, so "hold Ctrl to crouch, W to walk" still works. When players rebind
an action, holding a modifier while pressing a key records the combo.

## Rumble, motion and HD haptics

```cpp
IInput& in = *ctx->services->Get<IInput>();
in.Rumble(0, 0.8f, 0.3f, 0.25f);          // pad 0: heavy motor 80 %, light motor 30 %, for a quarter second

const GamepadState& pad = in.Gamepad(0);
if (pad.hasMotion) {
    aim += Vec2{-pad.gyro.y, pad.gyro.x} * dt;   // gyro aiming: radians per second
}
```

Newer controllers (the DualSense) move voice-coil actuators with an **audio signal**, which can do textures,
clicks and impacts that motors can't. The audio module gives you that as `IControllerHaptics`:

```cpp
#include "macro/core/audio/IControllerHaptics.hpp"

if (auto* haptics = ctx->services->Get<IControllerHaptics>(); haptics && !haptics->Devices().empty()) {
    haptics->Start(0, [phase = 0.0f](std::span<float> lr, int rate) mutable {   // runs on the audio thread
        for (std::size_t i = 0; i < lr.size(); i += 2) {
            lr[i] = lr[i + 1] = 0.8f * std::sin(phase);                            // left, right actuator
            phase += 6.2831853f * 160.0f / float(rate);                            // a 160 Hz buzz
        }
    }, 48000);
}
```

Platform support is in [Features.md](../Features.md#input). HD haptics needs the controller plugged in by USB for now.

## Generated audio: synths and procedural sound

Two ways, both through `IAudioDevice` (needs `modules/audio/include`):

```cpp
// Pulled: the audio thread calls your function for every block (lowest latency).
device->PlayCallback([phase = 0.0f](std::span<float> out, int rate) mutable {
    for (float& s : out) { s = 0.3f * std::sin(phase); phase += 6.2831853f * 220.0f / float(rate); }
}, /*channels*/ 1, /*sampleRate*/ 48000, PlayParams{});

// Pushed: you write into a ring buffer whenever you like; the device drains it (silence if it runs dry).
auto ring = std::make_shared<AudioRingBuffer>(48000);
device->PlayStream(ring, 1, 48000, PlayParams{});
ring->Write(samples);   // e.g. every frame
```

The callback runs on the audio thread, so no locks, no allocation and no file access inside it. Keep its state in
the lambda, or in atomics the game writes. Both kinds are normal voices: volume, pan, buses and spatial audio
apply.

## Save and load progress

```cpp
#include "macro/core/FileSystem.hpp"
#include "macro/core/Json.hpp"

ctx->files->WriteText(Uri("save://progress.txt"), Format("best={}\n", round.best));

if (const auto text = ctx->files->ReadText(Uri("save://progress.txt"))) {
    // parse *text; for anything bigger, use macro/core/Json.hpp
}
```

`save://` is the right per-user folder on every platform, and IndexedDB in the browser. Your game never needs to
know which.

## Bodies that fall and bounce (2D physics)

```cpp
#include "macro/physics/IPhysicsWorld.hpp"       // needs modules/physics/include
#include "macro/physics/PhysicsComponents.hpp"

IPhysicsWorld& physics = *ctx->services->Get<IPhysicsWorld>();
const Entity e = ctx->world->Create();
ctx->world->Add<Transform>(e, Transform{Transform2D{{0, 5}, 0.0f}});

BodyDesc body;
body.position = {0, 5};
body.entity = e;                                  // contacts and ray hits report this entity
const BodyId id = physics.CreateBody(body);

ShapeDesc shape;
shape.kind = ShapeKind::Circle;
shape.radius = 0.5f;
shape.restitution = 0.6f;                         // bouncy
physics.AddShape(id, shape);

ctx->world->Add<RigidBody>(e, RigidBody{id, BodyType::Dynamic});
```

The physics module steps the world in `FixedUpdate` and writes each body's pose into its entity's `Transform`. Add
a `Sprite` and you see it fall. Listen for `CollisionEnterEvent` or `TriggerEnterEvent` to react to contacts.
Destroying the entity releases its body.

## Something happened → tell everyone (your own events)

```cpp
struct CoinCollected { Entity coin; int value; };

ctx->events->Subscribe<CoinCollected>([ctx](const CoinCollected& e) {
    ctx->log->Info("Game", "+{}", e.value);
}, ctx->owner);

ctx->events->Publish(CoinCollected{coin, 10});
```

## A setting with a list of choices

```cpp
ctx->settings->Define({.key = "game.difficulty", .label = "Difficulty", .category = "Game",
                       .help = "How fast enemies react", .kind = SettingKind::Choice,
                       .defaultValue = 1, .choices = {"Easy", "Normal", "Hard"}});

const int difficulty = static_cast<int>(ctx->settings->Get("game.difficulty"));   // 0, 1, 2
ctx->events->Subscribe<SettingChangedEvent>([](const SettingChangedEvent& e) {
    if (e.key == "game.difficulty") { /* react while the game runs */ }
}, ctx->owner);
```

Players type `--set game.difficulty=Hard`. Choices are saved by name, so reordering them later doesn't scramble
anyone's saved settings.

## Menus and HUDs in HTML / CSS

The UI module draws screens written in a subset of HTML and CSS, with keyboard, mouse and gamepad focus built in.
In a program that composes the engine itself (like `apps/ui_demo`):

```cpp
#include "macro/ui/UiModule.hpp"

auto* screens = ctx.services->Get<ui::UiScreens>();
screens->LoadFile("title", Uri("game://ui/title.html"));

ctx.events->Subscribe<ui::UiActionEvent>([](const ui::UiActionEvent& e) {
    if (e.action == "start") { /* begin */ }
});
```

```html
<!-- game://ui/title.html -->
<style> button { width: 320px; height: 64px; font-size: 28px; } </style>
<h1>My Game</h1>
<button action="start">Play</button>
<button setting="audio.music">Music</button>   <!-- shows and steps a setting -->
```

`ui::PauseMenu` gives you the whole Esc menu (Resume / Settings / Controls / Quit) in one call. Run
`zig-out/bin/ui_demo` to try the widgets, and see `tests/ui/` for many example pages.

## 3D models

The models module loads glTF / glb (PBR materials, skinning, morph targets, animations, VRM avatars), and
`IRenderer3D` draws them with shadows, fog and optional ray-traced reflections. The two best references are the apps
that use it:

- `apps/model_viewer/main.cpp`: load a model, orbit a camera, play animations, set blendshapes.
- `apps/lab3d/main.cpp`: a 3D physics scene (Box3D), a lit gallery with cloth, a character controller.

```
zig-out/bin/model_viewer path/to/model.glb --animation 0
zig-out/bin/lab3d --scene gallery
```

## Run without a window (servers, training, tests)

```
macro_host --game my_game --headless --frames 6000 --seed 1
```

No window, renderer, audio or input module is created, so remember to check those services for null. For
reinforcement learning, `apps/sim` exposes a small C API (`macro_sim.h`) that steps a headless game from Python.

**Next:** [5. The command line](05-command-line.md).
