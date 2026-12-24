# Mods (plan 15b) and the editor / UI toolkit (plan 16): choices to make

Written 24 Dec for the user's decision before any code (15b was flagged "discuss first"). Each section ends with a
recommendation; reply with yes / no / changes per item.

## 15b. WASM runner for mods and scripts

What it is: mods ship `.wasm` modules (written in C, C++, Rust, Zig, AssemblyScript...). The engine loads them in a
sandbox: a mod can only call the host functions we hand it (spawn entities, read input, draw, play sounds, net
messages) and only touch its own linear memory - a malicious mod cannot read files, open sockets or crash the game.

### A. How to run the wasm

| Option | Speed (vs native) | Start-up | Size / work | Platforms |
|---|---|---|---|---|
| 1. Interpreter (our own, or wasm3 - MIT, ~100 KB) | 5-15x slower | instant | small; wasm3 is done | all, incl. iOS / consoles (no JIT allowed there) |
| 2. AoT: translate wasm to C at install time and compile with the bundled zig cc (wasm2c from WABT, Apache-2) | 1.1-1.5x | a compile per mod on install (seconds) | medium; needs a C compiler on the player's machine (zig cc is ~45 MB) | desktop |
| 3. JIT: our own x86-64 / ARM64 code generator (single-pass, like Wasmtime's Winch) | 1.5-3x | fast | large (months to do well) | desktop / Android; not iOS / consoles |
| 4. Embed Wasmtime / WAMR | 1.1-2x | fast | large dependency (Wasmtime: Rust; WAMR: C, Apache-2, has interp + AoT + JIT) | most |

Recommendation: **WAMR-style tiers with our own code, starting small**: (1) interpreter first (needed anyway for
consoles / iOS / web-in-wasm), then (2) AoT through wasm2c + zig cc for desktop at mod install (fast, simple, the
compiler is already our toolchain). A JIT (3) only if profiling shows mods need it without an install step.
On the web build the browser runs the mod's wasm natively (WebAssembly.instantiate): no runner needed there.

### B. Host API

- A versioned C ABI (`macro_mod_v1_*` imports), generated bindings for C / Rust / Zig, capability flags in the mod's
  manifest (net, files in its own folder, UI, physics) that the player approves on install.
- Determinism mode for rollback netplay (no clocks, seeded random only, fixed float behaviour) - optional per mod.
- Budgets: fuel / instruction counting in the interpreter, a time budget per frame for AoT code (checked at calls).

Recommendation: C ABI + manifest capabilities + deterministic mode from the start (rollback already exists).

### C. Mod manager

- Install from a folder / zip / the P2P blob transfer (already has progress, hash, resume) with a signed manifest
  (Ed25519 identity keys from PeerTransport), load order with dependencies and conflicts, enable / disable per save,
  "this server needs mods X, Y" on join with one-click download from the host.
- UI: on the HTML/CSS UI module (it exists) - list, details, load-order drag.

Recommendation: yes as listed; Steam Workshop / mod.io adapters later behind the same interface.

## 16. Retained UI toolkit + HTML/CSS fold-in + text renderer + editor

What exists: the UI module is already a retained HTML / CSS document (flexbox, grid, focus, text fields, media,
controls screen) and imui now covers immediate-mode tools. So "retained toolkit" can mean *making the HTML/CSS module
the toolkit* rather than a third system.

Questions:
1. Toolkit = the existing HTML/CSS module + a C++ widget API on top of it (build nodes from code, bind values,
   no HTML files needed), so games and the editor share one system? **Recommended.**
2. Full text renderer: shaping (HarfBuzz, MIT, ~1 MB, or our own for Latin + kerning first), bidi + line breaking
   (UAX #9 / #14), MSDF glyphs (sharp corners at any size), font fallback chains (CJK / emoji), subpixel positioning.
   Order recommended: kerning + MSDF -> line breaking -> HarfBuzz for complex scripts -> bidi.
3. Editor: imui (fast to build, already here) or the HTML/CSS toolkit (nicer, themable, same as game UI)?
   **Recommended: imui for the first editor** (scene tree, inspector by reflection, asset browser, play / pause /
   step, gizmos), moving panels to the toolkit later if needed. It needs: a reflection / property system for
   components (we have none yet), undo / redo, scene save / load format (JSON, existing parser), multi-window (plan 8
   leftover: docking panels into separate OS windows).
4. Scope for the coursework window (to 4 Jan): none of 15b / 16 is needed for Turbo Racers; recommended to start
   them after 4 Jan, keeping 1-3 Jan for the game and notes as planned.
