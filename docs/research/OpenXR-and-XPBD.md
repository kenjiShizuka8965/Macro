# Research Brief: Godot OpenXR Flow + GPU XPBD Hair/Cloth

For engine-implementation sprint. Part 1 traced from actual source (`godotengine/godot` @ `22c32a1`, master, Dec 2025; paths relative to `modules/openxr/` unless prefixed). Part 2 from papers/engines verified this session; every number below is quoted from the cited source.

---

## Part 1 — Godot's OpenXR module

### 1.1 Boot & instance

- `register_types.cpp:160` `initialize_openxr_module` → scene-level init; `:255` `openxr_api->initialize(driver)`; `:358` optional `initialize_on_startup` (editor/game auto-start).
- Instance creation `openxr_api.cpp:583 attempt_create_instance()`: enumerate instance extensions (`:440`), collect required set from the graphics extension + all registered extension wrappers, enable what's available. Version attempt: request highest supported OpenXR API (1.1 refs throughout), fall back gracefully.
- Session = instance → `xrGetSystem` → session with graphics binding; wrappers get instance/session handles injected.
- Swapchain formats `openxr_api.cpp:1255 load_supported_swapchain_formats()` intersected with the *graphics extension's priority list* — Vulkan prefers sRGB first (`extensions/platform/openxr_vulkan_extension.cpp:259-260`: `VK_FORMAT_R8G8B8A8_SRGB`, `B8G8R8A8_SRGB`).
- View configurations `:796-830`: `PRIMARY_STEREO_WITH_FOVEATED_INSET` falls back to `PRIMARY_STEREO`; unknown config falls back to `supported[0]`. Env blend modes enumerated per view config (`:844`).
- Reference spaces `:998-1090`: request LOCAL_FLOOR → if unsupported, emulate by pairing LOCAL + STAGE spaces (`local_floor_emulation`), floor height derived and reset on space-change events.

### 1.2 Session lifecycle

Event pump `poll_events()` `openxr_api.cpp:2320-2437`, drained every main-loop frame; extension wrappers get first pass (`on_event_polled`), then dispatch:

| State / event | Handler | Action |
|---|---|---|
| `READY` | `on_state_ready` `:1467` | `xrBeginSession` (`:1478`) with primary view config; emit `session_begun` |
| `SYNCHRONIZED` | `:1500` | mark synchronized |
| `VISIBLE` | `:1514` | emit `session_visible` |
| `FOCUSED` | `:1528` | input becomes active |
| `STOPPING` | `:1542` | `xrEndSession` (`:1555`); emit `session_stopped` |
| `LOSS_PENDING` | `:2380` | `on_state_loss_pending` (teardown prep) |
| `EXITING` | `:2389` | `on_state_exiting` → app quit |
| `EVENTS_LOST` | `:2332` | warn (poll too slow) |
| `INSTANCE_LOSS_PENDING` | `:2337` | bail out of process loop |
| `REFERENCE_SPACE_CHANGE_PENDING` | `:2418` | notify interface, flag floor-height reset |
| `INTERACTION_PROFILE_CHANGED` | `:2430` | set flag → re-query profiles |

OpenXR 1.1 *spatial container* quirk `:2354-2391`: IDLE synthesizes READY/SYNCHRONIZED and LOSS_PENDING synthesizes STOPPING (runtime no longer sends those events).

### 1.3 Frame loop & timing (the load-bearing design)

Split across two threads:

1. **Main thread** — `Main::iteration` → `XRServer::_process` (`main/main.cpp:5021`) → `OpenXRInterface::process()` (`openxr_interface.cpp:1249`) → `OpenXRAPI::process()` (`openxr_api.cpp:2702`):
   - `poll_events()` → running check → swapchain size grow-only update (`:2713`) → **`xrWaitFrame` as early as possible** (`:2740`; comment `:2721`: blocking here minimizes tracking-to-render latency, "OpenXR thus works best if rendering is performed on a separate thread") → sanity-clamp display period >0.5 s (`:2749`) → `set_render_display_info(predictedDisplayTime, shouldRender)` → floor reset → play-space (re)setup via dirty flag → `update_head_tracking()` → wrapper `on_process()`.
   - Interface then: head pose = pose at **predicted display time** (`get_head_center`, `openxr_interface.cpp:1252-1264`) → **sync action sets** (`:1267-1277`) → per-tracker pose/button read → hand tracking → head pose pushed to XRCamera → deferred `pose_recentered` signal emitted only *after* tracking update (`:1286-1291`).
