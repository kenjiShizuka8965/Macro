# To test by hand (18 Dec 2026)

These are the things that only a person with the hardware can check. Each item gives what to run, what should
happen, and what to send back when it doesn't. Build first with `zig build -Doptimize=fast`. On Windows, run each
command as `zig-out\bin\NAME.exe`.

## 1. VR (PSVR2 through SteamVR, Windows; Vulkan with `--renderer gfx`)

Start: `vr_lab --vr --renderer gfx`, plus `--avatar PATH\CesiumMan.glb` for the avatar items. The menu floats above
the left controller: the right stick picks a row, the trigger changes it, B hides it.

| # | What | How | Expected | Send back |
|---|------|-----|----------|-----------|
| 1.1 | Gaze test | Menu row "Gaze test", or G on the desktop. Keep your head still for about a minute: stare at the dot, snap to it when it jumps, follow it | Two "gaze test raw / filtered" log lines with accuracy, jitter, snap latency and pursuit lag, plus a CSV under exports (the path is logged) | The log lines and the CSV. Run it once with the gaze filter on and once with it off (row "Gaze filter") |
| 1.2 | Trigger-pull aim | Point the blue ray at a small target and pull the trigger the way you normally would | The ray stays on the target while you pull; a dim grey ray shows the raw controller pose while the ray is held. A deliberate sweep breaks the hold | Whether it still misses. If it aims high at rest, try `--aim-pitch 5` (or 10) |
| 1.3 | Avatar body | `--avatar ...`, menu row "Avatar" | Your body follows the headset and controllers; the copy 1.2 m ahead faces you. Turning your head under 25° leaves the hips still; past that, they catch up. Crouching bends the knees | How it looks and moves: elbows, wrists, feet, hips. Any popping or flipped elbows |
| 1.4 | Lost controllers | Reach behind your back (as if into a backpack) and down to your hip, until the controllers lose tracking | The avatar's hand stays where it went; the menu row shows "held" with "behind the back" or "at the hip". A hand lost in front settles at your side within about a second. When tracking returns, the hand blends back without snapping | Whether the states match what you did |
| 1.5 | Session stop / start | Take the headset off until SteamVR goes to standby, then put it back on. Also quit from the SteamVR menu | No errors in the log; rendering resumes when the headset is back on | The log around the stop |
| 1.6 | Earlier fixes still unconfirmed | Close with the desktop window's X; leave vsync off (the default) | No vkDestroySemaphore / vkFreeMemory errors at exit; the app runs at the headset's rate | Any validation errors |

## 2. UI (macOS especially)

| # | What | How | Expected |
|---|------|-----|----------|
| 2.1 | Arrow keys in text fields | `ui_demo`, Down into the name field, then press Left and Right with the field empty, then type | The caret stays at 0 in the empty field (no "caret 'name' = 3, 6, 9..." lines in the log). Typed text appears normally. |

The CI script `tests/tas/ui_text.tas` now sends the characters macOS produces for the arrow keys (U+F703, U+F702).
It failed without this fix.

## 3. Renderer fixes from the logic scan (no direct hand test; watch for regressions)

Fixed:
- A changed scissor or instance count no longer reuses the last frame.
- Fluid and XPBD scratch data is kept per simulation.
- Divide-by-zero guards in XPBD and CRT.
- Vulkan staging images are checked (the window shows black instead of recording invalid commands).
- Vulkan query-pool and submit failures are handled.
- Upload and zero-size images are validated.
- Metal: nil buffers, heap and render targets are handled.
- WebGPU: empty scissor rectangles are skipped.
- OpenXR: acquire, wait, release and STOPPING are balanced.
- Abandoned frames no longer mark textures or histories as resident.
- Frames over 4 GiB are refused.
- The NeDO reference has caller-owned scratch.

What to watch:
- **macOS (Metal):** `model_viewer`, `lab3d` and `ui_demo` with `--renderer gfx` should look as before. The Metal
  changes compile only on a Mac, so check that macmini / m5-air CI builds pass.
- **Browser (WebGPU):** the web build in Chrome. UI lists that scroll (scissor) should still clip correctly.
- **Windows GL VR path** (`vr_lab --vr --renderer gl`): this changed acquire and release code is compiled only on
  Windows.

## 4. Model coverage

- `model_viewer PATH/MorphPrimitivesTest.glb`: a flat base with a raised centre, and no z-fighting with the ground.

## 5. CI to check after these commits

- **New usage scenario `vr-avatar-gfx`:** vr_lab with the CesiumMan avatar in the simulator. It should log
  "avatar: 22 bones, rig ok".
- **Windows `core_tests` exit 9:** still unexplained. The runner now reruns the test executable and keeps its last
  lines.
- **Perf history:** `python3 tools/ci/perf_report.py --out perf.html` regenerates the page from the ci-results branch.
