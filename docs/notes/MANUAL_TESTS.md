# Manual tests (for the user)

Things only a person at a real machine can judge: real GPUs, real displays, feel. Each entry says what to run,
what should happen, and what to report. Newest at the bottom. Mark them `[ok]` / `[wrong: ...]` / `[feels off: ...]`
and send back - I fix from the report.

Common: build with `zig build -Doptimize=fast`; the 3D lab is `zig-out/bin/lab3d --scene 2 --renderer gfx`
(Windows: `lab3d.exe`). Scene 2 keys: X exposure, Z grade, C sky, V SSR, L DoF, M motion blur.

## 24 Dec batch

### M1. HDR output (Windows with HDR on, or a Mac with an EDR / XDR screen)
- Run: `lab3d --scene 2 --renderer gfx --set display.hdr=on` (or turn on Display > HDR output in the menu; it applies live).
  Optional: `--set display.hdr_paper_white=<your Windows "SDR content brightness" in nits, ~200>`, `--set display.hdr_peak=<display peak, e.g. 1000>`.
- Expect: the log says nothing about "HDR asked for, but ..."; skies / sun glints / emissive look brighter than
  the UI text; UI / text look the same brightness as in SDR mode; no washed-out or crushed look.
- Report: does it look washed out, too dark, oversaturated? Does the UI look too bright/dim compared to other apps?
  Which path did it take (run with `--set dev.gfx.debug=1`: swapchain "format 97" = scRGB, "format 64" = HDR10).

### M2. Night sky / eclipse (any GPU)
- Run scene 2, press C (sky). "," / "." step half hours (starts at totality, 12 Aug 2026 over Bilbao, 18:27).
- Expect: copper moon over the sun at the start, stars visible during totality, sky returns to day as you step.
  Step into the night: stars, moon phase lit from the sun's side.
- Report: anything that pops, flickers, looks the wrong colour or brightness.

### M3. Post effects feel (any GPU)
- Scene 2: V (SSR), L (DoF), M (motion blur), each on its own and together; walk / turn the camera.
- Report: shimmer, smearing, ghosting, halos around edges, anything that feels "off" while moving.

### M4. Performance sanity on the 7900 XTX (after CI is back)
- Scene 2 with everything on: note the frame time from the overlay (or `--profile`), before / after `git pull`.
- Report: frame time and whether anything got slower than you remember.

### M5. Video in the GL renderer (any GPU, GL path)
- Make a page with `<video src="stage://clip.mp4" autoplay loop></video>` next to any H.264 .mp4, run
  `ui_demo --page that.html --renderer gl`, then `--renderer gfx`.
- Expect: same colours in both (GL now converts NV12 on the GPU); HD clips not greenish / washed out (VUI colour now read).
- Report: colour differences between the two, stutter, CPU use compared with before (GL used to convert on the CPU).

### M6. Procedural character feel (model viewer)
- Run `model_viewer <a humanoid .glb, e.g. CesiumMan> --anim --renderer gfx`. Stand still next to the wall (L toggles
  it): after ~1.2 s the body should settle back against it; T shoves the upper body (springs back in ~0.5 s).
- Report: does the lean look natural or like sliding? Does the shove feel too weak / strong / too slow to recover?
  (Hugs, hand-holding and grip choice are tested in code only so far - a two-character demo comes later.)

### M7. Immediate-mode UI panel (lab3d F4)
- `lab3d --scene 2 --renderer gfx`, press F4. Click checkboxes, drag sliders (UTC hour, selective rate), open the
  anti-aliasing combo, fold the headers, drag the window by its title, resize from the bottom-right corner, scroll
  with the wheel, type in Notes -> note and press "log it".
- Expect: everything responds under the mouse at any window size / DPI; WASD / camera keys do nothing while typing.
- Report: anything that clicks in the wrong place, feels laggy, text overlapping, or looks off at your DPI.

### M8. Split screen (lab3d)
- `lab3d --scene 2 --renderer gfx`, press 2: left half = your camera (WASD / mouse), right half = a second camera
  circling the gallery; P1 / P2 labels, a divider. Try with SSR / DoF / AO / sky on (F4 panel) - both halves.
- Report: frame rate with split on vs off on the 7900 XTX, anything that differs between the halves that should
  not (shadows popping, post effects only in one half), particles running at double speed.