2. **Render thread** — `RenderingServerDefault::_draw` → `XRServer::pre_render` (`servers/rendering/rendering_server_default.cpp:91`) → `OpenXRInterface::pre_render` (`openxr_interface.cpp:1295`) → `OpenXRAPI::pre_render` (`openxr_api.cpp:2799`): free queued swapchains, **`xrBeginFrame`** (`:2817`), wrapper `on_pre_render()`.
3. **Render thread end** — `OpenXRAPI::end_frame()` (`:3010`): apply render-region crop to `subImage.imageRect` (`:3015-3022`) → wrapper `on_post_render()` → if `!should_render || !view_pose_valid || no image acquired` → **`xrEndFrame` with 0 layers** (`:3045-3060`, pacing still satisfied) → else force-release any acquired swapchain images (`:3076`) → build ordered composition layers (projection layer first, then provider layers) → `xrEndFrame` with `predictedDisplayTime` + environment blend mode (`:3159`).

Pipelining insight: wait happens on main thread while the render thread is still finishing the previous frame — the runtime's blocking in `xrWaitFrame` overlaps GPU work.

### 1.4 Swapchains & composition

- `OpenXRSwapChainInfo::create` `openxr_api.cpp:92-140`; color swapchain usage `SAMPLED | COLOR_ATTACHMENT | MUTABLE_FORMAT`, `arraySize = primary_view_count` (`:1340`) → **multiview = ONE swapchain, per-eye array layers**; view_count vs primary_view_count differ when foveated inset adds views.
- `acquire()` `:196-235`: acquire failure (indefinite `XR_SESSION_LOSS_PENDING`-style results) → `should_render=false`, frame skipped but still ended; `xrWaitSwapchainImage` 1 s timeout, retried ×10 (`:225-235`); repeated non-fatal failure sets `skip_acquire_swapchain` (don't acquire next frame).
- `release()` `:267-285`; released unconditionally before layer submit; end_frame force-releases anything left (`:3076`).
- Optional depth swapchain only when composition-layer-depth extension available (`:1351`).
- FB update-swapchain extension for runtime-driven resizes; FB foveation (`:2861` `set_foveation_with_subsampled_images_active`, density map `:2896`); FB display refresh rate get/set/enumerate (`:3169-3188`).
- Composition layer scene nodes: quad/cylinder/equirect (`scene/openxr_composition_layer_*.cpp`), depth layer, foveated inset viewport, visibility mask — all providers register layers collected in `end_frame`.

### 1.5 Action sets & input

- Action map object model in `action_map/` (actions, sets, interaction profiles, binding modifiers, haptics). Default map = project setting `xr/openxr/default_action_map` (`openxr_api.cpp:319-320`); loaded as `.tres` if user supplies none (`openxr_interface.cpp:280`); stale-cache note `action_map/openxr_action_map.cpp:190` (bump when defaults change).
- **Attach once, at session-ready** (`openxr_interface.cpp:726` → `attach_action_sets` `openxr_api.cpp:3703-3728`).
- **Sync every main-loop frame** with only sets where `is_active` (`openxr_interface.cpp:1267-1277` → `sync_action_sets` `openxr_api.cpp:4158-4185`); on success read all trackers.
- Toplevel paths gated by extension availability: a path/profile is valid only if at least one of its registered extensions is enabled (`openxr_api.cpp:486-518`).
- `xrGetCurrentInteractionProfile` per top-level (`:3614`); re-queried when the `INTERACTION_PROFILE_CHANGED` flag fires (`:2430`).
- Haptics `trigger_haptic_pulse` (`:4389`): frequency/amplitude/duration-ns; **XR 1.0→1.1 path-rename fallback table** (`:4005-4014`): `/output/haptic_trigger_fb` at 1.0, `/output/haptic_trigger` at 1.1 (same for thumb).

### 1.6 Interaction profiles

Registry = `OpenXRInteractionProfileMetadata` (`action_map/openxr_interaction_profile_metadata.cpp`); vendor extension wrappers register their profile + bindings at init. 31 profiles registered, spanning: `khr/simple` + `khr/generic` (universal fallbacks), valve index/vive/wand/tracker, HTC cosmos/focus3/hand, rift cv1, quest 1/2, touch plus/pro (both `facebook/` and `meta/` paths for pre/post XR1.1 runtimes), HP MR, WMR motion + Samsung odyssey, ML2, Pico neo3/4/4s (both `pico/` and `bytedance/` paths), Huawei, Logitech MX Ink stylus, eye gaze, MSFT/HTC/EXT hand interaction. Supporting exts: dpad binding (thumstick-direction modifiers), analog threshold, palm pose, render model (controller meshes), user presence.

### 1.7 Hand tracking

- In-tree extensions: `XR_EXT_hand_tracking` (core), `XR_EXT_hand_interaction` (pinch/poke/touch as an interaction profile), `XR_FB_palm_pose`. **No FB hand-capsules extension — Godot does not give you physics capsule radii**; build your own collision volumes.
- Data (`extensions/openxr_hand_tracking_extension.cpp`): per hand, `locations` + `velocities` arrays sized `XR_HAND_JOINT_COUNT_EXT` (`:170-206`); motion-range property (controller-conform vs flat, `:368`); per-joint accessors for position/rotation/linear+angular velocity/confidence (`:400-471`).
- Flow: joints polled in the extension's per-frame process → `OpenXRInterface::handle_hand_tracking("/user/hand/left|right")` (`openxr_interface.cpp:1292+`) → poses published as `"skeleton"` pose on hand trackers (palm joint drives it, `:1237-1242`) → `XRHandTrackingServer` + `OpenXRHand` scene node (render joint spheres/skeleton/mesh). Untracked → `invalidate_pose` rather than stale data.

### 1.8 Pitfalls a minimal OpenXR integration usually misses

1. **Thread split**: `xrWaitFrame` on the main/game thread, `xrBeginFrame`/`xrEndFrame` on the render thread (`1.3`). Single-threaded integrations burn the latency the runtime is trying to hide.
2. **Poll events every frame, before deciding anything else**; handle `EVENTS_LOST` (you polled too slow), `INSTANCE_LOSS_PENDING` (hard bail), `LOSS_PENDING` vs `EXITING` differently.
3. **Always call `xrEndFrame` every waited frame** — with 0 layers when not rendering (`shouldRender=false`, invalid pose, failed acquire). Skipping `xrEndFrame` breaks runtime pacing.
4. **Never use wall-clock time for poses or `displayTime`** — predicted display time from `xrWaitFrame` everywhere (`:3051`, `:3159`).
5. **Swapchain failure tolerance**: acquire/wait failures happen (runtime not ready); skip the frame, keep the call-order contract (acquire→wait→release between begin/end), force-release before endFrame (`:3076`), retry waits with timeouts instead of erroring out.
6. **Multiview = one swapchain with array layers**, not two swapchains; keep view-count generic (foveated inset can change it).
7. **Format selection**: enumerate runtime formats, intersect with a *priority-ordered* engine preference list, prefer sRGB (`:1255-1330`, `vulkan ext :259`).
8. **Swapchain resize policy**: keep the max-ever recommended size and crop with `imageRect` (render region) instead of destroying/recreating swapchains (`:2713-2717`, `:3015-3022`); use FB update-swapchain when available.
9. **Recentering**: handle `REFERENCE_SPACE_CHANGE_PENDING`; defer the recentered signal until poses are updated in the new space (`openxr_interface.cpp:1286-1291`); emulate LOCAL_FLOOR via LOCAL+STAGE (`:1047-1089`).
10. **Input gating**: sync only active action sets; only after attach (session READY); toplevel paths/profiles gated on enabled extensions (`:486-518`); re-query profile on change; haptic path names differ per OpenXR API version (`:4011`).
11. **FOCUSED ≠ VISIBLE**: input actions are only meaningful when focused; visible shows mirror/compositor but not focus — degrade input gracefully.
12. **Optional-feature fallback chains**: foveated-inset view config → primary stereo (`:822-829`); depth submission only if ext present (`:1351`); everything behind wrapper interfaces so next-chain insertion points (wait info, frame begin/end, layers) stay extensible.
13. **Android/platform boot**: initialize before renderer/driver selection is finalized; platform extension supplies instance/session creation extensions + thread-affinity settings ext.
14. **Hand tracking**: poll joints+velocities every frame, publish confidence flags, invalidate (don't freeze) poses when tracking drops; no capsule data in Godot — budget for your own hand-body collision volumes.

---

## Part 2 — Real-time GPU XPBD hair & cloth

### 2.1 The three formulations

| | PBD | XPBD | Small-steps XPBD |
|---|---|---|---|
| Canonical refs | Müller et al. *Position Based Dynamics*, VRIPHYS 2007 (also Jakobsen, *Advanced Character Physics*, GDC 2001) | Macklin, Müller, Chentanez, *XPBD: Position-Based Simulation of Compliant Constraint Dynamics*, VRST 2016 `[MMC16]` | Macklin et al., *Small Steps in Physics Simulation*, SCA 2019, DOI 10.1145/3309486.3340247 |
| Integration | Verlet / symplectic-Euler predict, then project | same | same, but Δt split into n substeps |
| Stiffness | implicit; grows with iteration count → dt- AND iteration-dependent | explicit compliance α; time-scaled **α̃ = α/h²**; dt- and iteration-independent material stiffness | α from XPBD; effective stiffness set by substep count |
| Solver | Gauss-Seidel projections, k iterations | λ-accumulated projections: `λᵢₖ₊₁ = λᵢₖ − C/(Σ w‖∇C‖² + α̃)`, `Δx = w·λ∇C` (+α∇C) | **1 XPBD iteration per substep**; error ↓ ~2 orders of magnitude vs equal-work iterations |
| Forces | extractable but noisy (iteration-dependent) | accurate first-order force estimates via λ | same, plus stable at k=10⁷ N/m (Fig. 5) |
| Damping/energy | numerical damping of explicit methods | improved convergence & energy preservation | addresses XPBD's remaining damping |
| Contact handling | inside iterations | same | **collision detection once per frame, contact set amortized across substeps**; depenetration speed clamped by `v_max` |
| GPU fit | batched GS / graph-colored Jacobi | same | same; substeps serialize (more dispatches), iterations parallelize (more passes) |

Key measured numbers (from `mmacklin.com/smallsteps.pdf` text): Fig. 1 — 150k particles / 896k springs: 1 substep + 30 XPBD iters = 12.4 ms/frame *with visible stretch* vs 30 substeps + 1 iter = 13.5 ms/frame *significantly less stretching, higher stiffness*; Fig. 4-6 — ~100× lower error at equal cost, stability for k=10⁷ N/m; Fig. 5: 40 substeps vs 40 iterations vs semi-implicit Euler.

Positioning: PBD = fastest, least physical (stiffness authored by iteration count); XPBD = physical compliance but soft/erroneous at 1-3 iterations; **small-steps = the shipped-game default** (UE5 Chaos Cloth, UE Niagara groom hair both XPBD-based).

### 2.2 GPU constraint solver design

- **Cloth constraint set**: distance (edges), bending (diagonals or dihedral), long-range attachment (root→farthest-vertex chains), volume/pressure, stitching; friction + collision as velocity constraints (Macklin et al., *Unified Particle Physics for Real-Time Applications*, SIGGRAPH 2014 — the Flex engine; rigid-body-grade friction: Müller et al., *Detailed Rigid Body Simulation with XPBD*, MIG 2020).
- **Hair constraint set**: per-strand distance + bending (UE groom offers **Cosserat rod** and **angular spring** constitutive models, verified from Epic doc); global/root shape constraints (TressFX `GlobalShapeConstraints` stage); follow-hair: only *guide strands* simulated, rest interpolated.
- **Per-substep loop** (Small Steps Alg. 1): predict `p = x + h·v + h²·f_ext/m` → detect contacts **once per frame**, reuse predicted contact set across substeps → 1 XPBD iteration over all constraints → velocity update `v = (x−x_prev)/h` → friction/damping velocity pass → contact velocity solve.
- **GPU patterns**: hair favors one warp-per-strand (coalesced per-strand GS); cloth favors graph-colored Jacobi or batched GS; TressFX ships a 5-stage compute pipeline (verified stage names): `IntegrationAndGlobalShapeConstraints` → `VelocityShockPropagation` → `LocalShapeConstraints` → `LengthConstraintsWindAndCollision` → `UpdateFollowHairVertices`.

### 2.3 Parameters used in shipped engines/games (all verified)

| Source | Value |
|---|---|
| Small Steps paper (research baseline) | 150k particles, 896k spring constraints, 30 substeps × 1 iter, 13.5 ms/frame, collision detect once/frame; stable to k = 10⁷ N/m |
| EA Frostbite, GDC 2018 (Chris Lewin, *Cloth Self Collision with Predictive Contacts* — shipped titles) | Verlet + nonlinear projected Gauss-Seidel `[Müller 2007]`; **30 Hz simulation rate**; base cloth ≈ **0.4 ms per 30 Hz step**; self-colliding knot demo 20 ms; layered skirt **0.2 ms**; "few solver iterations, low resolution"; predictive contacts with user-defined **static collision radius (SCR)** epsilon |
| UE5 Chaos Cloth (5.3 rework; ships in Fortnite) | XPBD; artist-facing properties: **Iteration Count / Max Iteration Count / Substep Count / Max Substep Count** (Epic "Chaos Cloth Demystified" tutorial, 2026; exact defaults not in fetched docs — read editor defaults in-engine) |
| UE Niagara groom hair (Epic doc) | **XPBD solver on GPU**; simulation guides = **5-10% of strands** (rendering guides drive rest pose); sim guide resolution **4 / 8 / 16 / 32 points per strand**; body collision from physics-asset primitives; self-collision via **velocity field rasterized to a voxel grid** |
| AMD TressFX (Tomb Raider 2013, Rise, Shadow of the Tomb Raider, Deus Ex: Mankind Divided, NetEase Justice) | guide+follow-hair sim; capsule collision → **SDF collision in TressFX 4** (+ skinning bone support, shock handling); v4.1 LOD system + faster velocity-shock propagation; TressFX 5 (UE 5.4) adds **Continuous LOD** |

### 2.4 Collisions with the character body

Escalating robustness ladder (use the top that suffices):

1. **Primitive per bone** — capsules/spheres skinned to skeleton; cheap, works at 30 Hz sim. TressFX classic. Push-out has **highest priority** (overrides all other forces — verified TressFX port note); root-adjacent verts snapped to avoid head-penetration artifacts.
2. **Predictive contacts** (Frostbite) — at frame start, semi-continuous CD: project velocity-forward *and* points within SCR of colliders → infinite-plane contact constraints for the substep; fixes tunneling without per-iteration re-detection; cheap enough to add iterations.
3. **Body SDF** (TressFX 4; common in UE) — per-character distance field, gradient projection, no per-bone binding errors; cost = one texture fetch per particle.
4. **Velocity shock propagation** (TressFX stage 2) — transmit kinematic body motion to hair/cloth *before* constraint solve so the character can move fast without shearing strands through the head.
5. **Depenetration clamp** (Small Steps) — cap correction distance per substep via `v_max` to avoid explosive pops; large `v_max` = fast but springy depenetration.
6. **Self-collision**: sparse particle-particle (Frostbite, with vertex/edge ownership bits per triangle) or voxel velocity field (UE groom).

### 2.5 Wind

- Canonical aerodynamic model: **Selle et al., *A Mass Spring Model for Hair Simulation*, SIGGRAPH 2008** — per-segment drag/lift with the `n·(v_wind − v)` normal-velocity term; still the basis for real-time wind.
- TressFX folds wind into the `LengthConstraintsWindAndCollision` stage; known failure mode (verified port note): single averaged wind vector pushes strands *into* the body → use multiple localized wind sources, not one global vector.
- Recipe: apply wind per segment/edge (not per particle), as an external force in the prediction step; drag ∝ `(v_wind − v)·n` + spatial-noise turbulence for gusts; keep wind acceleration an order below stiff-constraint correction magnitudes to avoid jitter at 1 iter/substep.

### 2.6 Level of detail

- **Guide→follow interpolation** is the dominant LOD: simulate 5-10% of strands (UE guide docs; TressFX follow hair), interpolate the rest — linear cost drop, no visual loss at distance.
- **Strand thinning / density scaling** for render+sim; TressFX 4.1 LOD system, TressFX 5 Continuous LOD (distance-continuous).
- **Resolution**: UE sim guides offer 4/8/16/32 points per strand — pick per screen coverage.
- **Adaptive substeps** (Small Steps): cost ∝ substeps × constraint count with 1 iteration fixed; scale substeps with measured frame budget (this is the XPBD analog of PBD iteration LOD); Frostbite-style fixed 30 Hz sim rate + interpolation is the alternative.
- Sim-on-guides + **quasi-static shortcuts**: Quaffure (arXiv 2412.10061, 2024) precomputes neural XPBD states for real-time quasi-static hair; Sag-Free Initialization (Utah, SCA/SIGGRAPH 2023) kills initial sag so low-iteration solvers hold styled shapes.

### 2.7 References

1. Müller, Heidelberger, Hennix, Ratcliff — *Position Based Dynamics*, VRIPHYS 2007 — https://matthias-research.github.io/pages/publications/posBasedDyn.pdf
2. Jakobsen — *Advanced Character Physics*, GDC 2001 (Verlet constraint relaxation)
3. Macklin, Müller, Chentanez — *XPBD: Position-Based Simulation of Compliant Constraint Dynamics*, VRST 2016 (`[MMC16]`)
4. Macklin, Müller, Chentanez — *Unified Particle Physics for Real-Time Applications*, SIGGRAPH 2014 (Flex)
5. Macklin, Storey, Lu, Terdiman, Chentanez, Jeschke, Müller — *Small Steps in Physics Simulation*, SCA 2019, DOI 10.1145/3309486.3340247 — https://mmacklin.com/smallsteps.pdf
6. Müller, Macklin, Jeschke, Chentanez, Kim — *Detailed Rigid Body Simulation with XPBD*, MIG 2020
7. Macklin et al. — *A Survey on Position Based Dynamics, 2010/2017 course notes* — https://mmacklin.com/2017-EG-CourseNotes.pdf
8. Selle, Lentine, Fedkiw — *A Mass Spring Model for Hair Simulation*, SIGGRAPH 2008 — https://www.andyselle.com/papers/9
9. Lewin — *Cloth Self Collision with Predictive Contacts*, GDC 2018 (EA Frostbite) — https://media.contentapi.ea.com/content/dam/eacom/frostbite/files/gdc2018-chrislewin-clothselfcollisionwithpredictivecontacts.pdf
10. Epic — *Hair Physics in Unreal Engine* (Niagara groom XPBD) — https://dev.epicgames.com/documentation/unreal-engine/hair-physics-in-unreal-engine---overview
11. Epic — *Chaos Cloth Demystified* (Fortnite, 2026) — https://dev.epicgames.com/community/learning/tutorials/MZeq/
12. AMD GPUOpen — *TressFX* (v4 SDF collision, v4.1 LOD, TressFX 5 UE 5.4 Continuous LOD) — https://gpuopen.com/tressfx
13. Shen et al. — *Quaffure: Real-Time Quasi-Static Neural Hair Simulation* (XPBD GPU), arXiv 2412.10061, 2024
14. Yang et al. — *Sag-Free Initialization for Strand-Based Hybrid Hair Simulation*, SIGGRAPH 2023 — https://graphics.cs.utah.edu/research/projects/sag-free-hair/sig23_sagfree-hair.pdf
15. DiffXPBD: Stuyck, Chen — arXiv 2301.01396, 2023 (differentiable XPBD; useful for inverse/fitting)

Refs 3, 4, 6 cited from verified secondary sources (CGF 2025 multiphysics survey, ACM DL); all others opened this session.
