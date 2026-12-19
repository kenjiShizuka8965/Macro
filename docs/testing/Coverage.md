# Feature coverage (docs/Features.md -> tests)

Every finished feature in docs/Features.md and where an automated test checks it. Kind of test:
**unit** = tests/core_tests.cpp / module_tests / gfx_tests, **TAS** = a scripted run of the real app
(tests/tas, `zig build tas`), **usage** = a tools/ci/ci_runner.py usage scenario, **web** = headless-Chrome
page (tools/web/run_gfx_web_tests.py). No screenshot or golden-image checks here (decided after a manual
review, see TO_TEST.md).

| Feature (Features.md) | Test(s) | How it checks | Platforms |
| --- | --- | --- | --- |
| C++20 / zig builds, VS generator, wasm build | the build itself (`zig build`, web step) | compile + the wasm step's exit code | all |
| Composition root, modules, services, events, ECS, scheduler | unit: core_tests (schedulers, EventQueue, ECS handles, services) | phases run in order, events delivered twice then gone, stale entity handles rejected | all |
| Tweens / easing / keyframe curves | unit: core_tests (Tween block) | every Ease starts at 0 and ends at 1, sampled values, Done() | all |
| Background frame-rate cap | TAS: none (needs a real unfocused window) | - | - |
| Job system + thread budgets | unit: core_tests (job system block, ThreadBudgets) | ParallelFor hits every index on 0/1/3/7 threads; budgets cap threads; saved counts load | all |
| Virtual file system (schemes, mounts, portable, web mirror) | unit: core_tests `TestFileSystemStorage` (new) | scheme isolation, `..` refused, Unicode / spaces / 255-char / case-sensitive names, overwrite, zero-byte, 50 MB, remove, List, read-only refuses, OverlayMount order, PickedFileMount, remove-while-open, concurrent writes (12 jobs) | native; web part below |
| Web storage mirror (IndexedDB + localStorage fallback) | web: `run_gfx_web_tests.py --fs` (new; `--fs-noidb`) | a save:// binary + Unicode file survive a page reload, a removed file stays gone; `?noidb=1` forces the localStorage path | web (headless Chrome) |
| Native file dialogs | TAS: none (dialogs need a person; picked:// covered by unit) | - | - |
| Command line + did-you-mean | unit/module: CommandLine tests (module_tests); `--help` output | option parsing, bad-option hint | all |
| Frame profiler, recordings, viewer | unit: core_tests (Profiler block) | samples recorded, budgets parsed | all (overlay needs a person) |
| Platform windows (Win32 / X11 / Wayland / Cocoa), `--size` | TAS: every script runs a real window under xvfb | window opens, canvas clicks land at canvas px | linux (xvfb); win/mac on CI |
| Terminal output (kitty / text / ASCII) | usage: ci_runner scenarios (`--terminal`) | app runs, renders text frames, exits 0 | linux |
| Input actions + bindings + rebinding (capture, conflicts, reset) | TAS: ui_bind_rebind.tas (new) | capture binds a key (`bound 'Demo.Jump' slot 0 = Key:K`), self-conflict refused, per-action reset, saved to config://input.txt on exit | linux (xvfb) |
| 2D renderer (sprites, shapes, text, batching) | unit: gfx_tests (software + GPU frames compared); TAS: gallery scripts screenshot | identical pixels from two backends' 2D paths | all |
| Fonts (SDF) + debug font | unit: gfx_tests (atlas bake); TAS: ui scripts' text fields | glyphs render, text edits logged | all |
| gfx frame graph (compile, fusion, aliasing, plan cache) | unit: gfx_tests | fused/merged kernels produce the same pixels; plan reuse | all |
| Vulkan / Metal / WebGPU / software backends | unit: gfx_tests runs software vs GPU; web: gfx_web_tests (WebGPU vs software) | same frames, per-pixel compare | vulkan/metal/webgpu on their CI machines; software everywhere |
| F12 screenshots | TAS: gallery scripts (`screenshot` lines save PNGs) | the file lands in screenshots:// (CI inspects, no golden compare) | all |
| CRT simulation | unit: gfx_tests (CRT pass vs reference) | per-pixel error bounded | all |
| UI module (HTML/CSS subsets, focus, actions) | unit: module_tests (Document, Draw, Markup); TAS: ui_focus / ui_mouse / ui_clipboard / ui_nav_focus (new) | focus order via the focus log, actions fire, clipboard round-trip | linux (xvfb) |
| UI text editing (TextEdit) | unit: core_tests TextEdit block; TAS: ui_text_home_end / _select / _words / _maxlength / _undo / _dblclick / _escape_tab / _textarea (new) | caret + field logs assert Home/End, Shift-selection, typing over it, Backspace/Delete at both ends, word jumps, maxlength, undo/redo grouping, double-click word select, Escape blur + Tab order, multiline Enter/Up/Down + Ctrl+Enter | linux (xvfb) |
| UI scrolling (wheel) | TAS: ui_nav_scroll.tas (new) | the new `scroll` TAS command notches the wheel; `[UI] scrolled by ...` logs the scroll the list made | linux (xvfb) |
| Engine settings (metadata, saved config://settings.txt) | TAS: ui_settings.tas, ui_settings_kinds.tas (new) | choice / toggle / number rows step and log `[UI] setting ...`; closing logs the save | linux (xvfb) |
| Pause menu | TAS: ui_pause_lab3d.tas (new) | `[Pause] open / resume / quit` logs through open, Resume and Quit (quit ends the run) | linux (xvfb) |
| Audio (miniaudio: sounds, music, volumes) | unit: module_tests (mixer/DSP); TAS: none (needs an audio device; xvfb has none) | mixing math, not playback | all (playback manual) |
| Box2D physics (bodies, events, determinism) | unit: module_tests (physics blocks) | collision / trigger enter-exit events, replayed steps match | all |
| Model loading (glTF incl. Draco / meshopt) | unit: core_tests (Gltf, GltfExtensions, GltfMeshopt, GltfDraco); TAS: model_viewer.tas, model_viewer_folder.tas (new) | parse + material/morph extensions; the viewer loads and steps a folder of generated models (PageDown / PageUp / Home logged) | all |
| VR (headset, controllers, foveation, gaze) | unit: core_tests (VR station meshes, ControllerAnimator); TAS: gallery_vr.tas, vr_sim_menu.tas (new) | the simulator runs the menu (rows change, logged), the gaze test runs its 56 s and logs scores, the aim-ray row toggles; headset hardware on CI | linux (xvfb, sim) |
| Game (Turbo Racers) | usage: ci_runner.py usage scenarios | frame counts + log checks per mode/menu | linux |

## Untestable here, and why

- **Background frame-rate cap** (`display.backgroundFps`): needs a real unfocused OS window; xvfb has one
  window and no focus events. Manual check.
- **Native file dialogs**: they block on a person. `PickedFileMount` (what a dialog feeds) is unit-tested.
- **Audio playback**: xvfb has no sound device; the DSP/mixing maths are unit-tested instead.
- **Headset VR (OpenXR, PSVR2 / SteamVR / Quest)**: needs the hardware; the desktop simulator covers the
  render path, the menu and the gaze test, and CI runs the same scripts against a headset.
- **Screenshot / golden-image comparison of whole apps**: deliberately out of scope here per the brief
  (gallery scripts capture; humans decide the references).
- **Windows / macOS behaviour of the VFS remove-while-open** (DirectoryMount): the test asserts POSIX only
  and tolerates Windows' refusal (that refusal is the known exit-9 bug class; the tests use error_code
  everywhere so nothing aborts).

## Bugs the new tests found (fixed 19 Dec)

1. **OverlayMount wrote into a read-only top layer and failed**: `DirectoryMount` didn't override
   `IMount::Writable()`. It does now; the overlay block of `TestFileSystemStorage` checks it.
2. **MemoryMount was not thread-safe**: its map and stamp counter had no lock. A `SpinLock` (wasm-safe)
   guards them now; the concurrency block is the regression test.
