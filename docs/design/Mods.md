# Mods

Mods add or override a game's files and, optionally, run code. The code is WebAssembly, run by the engine's own
runtime, and it only sees the functions the game hands it.

## Pieces

| Piece | Where | What it does |
|---|---|---|
| wasm runtime | `core/mods/Wasm.hpp` | Decodes and validates WebAssembly 2.0 (no SIMD) and compiles it to a register IR, then to machine code (x86-64, AArch64) or runs it in the interpreter. Budgets: fuel, wall-clock deadline, interrupt, memory pages, call depth. Optional canonical NaNs for determinism. |
| host API | `core/mods/ModApi.hpp` | Typed host functions grouped by capability, profiles, and the generated C header. |
| manager | `core/mods/ModManager.hpp` | `mod.json`, versions, dependencies and conflicts, load order, content overlay, running mods under budgets, packing / installing. |
| signing | `net/ModSigning.hpp` | EdDSA (Monocypher) signatures over a mod's files. |
| engine module | `core/mods/ModsModule.hpp` | Scans `game://mods` and `user://mods`, applies the player's saved choices (`user://mods.json`), layers mod files over `game://`, runs mods every frame, provides `IModSystem`. |
| tool | `zig-out/bin/mod_tool` | `keygen`, `sign`, `verify`, `pack`, `install`, `check` (load order and problems of a mods folder). |
| SDK | `sdk/mods/` (installed to `zig-out/mods/`) | `macro_mod.h` and an example mod that `zig build` compiles for wasm32. |

## For a game

```cpp
mods::ModApi api;
mods::AddCoreApi(api); // log, time, frame, random, mod_id
api.Add("set_tint", "cosmetic", "Tints an entity the mod spawned.", {"entity", "rgba"},
        [&](mods::ModContext& c, std::uint32_t entity, std::uint32_t rgba) {
            if (!OwnedBy(entity, c.mod)) { c.Fail("not your entity"); return; } // cosmetic: only its own things
            SetTint(entity, rgba);
        });
mods::ModManagerConfig cfg;
cfg.modFolders = {userModsFolder};
cfg.gameVersion = "1.4.0";
cfg.api = &api;
cfg.profiles = {{"cosmetic", {"cosmetic"}}, {"gameplay", {"cosmetic", "gameplay"}, {"net"}}};
cfg.verifySignature = net::VerifyModSignature; // optional; requireSignatures to refuse unsigned mods
engine.AddModule(std::make_unique<mods::ModsModule>(cfg)); // scans, applies saved choices, layers game://, runs each frame
// a mod menu: services.Get<IModSystem>() to list / enable / reorder; module->Reapply(), module->SaveChoices()
```

Without the engine (tools, tests) the same works by hand: `ModManager mods(cfg); mods.Scan(); mods.Apply();`,
`files.Mount("game", mods.ContentMount(...))`, then `mods.Update(dt)` every frame.

- **Profiles decide what exists.** A function whose capability is outside the mod's profile is never offered as an
  import. A mod that asks for one fails to link at load time and gets a clear problem line: it never runs.
- **Ownership checks are the game's.** Only the game knows which entities a cosmetic mod may touch.
  `ModContext::mod` says which mod is calling; `c.Fail()` stops the call.
- **Budgets come from the profile:** `fuelPerCall` (a deterministic instruction count), `millisecondsPerCall`
  (wall clock, for runaway loops) and `maxMemoryPages`. A mod that traps or overruns is stopped and reported, and
  the game carries on.
- **Web builds** run mods in the browser's own WebAssembly engine (about 6x our interpreter on a countdown loop):
  `CompileOptions::browser`, through macro_web.js's bridge. Fuel still works (the module is rewritten to count its
  own instructions: `InstrumentFuel`); time deadlines, interrupts and memory page caps do not, and deterministic
  profiles stay on our interpreter (browsers do not canonicalise NaNs). Host functions see the mod's memory as
  copies written back when they return.
- **Determinism:** `ModProfile::deterministic` (canonical NaNs). The core API offers only simulation time and a
  per-mod seeded random, so a mod can run inside rollback or replays. `Fingerprint()` goes into multiplayer and
  replay headers.

## For a modder

```c
#include "macro_mod.h"
MACRO_EXPORT("mod_init") void mod_init(void) { macro_log("hi", 2); }
MACRO_EXPORT("mod_update") void mod_update(float dt) { /* ... */ }
```

```sh
zig cc -target wasm32-freestanding -O2 -nostdlib -Wl,--no-entry -I zig-out/mods/include mod.c -o mod.wasm
```

`mod.json`:
```json
{ "id": "my-mod", "version": "1.0.0", "game": "^1.4", "profile": "cosmetic", "entry": "mod.wasm",
  "dependencies": ["tree-lib@^2"], "permissions": ["net"] }
```

A game can publish a header for its own API with `api.CHeader(&profile)`. That header lists only what the
profile allows.

## Not done yet

- **Mod menu UI:** games build their own on `IModSystem` (a ready-made HTML page would help).
- **Spec suite:** names.wast's first module is skipped, because the dev-time assembler rejects it. The 3.0 test suite
  will be added for any proposals we adopt (tail calls, memory64).
