# VR test: PS VR2 through SteamVR on Windows 11

The engine reaches the headset through OpenXR, and SteamVR is the OpenXR runtime for a PS VR2 on PC. The main path is
Vulkan (`--renderer gfx`, the 3D-optimised renderer); OpenGL (`--renderer gl`) is the fallback, checked once in section 8.
Write down anything that fails, with the log line next to it.

## Before you start

1. PS VR2 on its PC adapter, with Sony's **PlayStation VR2 App** set up (room setup and controllers paired). SteamVR
   home must work first.
2. In SteamVR: **Settings > OpenXR**, set SteamVR as the current OpenXR runtime. If another runtime is current
   (Oculus or WMR), the engine will start that one instead.
3. Build: `zig build -Doptimize=fast` (or the CMake build with MSVC). Use any glTF as the model, for example
   RaddollV3.glb.

## 1. Desktop simulator first (no headset)

`zig-out\bin\model_viewer.exe --vr-sim RaddollV3.glb`

- [ ] The window shows the left eye. Drag to look around, arrows walk, PageUp/PageDown move up and down.
- [ ] The model stands about 1.2 m in front of you on the floor, about 1 m tall.

If this fails, the problem is ours, not the headset's: stop and send the log.

## 2. Headset start-up

`zig-out\bin\model_viewer.exe --vr --renderer gfx RaddollV3.glb`

- [ ] The log says the renderer is Vulkan on your GPU (the OpenXR runtime picks the GPU the headset is on).

- [ ] The log has a line like `VR: <system> on SteamVR/<version> (hands ..., body ..., eyes ..., passthrough ...);
      controllers: <profile> / <profile>`. Copy that line into your notes: it says what the runtime exposes.
- [ ] The headset shows the scene (not SteamVR's grey loading room) within a few seconds.
- [ ] Both eyes show the same scene with correct depth. Close one eye at a time: no swapped or doubled image.
- [ ] Nothing judders when you turn your head quickly. The PS VR2 runs at 90 or 120 Hz; SteamVR's frame timing
      graph (Settings > Developer > Advanced frame timing) should show no reprojection with this small scene.

## 3. Tracking and space

- [ ] The floor is at your real floor height. The model stands on it, not sunk in and not floating.
- [ ] Recenter (hold the PS button, or SteamVR's dashboard "Reset seated position"): the view recentres and the log
      shows nothing failing. The scene must not jump on the frames after that.
- [ ] Walk to the edge of your play area: the chaperone appears and tracking stays solid.
- [ ] Take the headset off and put it back on: the image comes back without restarting the app.

## 4. Controllers (PS VR2 Sense)

SteamVR maps the Sense controllers onto one of the profiles we suggest (Index, Touch, Vive or simple). Note which one
the log names.

- [ ] Left stick left/right turns the view.
- [ ] Right **A** (on Sense: the button SteamVR binds as A, usually Cross) toggles passthrough. On PS VR2 the log
      should say `passthrough not supported by this headset/runtime`: that is the expected answer, not a bug.
- [ ] Controllers that sleep or lose tracking come back as active without a restart.
- [ ] If a button does nothing, open SteamVR's **Controller bindings** for the app and note what it shows: we may
      need a PS VR2 binding profile.

## 5. Features PS VR2 may not expose on PC

Record what the start-up line says for each. "No" is fine. What must not happen is a crash or a frozen view.

- [ ] **Eye tracking**: Sony's PC adapter has not exposed it through SteamVR so far. If the log says eyes yes,
      tell me: the fovea for ray tracing can follow your gaze.
- [ ] **Hand tracking**: PS VR2 has none, so hands should show no.
- [ ] **Headset haptics / adaptive triggers**: not reached through OpenXR. Nothing to test.

## 6. Robustness

- [ ] Open the SteamVR dashboard (system button) while the app runs: the app keeps rendering behind it (visible but
      not focused), controllers go inactive, and they come back when you close the dashboard.
- [ ] Quit SteamVR while the app runs: the app logs the session loss and drops back to the desktop window. It must
      not hang.
- [ ] Start the app with the headset unplugged: it should say VR is unavailable and run on the desktop.

## 7. Comfort and look

- [ ] Text and model edges look sharp at normal distance (we render at the runtime's recommended size).
- [ ] No flicker at the edges of the eye views or in the shadows.
- [ ] After 5 minutes, check the frame timing graph again: no drops building up over time.

## 8. OpenGL fallback

`zig-out\bin\model_viewer.exe --vr --renderer gl RaddollV3.glb`

- [ ] Same start-up line and image as with Vulkan; a quick look around and the left stick is enough.

## What to send back

The start-up `VR:` line, the controller profiles, any failed checkbox with its log lines, and SteamVR's frame-timing
numbers (GPU ms, reprojection count).