### M9. Path tracer reference (lab3d F4 -> Ray tracing -> "path trace (reference)")
- Stand still: the image should clean up over a few seconds (soft sky light, colour bleeding, sun shadows); moving
  restarts it. Bounces slider 1..6.
- Report: frame time per sample on the 7900 XTX at 1080p, fireflies, anything black / NaN, how it compares with the
  raster image (it is diffuse-only for now: no specular / metals).

### M10. SVG images in the UI
- Put an .svg next to a page and use `<img src="stage://icon.svg">` (ui_demo --page). Try icons from an icon set you
  like (Material / Lucide / Feather exports).
- Report: icons that render wrong or not at all (send the file), blurry ones at large sizes.

### M11. Lens effects (lab3d F4 -> Camera -> "lens effects")
- Tick it and move the sliders (vignette, chromatic px, grain, sharpen), with TAA on (1 cycles AA) and off.
- Report: grain that looks like digital noise rather than film, sharpen halos, chromatic fringes too strong at the defaults.

### M12. Forest impostors (lab3d F4 -> Ray tracing -> "forest impostors (35 m+)")
- Toggle it while looking at the forest, walk towards / away from the trees past ~35 m (WASD + Shift).
- Expect: the far forest looks the same; trees pop between quad and mesh at the switch distance (no cross-fade yet).
- Report: how visible the switch is, any trees missing / black / floating, frame time with and without on the 7900 XTX
  (triangles in the HUD drop from ~1M to ~76k). Also try `--renderer gl` (works here under llvmpipe).

### M13. Decisions waiting for you (not tests)
- docs/design/ModsAndEditor.md: the WASM mod runner (15b) and the editor / UI toolkit (16) choices - reply per item.
- Turbo Racers 2P split screen: the engine side is ready (viewports, per-player actions); say when to unpark the game.
- CI: create ~/.macro-ci/p2p-shared.key on each runner if you want the p2p job (TODO); xtx p2p relay loss to look at.

## 24 Dec afternoon batch (15b mods / 16 text + editor)

