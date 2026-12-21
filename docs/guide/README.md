# Learning MacroEngine

Welcome! This guide takes you from "I just cloned the repository" to "I'm making my own game", one small step at a
time. Every code sample comes from real, compiled code: most of them from **Stars**, a complete little game in
[`examples/stars/stars.cpp`](../../examples/stars/stars.cpp) that's about 130 lines long.

| Chapter | You'll learn |
|---|---|
| [1. Getting started](01-getting-started.md) | Build the engine, run the example game and the test apps, find your way around the command line |
| [2. Your first game](02-your-first-game.md) | Stars, line by line: the entry point, entities, systems, input, drawing, settings, hot reload |
| [3. How the engine fits together](03-core-concepts.md) | Modules and services, events, the ECS, the frame and its phases, files and assets |
| [4. Recipes](04-recipes.md) | Short answers to "how do I...": sprites, sound, UI screens, saving, physics, 3D models |
| [5. The command line](05-command-line.md) | Every program's options, settings, scripted tests, profiling, replays |
| [6. Your own game repository](06-own-repository.md) | A game in its own repository, the engine as a package, shipping it |

## The big idea, in one paragraph

MacroEngine is a set of **modules** (window, input, rendering, audio, physics, UI, VR, ...) that each hide their
implementation behind an **interface**. Your game is a small **library** that the engine loads. It never talks to
OpenGL, Vulkan or the sound card. It asks the engine for an `IRenderer2D` or an `IInput` and uses that. That's
why the same game runs in a window, in a browser, headless on a server for training AIs, or in a terminal.

```cpp
// Your game asks for what it needs...
if (IRenderer2D* r = ctx.services->Get<IRenderer2D>()) {
    r->DrawCircle({0, 0}, 1.0f, Color::Yellow());   // ...and works with whatever backend is underneath.
}
```

## How to read this guide

- **Just want to see something move?** Do chapter 1, then run `zig build stars`. Open `examples/stars/stars.cpp`
  while it runs and change a colour. It reloads by itself.
- **Starting a real project?** Read chapters 1–3 in order, then keep chapter 4 open as a cookbook.
- **Stuck?** Run any program with `--help`. Every option is explained there, with examples. `-v` turns on more
  log detail.

A few conventions used throughout:

- Positions in the **world** are in **metres**. The default 2D camera shows 32 × 18 m with (0, 0) in the middle.
- **Canvas** positions (HUD, text) go from 0 to 1 across the window, with (0, 0) at the bottom left.
- Files are addressed with URIs: `game://textures/car.png`, `save://slot1.sav`, `config://settings.txt`.
- C++20, compiled with Zig's clang, and kept MSVC-friendly.
