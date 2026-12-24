<!-- Working notes kept by Claude (copied from the session's notes folder; personal details removed). -->
# To test on real hardware

Run from `MacroEngine/` unless noted. Build first: `zig build -Doptimize=fast`. Paste console output for anything
that fails. Sample models: KhronosGroup glTF-Sample-Assets (`Models/Box/glTF-Binary/Box.glb`,
`Models/CesiumMan/glTF-Binary/CesiumMan.glb`).

## Done
- [x] Metal mesh passes + MSL compile on M5 (8 Dec): all pass, model viewer correct.

## 1. VR on Windows + SteamVR (PS VR2)
SteamVR running, headset connected, SteamVR set as the OpenXR runtime (SteamVR settings > Developer >
"Set SteamVR as OpenXR runtime").

| # | Command | Expected |
|---|---------|----------|
| 1.1 | `zig-out\bin\model_viewer.exe Box.glb --renderer gl --vr` | Console: `[VR] Backend: openxr (headset ready)`. In the headset: a red box ~1 m across, 1.2 m in front of where you stood when it started, sitting on the floor, grey ground under it. Desktop window mirrors the left eye. |
| 1.2 | Same, look around / walk | Right way up (floor below). Box stays fixed in the room (no swimming, no lag), correct scale (1 m), correct stereo depth (not cross-eyed, not flat). |
| 1.3 | Same, compare colours with the desktop (`... --renderer gl` without `--vr`) | Same brightness. Too dark = double sRGB; washed out = missing sRGB: tell me which. |
| 1.4 | `... CesiumMan.glb --renderer gl --vr` | Animated man walking in place, ~1 m tall, smooth at the headset's refresh rate. |
| 1.5 | Take the headset off / put it on; SteamVR dashboard open/close | No crash; image resumes. |
| 1.6 | Quit the app from the desktop window | Clean exit, SteamVR returns to its home. |
| 1.7 | `... --renderer gl --vr` with SteamVR NOT running | `VR: ... (continuing on the desktop)` or SteamVR starts; no crash. |
| 1.8 | Without `--renderer gl` (Vulkan/gfx) | Expected not to work yet (Vulkan binding TODO): it should not crash. |

VR test overlay (in every `--vr` run):

| # | Action | Expected |
|---|--------|----------|
| 1.9 | Console after start | `VR: <headset> on SteamVR/OpenXR (hands .., eyes .., passthrough ..); controllers: /interaction_profiles/... / ...` |
| 1.10 | Hold the controllers | A small box in each hand (follows exactly), a thin blue 1 m ray forward from each. |
| 1.11 | Pull trigger / squeeze grip | The hand's box turns red / green with the pressure. |
| 1.12 | Left stick left/right | The model turns. |
| 1.13 | Right A | Console `passthrough not supported...` on PS VR2 via SteamVR (expected), `on` where supported (Quest 3 runtime). |
| 1.14 | Look down | Small cubes for your body joints (blue = estimated, green = tracked: hands); hips/feet roughly under you, knees bending forward. |
| 1.15 | Put controllers down (Quest 3 via Link with hand tracking) | Small skin-coloured cubes on every finger joint. |
| 1.16 | PS VR2 eye tracking | Usually not exposed to OpenXR by SteamVR: no yellow gaze cube expected; if one appears it should sit 2 m where you look. |
| 1.17 | Console after start (any trackers or none) | `VR trackers: 0 (none)` without trackers. With Vive / Tundra / SlimeVR trackers given roles in SteamVR > Manage Trackers: `VR trackers: N (waist, left_foot, ...)`, the line repeats when one connects or drops. |
| 1.18 | With body trackers on (waist, feet) - look down / walk | Orange flat boxes on each tracker; the body joint cubes near them turn green (tracked) and the legs follow your feet. A tracker set to "camera" / "keyboard" / "handheld object" shows as a purple box that follows it around the room. |
| 1.19 | **VR on Vulkan:** `zig-out/bin/model_viewer Box.glb --vr --renderer gfx` (same headset, SteamVR running) | Console: `Drawing with gfx / vulkan: <your GPU>` and the `VR: ...` line; the scene in the headset as with GL (1.2-1.6): upright, normal brightness (not washed out or too dark), both eyes, head tracking smooth. If the picture is upside down or too bright/dark, tell me which - those are the two settings I could not check without a headset. Failure messages to report: `VR with Vulkan needs --renderer gfx on the Vulkan backend`, `Vulkan instance/device extension ... (needed by VR) is not available`, `the runtime offers no sRGB Vulkan swapchain format`. |
| 1.20 | Same with `--anim` on a humanoid, and with a splat file | Animation fine in the headset; splats: gfx cannot draw them yet (warning) - use GL for splats in VR. |

## 2. VR on Quest 3 / Pico 4 through SteamVR (Link / Virtual Desktop / Streaming Assistant)
Same as 1.1-1.6.

| # | Action | Expected |
|---|--------|----------|
| 2.1 | Quest 3 over Link with Meta's runtime as the OpenXR runtime (Meta Horizon Link app > Settings > General > OpenXR runtime; Settings > Beta > Developer runtime features ON) | Console `VR: ... (hands true, body true, ...)`. Looking down: hips, spine, shoulders, elbows, wrists as GREEN cubes that follow your real torso and arms (Quest body tracking); legs stay blue (estimated). Through SteamVR instead: `body false`, all estimated as on PS VR2. |

## 3. Desktop regressions (any OS)
| # | Command | Expected |
|---|---------|----------|
| 3.1 | `zig build test -Doptimize=fast` | All pass (lines `lod:`, `scene3d:`, `vr body:`, `mesh pass ... kept meshes: 1 1 0 0`). |
| 3.2 | `zig-out/bin/model_viewer Box.glb --vr-sim` (try `--renderer gl` and `--renderer gfx`) | Window shows the simulator's left eye from standing height: the red box low in the view on the grey floor, 1.2 m ahead; small cubes for the simulated hands/body. Both renderers look the same. |
| 3.2b | `model_viewer` on any dense glTF (e.g. FlightHelmet, Sponza, a scan) - zoom far out with the wheel | Bottom line shows `N draws (M lod)`: M rises once the model is under ~30% of the window height and triangles drop; no visible change at that size. |
| 3.3 | `zig-out/bin/model_viewer CesiumMan.glb --renderer gfx` (Metal on the Mac) | Animated, like GL. |
| 3.4 | Mac: `zig build test -Doptimize=fast` (and `MSL_CHECK=$PWD/tools/gfx/check_msl.sh zig build test`) | A line `mesh pass (metal ...): depth, shared depth, culling, clip (alpha test) OK` - the new discard op on Metal. Linux/Windows show the same for software + Vulkan. |
| 3.5 | `model_viewer` on an alpha-mask glTF (e.g. AlphaBlendModeTest's MASK quads, or any foliage), `--renderer gfx` vs `--renderer gl` | Cut-out parts show what is behind them on both renderers (gfx used to write depth there: holes looked like the clear colour). |

## 4. Gaussian splats (OpenGL renderer; gfx/Vulkan/Metal not yet)
Test files: `python3 tools/dev/make_test_splats.py` writes `/tmp/splat/sphere.ply` (20k splats, SH degree 1) and
`/tmp/splat/sphere.splat` and `/tmp/splat/sphere.spz` (edit the paths at the bottom for Windows). Real captures: any 3DGS `.ply` (e.g. from
Polycam, Luma, Postshot, nerfstudio's splatfacto export) or a `.splat` from antimatter15's viewer.

| # | Command | Expected |
|---|---------|----------|
| 4.1 | `zig-out/bin/model_viewer /tmp/splat/sphere.ply --renderer gl` | Log: `20000 splats, spherical harmonics degree 1`. A soft sphere: green-ish top, orange/red front, blue at the back. Orbit with the mouse: the front looks redder than the same spot seen from the side (view-dependent colour). |
| 4.2 | Same with `sphere.splat` | Same sphere without the extra red sheen. |
| 4.2a | `model_viewer /tmp/splat/sphere.spz --renderer gl` (and any real .spz, e.g. a Scaniverse export) | Same picture as 4.2 (checked here: mean pixel difference 0.15/255). A v4 .spz (zstd) logs `SPZ v4 (zstd streams) is not supported yet`. |
| 4.2b | Orbit fast with the mouse (any splat file, big capture best) | No hitch while turning: re-sorts run on a worker now (order lags at most a frame or two, so a brief wrong blend at edges while spinning fast is expected and settles at once). |
| 4.3 | A real capture `.ply` (1-3M splats) `--renderer gl` | Upright scene (if upside down press U). Note FPS (F3/profiler overlay) at 1080p; orbiting should not stutter (sort reused for small moves). |
| 4.4 | A real capture `--renderer gl --vr` (Windows + SteamVR) | Scene around you at real scale (it is scaled to 1 m: TODO a real-scale option); both eyes consistent, no shimmering between eyes. |
| 4.5-old | `--renderer gfx` | Log warns that this renderer cannot draw splats yet; no crash. |

## 5. Audio lab (spatial audio, DSP, microphone) - headphones
`zig-out/bin/audio_lab` (Windows: `zig-out\bin\audio_lab.exe`). Map: you are the green L facing up the screen, the
orange o is the humming source.

| # | Action | Expected |
|---|--------|----------|
| 5.1 | Start | Hum circling you slowly: clearly left when the o is left, right when right. Stereo cannot tell front from back. |
| 5.2 | B (binaural on) | Placement feels more "in the head" / wider; left-right still correct; slight timbre change at the sides (head shadow). No clicks while it moves. |
| 5.3 | Up / Down | Further = quieter and duller (air absorption); 1 m = loud and bright. |
| 5.4 | W (wall) | While the o is in the lower half (behind you) it is muffled and quieter; clear again in front. |
| 5.5 | R (hall) | A big room tail on the hum and blips; R again: dry. |
| 5.6 | M then Space | Music pad starts (fades in); each Space blip makes the music dip ~12 dB and come back within ~0.6 s. |
| 5.7 | F | Fly-by 4 m in front at 40 m/s: pitch high while approaching, drops as it passes (Doppler), pans left to right. |
| 5.8 | C | Master limiter: everything a bit louder but no harsh peaks on blips. |
| 5.9 | V | Microphone: Windows/macOS may ask for permission; text shows `on` and the meter moves when you speak (-60..0 dB). |
| 5.9b | V on, then T (headphones!) | Your own voice comes from the blue 'you' source opposite the hum, circling you; with W it is muffled when behind; with R it echoes. Latency well under half a second. |
| 5.10 | D (repeat) | Cycles `System default` and each microphone by name; the meter keeps working on the chosen one. |
| 5.11 | Plug a USB mic / headset in while running, wait ~3 s, D | The new device appears in the list (count goes up); choose it, speak: meter moves. Unplug it: falls back to System default without crashing; plug it back: it is chosen again. |
| 5.11b | O (repeat) with headphones + speakers both connected | `[O] output:` cycles System default -> each device; the sound moves to that device at once. Plug a USB headset in while running: it appears within ~3 s. Unplug the selected one: sound falls back to the default (the name stays selected and comes back when replugged). |
| 5.12 | Restart the lab | The chosen microphone is remembered (config file `audio.microphone = <name>`). |
| 5.13 | Web: TurboRacers web build has the same audio module; mic only through apps that call it (none yet besides the lab, desktop only) | - |

## 6. Animation: graph + procedural (model viewer `--anim`)
Characters are scaled to 1.75 m and stand at the origin facing the camera's start side; a 0.15 m step on their left
(K), a wall on their right (L), the camera is the look-at target (G).

| # | Command / action | Expected |
|---|------------------|----------|
| 6.1 | `zig-out/bin/model_viewer Fox.glb --anim` (glTF-Sample-Assets Models/Fox) | Log `locomotion blend space (3 clips by speed)`. Fox stands idle (Survey). |
| 6.2 | Up a few times (speed 1.4 -> 4.0) | Smoothly blends idle -> walk -> run with feet in step (no foot jitter or double steps while blending). |
| 6.3 | Stand still, K on/off | The paws on the step side rest on top of the step, the others on the floor; body drops to the lower side; no popping (eases ~0.3 s). |
| 6.4 | Orbit the camera around (drag), G on | Head (and eyes where the rig has eye bones) follows the camera: eyes move first in quick jumps, the head follows smoothly ~50 ms later for larger moves; no jitter when the camera is still. |
| 6.5 | `model_viewer CesiumMan.glb --anim` | Log `rig: hips 3 spine 12 head 21 ... legs true arms true`. Walks in place (its only clip). |
| 6.6 | CesiumMan, Up (speed > 0.3), L on | The right hand reaches out and rests on the wall while "walking"; L off: hand returns smoothly. |
| 6.7 | J (sit) | A seat block appears behind; the character lowers onto it along a short arc (~0.9 s), feet on the floor in front, leaning forward with hands on the knees. J again: stands up. |
| 6.8 | J then C | One leg crosses over the other knee (eases in ~0.8 s). |
| 6.8b | CesiumMan, O (door) | A door appears just ahead: eyes go to the handle, the right hand reaches it, stays on it while the door swings away (~1.7 s), then lets go and the eyes go through the doorway; repeats after 2 s. |
| 6.9 | P | Procedural layer off: raw clip (feet through the step, no head turn) - compare. |
| 6.10 | Watch a still character for a minute | Chest rises slowly (breathing, faster after running), blinks (where the model has lids/morphs: not these samples) ~15-20/min - visible in the overlay `blink` value. |
| 6.11 | Any Mixamo / VRM / Ready Player Me humanoid .glb (has eye bones) `--anim` | Rig line shows eyes found; eyes converge on the camera when close; head + eyes behave as 6.4. |

## 7. UI: Controls (rebinding) screen - `zig-out/bin/ui_demo` (coursework: input rebinding)
| # | Action | Expected |
|---|--------|----------|
| 7.1 | Click **Controls** (or Tab x4, Enter) | A panel "Controls": rows Jump / Fire / Crouch, each with two key buttons (J, Pad North / F, Mouse Right / C, -) and Reset; "Reset all", "Back". |
| 7.2 | Click Jump's first button, press K | Button shows "Press a key or button... (Esc cancels)", then "K". `~/.config/ui-demo/input.txt` (Windows: the config folder the log names) has `Demo.Jump = key:K, ...`. |
| 7.3 | Jump's second button, press F | Shows F; orange note "F is also used by: Fire" (allowed, just a warning). |
| 7.4 | A button, then Escape | Capture cancelled, old key shown again; the screen stays open. |
| 7.5 | A button, then a gamepad button / stick direction / mouse button | That is captured ("Pad South", "Pad Left Stick X -", "Mouse Middle"). |
| 7.6 | Reset on a row / Reset all; restart the demo | Defaults back; after a restart, changed bindings persist, reset ones are gone from input.txt. |
| 7.7 | Keyboard only: arrows/Tab between buttons, Enter to rebind, Escape on the screen | Works without a mouse; Escape (when not listening) closes the screen. |
| 7.8 | Make `assets/logo.png` next to where you run `ui_demo`, a page `page.html` with `<img src="game://logo.png" style="width: 512px">`, run `ui_demo --page page.html` (try `--renderer gfx` too) | The image, upright, 512 CSS px wide with its aspect kept (checked here on GL + gfx: 2:1 test image, exact size and orientation). Edit the page while running: it reloads. |

## 8. Re-test after the 14 Dec fixes (from your 9 Dec notes)
| # | Action | Expected now |
|---|--------|--------------|
| 8.1 | 3.2 again (`--vr-sim`) | Drag looks around, arrows walk, PageUp/PageDown change height. (The simulator had no controls before.) Tell me if the "4-edge" shadow next to the box is still there after walking up to it. |
| 8.2 | 3.3 CesiumMan, shadows on | The shadow reaches the feet when they are planted (the old depth bias was ~25 cm). No dark stripes ("acne") on the body or floor - if there are, tell me. |
| 8.3 | 3.5 AlphaBlendModeTest `--renderer gfx` | Opaque row: green tick visible, bar not see-through (matches GL / the reference). Zooming out on GL: the 0.75-cutoff pane stays visible. |
| 8.4 | 3.2b on the trackpad | Vertical orbit is inverted automatically once you have scrolled with two fingers; `I` cycles Auto / Off / On (logged). Settings: Mouse > Mouse sensitivity, Invert vertical (in apps with a settings screen). |
| 8.5 | 4.1-4.3 splats | Splats about twice as wide as before: no gaps between them; captures look smooth (like the web viewer), not blotchy. |
| 8.6 | 5.1 orbit, binaural off | No "tinnitus" in the silent ear at the far left/right (the far ear keeps ~-19 dB). |
| 8.6b | 5.3 Up to the far end | Fades out completely by 15 m (open-space voice range). |
| 8.7 | 5.4 wall | Muffling fades in and out over the same distance both ways. |
| 8.8 | 6.1 Fox, G (look at camera) | Head turns to you without swinging left/right, also when you orbit behind it. |
| 8.9 | 6.6 / 6.7 / 6.8 / 6.10 CesiumMan | 6.6 the hand stops ~7 cm off the wall. 6.7 seated: the walk cycle stops. 6.8 door swings away from him, elbow bends down/out (not backwards). 6.10 breathing lifts the chest without rocking the head. |
| 8.10 | 7.3-7.5 Controls | Escape cancels without leaving the screen; a pad button / D-pad press that you bind does not also move or close; left-click binds without reopening; binding a key the action already has in its other slot shows "F is already set here" and changes nothing. |
| 8.11 | 6.2 Fox, Up to 2 then 5 m/s | Log `left foot down at 0.92 (walk) / 0.05 (run) ... run shifted`. At 2 m/s (walk/run blend) no limp; above 4 m/s the run cycle speeds up with the speed. |
| 8.12 | 4.3 big capture: zoom in close / look at a part of it | Faster than before when only part of the cloud is in view (only those splats are sorted and drawn). Full view: about the same as before. |
| 8.13 | 4.5 again: a splat file `--renderer gfx` (Metal on the Mac) | Splats now draw on gfx (no grey window, no warning). Slightly darker than GL (blending in linear light). Big captures are CPU-bound on gfx (sorted + projected on the CPU every frame): compare FPS with GL. |

## 9. New audio (14 Dec): wired headphones / speakers, not Bluetooth (AirPods add their own ~150+ ms)
| # | Do | Expect |
|---|----|--------|
| 9.1 | Start `zig-out/bin/audio_lab`, read the log | `[Audio] Output buffering N ms`: about 15 ms on macOS/Linux, 20-30 ms on Windows shared mode. Tell me the number. |
| 9.2 | Space (blip) repeatedly, wired headphones | The blip feels instant (no "rubber band" after the key). Compare with Bluetooth if you like: the difference is the Bluetooth link. |
| 9.3 | G (ray-traced room), orbit on | A long hall reverb fades in over ~0.3 s (from the geometry, no zone); G again: it fades out. R and G together: the zone wins. |
| 9.4 | HRTF: convert a SOFA set (`pip install h5py numpy; python3 tools/audio/sofa2hrir.py <file>.sofa apps/audio_lab/audio/hrtf.hrir --rate 48000 --length 256`), put it where the app's game:// root is, B (binaural) | Log `HRTF: N directions, 256 taps`. Sources behind you now sound behind (front/back clearer than the spherical head); no clicks while the source orbits. If the log says the rate differs, convert with your device's rate (9.1 log). |
| 9.5 | `model_viewer RaddollV3.glb`, read the log, press M repeatedly (zoom on the face) | Log `262 morph targets ... : 0, 1, 2 ...` (your FBX->glb site dropped the real names: re-export keeping shape-key names to get Blink/vrc.v_aa etc.). Each M shows one blendshape at full weight (face/mouth/eyes change) and logs `morph i/262`. Same with `--renderer gfx` (Metal). |
| 9.6 | `model_viewer RaddollV3.glb --morph 12=1 --morph 40=0.5` | Those shapes applied at start; a wrong name logs a warning. |
| 9.7 | Any app with `--profile` (Ctrl+Shift+O): look for "latency: input -> present (ms)"; then run again with `--render-thread` | Without the render thread latency is about one frame time (+ vsync wait); with it about two. Tell me both numbers on the Mac (Metal) and Windows. The screen adds ~half a refresh on top. |
| 9.8 | `python3 tools/dev/bench.py --save` once, later `python3 tools/dev/bench.py` (needs the glTF sample models: --assets DIR or GLTF_SAMPLES) | A table of p50/p99/max/CPU per scene; the second run compares with the first and says SLOWER past 10%. |
| 9.9 | Mac/Windows with vsync (normal run), `--profile`: watch "latency: input -> present (ms)" and "frame pacing: wait before input"; then `--set render.frame_pacing=0` | With pacing: latency drops to about the frame's work time + ~2 ms (e.g. 16 -> 5 ms at 60 Hz for a light scene); a pacing wait shows up. Off: latency about one refresh. Watch for stutter with pacing on (tell me if any). |

## 10. Packages (tools/package.py, 14 Dec)
| # | Do | Expect |
|---|----|--------|
| 10.1 | On the Mac: `python3 tools/package.py --game ../TurboRacers --platform macos --version 0.1.0`, unzip dist/turbo-racers-0.1.0-macos.zip, double-click "Turbo Racers.app" | Starts the game (assets from Contents/Resources). First launch: right-click > Open if Gatekeeper complains (ad-hoc signed, not notarised). Tell me any error. |
| 10.2 | On Windows: unzip dist/turbo-racers-0.1.0-windows-x64.zip (made on Linux: `--platform windows`), run TurboRacers.exe | Starts; no missing-DLL error; saves go to %APPDATA%, nothing written next to the exe. |
| 10.3 | `--platform web`: unzip on a static server with COOP/COEP headers | The game runs in the browser like zig-out/web. |
| 9.10 | Mac: `model_viewer RaddollV3.glb --renderer gfx` (Metal) and CesiumMan | Colours same as `--renderer gl` (textures now 8-bit sRGB on the GPU, decoded in the shader - MSL path untested here). Activity Monitor: memory well below before (~0.8 GB steady for RadDoll vs ~2.2 GB). Any Metal shader compile error in the log: tell me. |
| 9.11 | DONE by CI 14 Dec 18:00 (m5-air): int ops bit exact, loops max diff 0, storage all exact, 1M agents 0.46 ms GPU (73 GB/s) on Metal | - |

## 11. Session T1 (after L1 + L2): glTF features + media, added 15 Dec
Model viewer (`--renderer gfx`, then `--renderer gl` where noted). Khronos sample assets (glTF-Sample-Assets):
- **PBR extensions (gfx only):** ClearCoatTest, SheenChair / SheenCloth, SpecularTest, IORTestGrid, TransmissionTest, DiffuseTransmissionPlant,
  plus `tests/data/gltf/pbr_extensions.gltf` (left plain, right clearcoat + sheen). Do the clearcoat highlights and the sheen rim look right? Glass is
  blended only (not refracted or tinted yet). Textures of these extensions aren't read yet; the factors are.
- **Compression:** any Draco model (e.g. `2CylinderEngine/glTF-Draco`, `Avocado/glTF-Draco`), meshopt (gltfpack output), KTX2 / Basis
  (`FlightHelmet` KTX2 variant, `StainedGlassLamp` ktx). Expect the same look as the plain versions.
- **Points and lines:** `MeshPrimitiveModes`: points and lines show as 1-pixel dots and lines, unlit (gfx + gl).
- **Instancing:** `SimpleInstancing` (EXT_mesh_gpu_instancing): every cube is drawn.
- **Material variants:** `MaterialsVariantsShoe`: V cycles the variants.
- **Animation pointer:** `AnimationPointerUVs` / `AnimatedColorsCube` / the light-intensity samples (KHR_animation_pointer).
- **Anti-aliasing (gfx):** A cycles SMAA (default) -> FXAA -> off in the model viewer. Look at thin edges and the ground's horizon line: is SMAA
  clean with no shimmer while orbiting? Is FXAA acceptable for low-end use?
- **GPU particles (gfx):** X toggles a spark fountain on top of the model. Sparks should arc, bounce on the ground plane, fade from yellow to
  red, and hide behind the model (depth tested). Any stutter or flicker?
- **Cloth (gfx):** B drops a blue sheet held at two corners onto the model's bounding sphere. Does it drape and settle without jitter or
  exploding? (Hair strands exist too but have no viewer key yet.)
- **Liquid (gfx):** J starts a dam break in an invisible box beside the model (blue soft sprites). It should collapse, slosh and settle
  flat. Mainly checking stability and frame time on your GPUs.

## lab3d (16 Dec) - user manual test
Checklist: MacroEngine/docs/testing/lab3d.md (physics sandbox + RaddollV3 spring bones, rendering gallery incl. fog/VAT/AA, ray-traced audio room).

## Module tests under ASan + LSan (24 Dec)
Zig ships no ASan runtime; clang here lacks it too. GCC 13 works through CMake (source lists synced with build.zig 24 Dec):
  mkdir /tmp/asan && cd /tmp/asan && CC=gcc CXX=g++ cmake -G Ninja <repo> -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DCMAKE_CXX_FLAGS="-fsanitize=address -fno-omit-frame-pointer" -DCMAKE_C_FLAGS="-fsanitize=address -fno-omit-frame-pointer" \
    -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address" && ninja -j2 module_tests gfx_tests
  cd <repo> && LSAN_OPTIONS=suppressions=/tmp/asan/lsan.supp /tmp/asan/module_tests   (run from the repo root: tests read tests/...)
Suppressions: driver libraries (libvulkan*, libLLVM, libGLX, libEGL, libgallium, libdrm, libX11, libdbus, libfontconfig).
Result 24 Dec: all module tests pass, no ASan errors; one real leak fixed (miniaudio capture context never uninitialised).