### M14. Editor (`zig-out/bin/editor`, or `--scene some/file.json`)
- First run opens a demo scene (Ground, Spinner, Moon). Click markers in the middle to select; drag the red (X) / blue (Z) arrows or the white square; Snap toggles 0.5 m snapping; right-drag pans, wheel zooms, F frames the selection.
- Inspector: drag numbers left / right, edit the name, change colours; Add component / Remove. Ctrl+Z / Ctrl+Y (also Toolbar buttons): a whole drag should undo in one step.
- Gizmos: W move, E rotate (green ring; children orbit), R scale (handles follow the entity's own axes). Each drag undoes in one step.
- Hierarchy: + adds, Dup duplicates with children, Del deletes (undoable), Prefab saves the selection to user/editor/prefabs/ and links it; click it in Assets to place a linked copy.
- Prefabs: the Inspector's "Prefab:" section lists overrides; Revert, Apply (every copy picks up the change), Unpack. Save, reopen: copies are still linked, and editing the prefab file by hand reaches them. (Children always show a position override: positions are world space.)
- Parent links now survive Save / reopen (they were silently lost before).
- Play: the spinner turns and the moon orbits; Pause / Step / Stop; Stop must restore the scene exactly. Save, quit, reopen: same scene.
- Report: anything that feels off (drag feel, missing feedback, layout of the panels, labels cut off).

### M15. Text rendering (any app with UI text: ui_demo, lab3d F4 panel, editor)
- Text should look the same or sharper than before (new MSDF atlas), on gl and gfx. Zoom-in cases (big headings) should have sharp corners.
- Japanese / Chinese text: the system Noto CJK font (CID-keyed) now works as a fallback - previously it drew gibberish on macOS (Hiragino) - check `ui_demo --page tests/ui/coverage/text.html` and any page with CJK on the Mac.
- Ligatures (fi, fl in Noto Sans) and kerning (AV, To) should be visible in headings.
- Wrapping: CJK text wraps between characters, never with 。 at a line start; "co-operate" can break after the hyphen.
- Right-to-left: Hebrew and Arabic in a line come out in the right order, Arabic letters joined (e.g. a page with "English then עברית" and "مرحبا بالعالم (تجريبي) 123"); brackets mirror correctly. Needs a font with those scripts (DejaVu Sans on Linux; on macOS the fallback list may need one: report).

### M16. Mods (no menu UI yet; quick check)
- `zig-out/bin/mod_tool keygen my.key`, `mod_tool sign zig-out/mods/example my.key`, `mod_tool verify zig-out/mods/example` (good), change a file and verify again (must say it does not match), `mod_tool pack` / `install` / `check FOLDER`.
- A game with `ModsModule` added: a mod folder in user://mods layers its files over game:// (a replaced texture shows up).
- `zig-out/mods/` has include/macro_mod.h and example/ (mod.c, mod.json, mod.wasm). Building the example yourself: `zig cc -target wasm32-freestanding -O2 -nostdlib -Wl,--no-entry -I zig-out/mods/include zig-out/mods/example/mod.c -o mod.wasm`.
- `zig build wasm-test` on the Macs: runs the AArch64 JIT on real hardware for the first time (it was only checked under qemu) - report the "performance (jit)" line and whether it passes.

## Steam (modules/steam) - needs a machine with Steam signed in
- Put libsteam_api (from the Steamworks SDK redistributable_bin) next to a test build; run `module_tests --only=steam`: it should print "steam: signed in as <you>".
- Spacewar (480) achievements: unlock + StoreStats shows the Steam toast; overlay Shift+Tab sets OverlayActive.
- Two machines: CreateLobby / JoinLobby / FindLobbies; SteamTransport ping between them.

## Steam DLC entitlements (added 25 Dec)
1. Put a real DLC app id in `SteamConfig::dlc` (or Spacewar 480's test DLC 110902 if it shows in your library).
2. Run with the Steam client signed in: `Entitlements::Owns("<content id>")` must match "owned" on the store page;
   unowned DLC packs must be listed in `skipped` by BuildContentOverlay.
3. Run without Steam: nothing owned unless `ownAllOffline`.

## drive_range (added 25 Dec)
Drive through the rope curtain (ropes swing aside), onto the snow (ruts appear, grey-blue, and stay), circle back
along your own ruts (they drag less: higher speed at the same throttle), T toggles traction control (launches spin
the rear wheels without it), Space handbrake turns, RMB looks around, R resets.

## lab3d ragdoll (added 25 Dec)
F1, T: a dummy falls ahead (arms and legs flop, elbows / knees bend the right way, never backwards). Y punches it
across the floor. U: it pulls itself upright (blue) and wobbles; U again: limp. Walk into it: it gets pushed.
With --character FILE.glb (Mixamo, UE, Blender or VRoid bone names): T makes the character itself go limp where it stands, Y shoves it, T again stands it back up where the hips landed.

Reflection probes (no demo key yet): in code, ReflectionProbes p(r3); p.Add(pos, room box); p.Capture(0, drawScene);
then p.Update() + p.Apply() each frame inside the view. A chrome ball in a coloured room should show the room's walls
in the right places, not the sky; walking out of the box fades back to the sky over `blend` metres. gfx renderer only.

2D lights: stress --scenario lights2d --renderer gfx (and gl): 16 coloured lights orbit, 64 dark pillars cast soft
shadows that sharpen near the pillar and widen away; pillars themselves are lit; no shimmer as they move.

Soft shadows: lab3d --renderer gfx, F2 gallery, key 3 (or the "soft" checkbox): spike shadows stay crisp where they
touch the ground and blur towards their tips' ends; no banding (a little grain that TAA settles).

Parallax: lab3d --renderer gfx, F2, look down at the brick patch ahead: bricks look raised with mortar sunk between
them, and at grazing angles the near bricks hide the mortar behind them; walking around keeps them solid.
(Key 3 in lab3d now also turns on contact shadows: a thin dark line where spike bases meet the ground, no dark
speckle on open ground or on the spikes' lit sides.)

2D GI: stress --scenario radiance2d --renderer gfx: coloured glows around moving discs, soft shadows behind pillars
that widen with distance, light bleeding round corners, no dark rings around pillars. --renderer gl: the direct lights.

Swept lights: lab3d --renderer gfx, F2, key 4: night falls and 256 coloured lights drift over the floor; pools of
colour on the ground and on the spikes, soft dark areas behind the spikes and the wall, no flicker or noise. Faint
star-like streaks around single lights at a distance are the method's known ray effect.
