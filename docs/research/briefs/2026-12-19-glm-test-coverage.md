# Brief for GLM: feature coverage tests (TAS, file system, web) — one patch

Same working rules as the earlier briefs:
- Start from the latest main and say which commit you used.
- C++20, MSVC-safe, no `thread_local` in core, no `std::fstream` in code that builds for wasm.
- Log through the engine logger, never `stderr`.
- Before handing back the patch, run `zig build test -Doptimize=fast`, `zig build tas -Doptimize=fast` and
  `zig build -Dtarget=wasm32-wasi -Doptimize=fast --prefix /tmp/webrel`. Put the exit codes and the last lines of
  each output in the report.
- Tests only, plus the smallest code changes the tests need (a missing log line, a missing TAS command). Every engine
  change has to be named in the report with the reason. If a test finds a real bug, don't fix it: leave the test in,
  mark it as a known failure, and describe the bug in the report.

Goal: every finished feature in `docs/Features.md` has at least one automated test that a person can read and see
what it checks. Write a table at `docs/testing/Coverage.md` with the columns "feature / test(s) / how it checks /
platforms". It must list the features you could not test and why.

## 1. TAS scripts (tests/tas/*.tas)

How TAS works:
- The syntax is documented at the top of `core/include/macro/core/Tas.hpp`. There are new commands for this:
  `text "abc"` / `text U+F703`, `focus on|off`, `expect nolog "x"`, and the key name `Command` (Cmd on macOS, Ctrl
  elsewhere).
- The runner picks up every script with a `# ci: APP ARGS` line.
- Read `ui_text.tas`, `ui_clipboard.tas`, `ui_focus.tas` and `ui_mouse.tas` first. Each script checks behaviour
  through log lines (`wait log` / `expect log` / `expect nolog`), not screenshots.

Add scripts for, at least:
- **UI text editing:**
  - Home / End.
  - Shift+arrows selection, then typing over the selection.
  - Backspace / Delete at both ends.
  - Word jumps (Ctrl/Alt+arrows: check what `core/src/TextEdit.cpp` implements).
  - `maxlength`.
  - Undo / redo, if TextEdit has them.
  - Double-click selects a word.
  - Escape leaves the field, Tab moves focus.
  - A multiline textarea (Enter adds a line, Up/Down move within it).
- **UI navigation:**
  - Arrow and Tab focus order on `tests/ui/coverage/interaction.html`.
  - Gamepad-style actions via `tap Ui.Up` etc.
  - Activate and Back.
  - Scrolling a long list with the wheel. Add a TAS `scroll DX DY` command if there isn't one; it's a small engine
    change, so report it.
- **UI settings pages:** `ui_settings.tas` exists. Extend it to cover changing each kind of setting (slider, toggle,
  choice) and seeing it saved (the settings module logs saves; if it doesn't, add one Info line).
- **Input rebinding:** capture a new key for an action, conflict handling, reset to defaults.
- **Pause menu:** open, resume, quit, in `apps/lab3d` or whichever app uses it.
- **model_viewer:** folder mode (PageDown / PageUp / Home) over a small folder of test models generated in the test.
  The glTF sample models are on the CI machines in `~/.macro-ci/assets/Models`; use `{m}` the way `ci_runner.py`
  usage scenarios do.
- **vr_lab with `--vr-sim`:**
  - The menu rows change. The app logs each change.
  - The gaze test starts and finishes (row 11 or key G; it takes 56 s, so use the wait log seconds form).
  - The aim-hold toggle (row 12).

Keep each script short and commented like the existing ones. Every script must pass on Linux under xvfb
(`xvfb-run -a ./zig-out/bin/APP ... --tas tests/tas/NAME.tas --no-vsync --size 640x360 --portable`). Say which ones
you couldn't run.

## 2. File system tests (core and web)

The virtual file system is in `core/include/macro/core/FileSystem.hpp`, with mounts: `DirectoryMount`,
`MemoryMount`, `OverlayMount` and `PickedFileMount`. Its existing tests are in `tests/core_tests.cpp` (search for
`MemoryMount` / `DirectoryMount`). Add tests in `tests/core_tests.cpp` for:
- **URI handling:** schemes, `..` and absolute paths refused (no escaping a mount), Unicode file names (Japanese,
  emoji), spaces, very long names, case.
- **Reading and writing:**
  - write / read / exists / remove / list on each mount type;
  - overwrite;
  - zero-byte files;
  - a 50 MB file;
  - partial reads, if the API has them.
- **Overlay order:** an overlay prefers the top mount, and writes go where the docs say.
- **Concurrency:** writes from several JobSystem jobs to different files at once; check all contents afterwards.
- **Errors:**
  - a read-only mount refuses writes;
  - missing files return an error, not a crash;
  - a file that is open while it is removed is handled. On Windows that fails, which is the bug that killed
    `core_tests` with exit 9 last week, so check `error_code` overloads everywhere in the tests.

### Web

The wasm build saves to IndexedDB with a localStorage fallback; see `apps/web/macro_web.js` around the "IndexedDB"
comment and `modules/platform/src/web/WebWindow.cpp`. There is a headless Chrome runner for the gfx web tests in
`tools/web/run_gfx_web_tests.py`. Following that example:
- Add a small web test page that saves files through the engine's `save://`, reloads the page, and reads them back.
- Cover a binary file, a Unicode name, removal, and the localStorage fallback (simulate IndexedDB missing).
- Add a `--fs` mode, or a second script, to the runner. Report whether it ran in your environment.

## 3. Feature coverage beyond UI

Go down `docs/Features.md`. For every feature without a test, add the cheapest real test:
- a unit test in `core_tests` / `module_tests`;
- a TAS script;
- or a `ci_runner.py` usage scenario (frame counts and log checks).

Mark in `Coverage.md` which kind each test is. Don't add screenshot or golden-image tests (we decide those after a
manual review).

## Report

- The commit you started from.
- The list of new tests, each with one line on what it checks.
- Engine changes, with reasons.
- Known failures, as bugs found.
- What you couldn't test.
- The command outputs.
