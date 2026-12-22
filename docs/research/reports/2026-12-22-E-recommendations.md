# E. Recommendations for MacroEngine: the top ten things to build

*Report E for the MacroEngine research brief (22 Dec 2026). It ranks the findings of reports A–D into ten work items. Ranking method: (1) how much players on an OpenXR social platform would notice it, (2) engineering cost against the engine's performance-per-watt priority, (3) fit with the existing animation library, (4) licence cleanliness under the permissive-only rule. Items marked **[probe]** need new `IAnimationProbe` queries (the animation library itself stays physics-free); items marked **[engine]** need game-side systems outside the animation library. Each item lists its best references with their licences as found during research.*

| # | Work item | Builds on | New interfaces | Cost class |
|---|---|---|---|---|
| 1 | Predictive walk cycle (stairs / uneven ground) | AnimGraph, FootPlacement | probe batched rays | medium |
| 2 | Inertialization transitions + foot lock | AnimGraph layers | none | trivial |
| 3 | Avatar sync protocol (IK-target snapshots) | BodyIK, params (#4) | [engine] netcode | medium |
| 4 | Parameter system + OSC bus | AnimGraph params | none | small |
| 5 | Contacts (senders / receivers) | #4 | probe overlap query | small |
| 6 | Face / viseme / eye pipeline | Gaze, morphs | audio module | medium |
| 7 | PhysBone-grade spring bones | SpringBones | probe sphere casts | medium |
| 8 | Tracking-type fallbacks (seated / AFK / FBT) | AnimGraph, BodyIK | none | small |
| 9 | World-interaction pack (grips, doors, leaning) | Reach, HandOnWall, Sit | probe hinge + AABB | medium |
| 10 | Two-avatar interaction kit | #2, #3, #5 | probe overlap | large |

## 1. Predictive walk cycle for stairs and uneven ground

**What.** The report B pipeline: extrapolate the walking path 0.5–1.0 s ahead with Holden's exact critically damped spring (half-life parameterisation, closed-form sampling — no stepping through intermediate frames, from the "Spring-It-On" post); cast ray whiskers at predicted footfall phases to classify stair-up / stair-down / slope / ledge / gap; plan footfalls snapped to tread centres with stride scaled so steps land on treads; drive the graph through Unreal-style pose warping (StrideScale = locomotion speed ÷ clip root-motion speed, warped on thigh/IK-foot bones with a pelvis spring solver) and motion-warp windows for the first and last steps; inertialization (item 2) cleans the transitions.

**Why players care.** Reactive foot IK visibly fails exactly where a VR social platform's players spend time: stairs, kerbs, uneven floors. Late steps, a floaty pelvis and sliding feet are the most-cited "aliveness" tells after faces (Rosen's GDC 2014 bootcamp frames this; TLOU2's GDC 2021 motion-matching talk is the shipped AAA proof). In VR the player's own body is also the camera, so a believable stride sells presence directly.

**Expected cost.** Reactive baseline stays two down-casts per frame (existing FootPlacement). The predictive layer adds roughly 6–12 rays per *stride event* (cacheable per planned footfall; re-probe only when a sample's plan position moves), 2–4 forward step-height rays, plus a few dozen spring evaluations — flops, not milliseconds. Warping touches pelvis + thigh/foot bones per leg. This is orders of magnitude cheaper than a motion-matching database search, which matters for the engine's perf-per-watt priority. **[probe]**: batched ray queries with normals, feature IDs and a "no hit within distance" result; sphere casts for foot-width ground finding.

**Builds on.** AnimGraph phase-synchronised blend spaces as clip source; FootPlacement (upgrade: planned-foothold override, plan-driven pelvis height, inertialized toe lock); BodyIK.

**Risks.** Tuning constants (riser height, hysteresis windows, classification thresholds) per level scale; VR locomotion must predict the root-relative path, not the camera ray, or head bob injects noise; first/last-step edge cases; turning on stairs.

**References.** Holden, [Spring-It-On](https://theorangeduck.com/page/spring-roll-call) (blog, ideas free); [Holden, IK & Foot Locking](https://theorangeduck.com/page/inverse-kinematics-foot-locking); Epic's [Motion Warping](https://dev.epicgames.com/documentation/unreal-engine/motion-warping-in-unreal-engine?lang=en-US), [Pose Warping](https://dev.epicgames.com/documentation/unreal-engine/pose-warping-in-unreal-engine?lang=en-US), [Distance Matching](https://dev.epicgames.com/documentation/unreal-engine/distance-matching-in-unreal-engine?lang=en-US) docs (EULA — ideas only); Rosen's [GDC 2014 slides](https://media.gdcvault.com/GDC2014/Presentations/Rosen_David_Animation_Bootcamp_An.pdf); Bollo's [inertialization talk](https://www.gdcvault.com/play/1025331/Inertialization-High-Performance-Animation-Transitions); permissive code to learn from: [JLPM22/MotionMatching](https://github.com/JLPM22/MotionMatching) and [MxM](https://github.com/Frost-Blade-Studios/Motion-Matching-for-Unity) (both MIT).

## 2. Inertialization as the graph's transition and correction layer

**What.** Replace cross-fades everywhere: at a transition, capture the pose offset (position *and* velocity) between outgoing and incoming streams, evaluate only the incoming stream, and decay the offset to zero exponentially (spring decay with a shared half-life per bone group, per Holden's write-up of Bollo's GDC 2018 technique). Reuse the same primitive for: toe locking without foot slide, bump reactions (item 10), grip and hand-hold blending, and re-planning corrections when a planned foothold disappears.

**Why players care.** Transition popping, foot sliding and snapped reactions are the three ugliest animation artifacts in any social avatar; this one technique fixes all three. It is the shipped AAA solution (Gears of War 4) and it is a common mis-citation trap — the talk is *not* Ghost of Tsushima.

**Expected cost.** A handful of flops per bone; and unlike a cross-fade it evaluates *one* animation stream instead of two, so it is a net win per transition. No probe calls, no new engine interfaces, pure core-library maths.

**Builds on.** The AnimGraph's layered additive/override system and bone masks (offset application respects existing masks); FootPlacement for foot locking.

**Risks.** Offset capture needs good velocity estimation at transition points; long-lived offsets look rubbery — clamp the offset magnitude and force re-capture on large plan changes.

**References.** [Inertialization GDC vault page](https://www.gdcvault.com/play/1025331/Inertialization-High-Performance-Animation-Transitions) [video]; the spring-decay variant with exact code-level maths in [Spring-It-On](https://theorangeduck.com/page/spring-roll-call); Epic's [blend-nodes doc](https://dev.epicgames.com/documentation/unreal-engine/animation-blueprint-blend-nodes-in-unreal-engine?lang=en-US). GDC/Unreal material is reading-only (free-to-read ideas); the maths is fully described in the free blog post, so implementation needs no licensed code.

## 3. Avatar networking: IK-target snapshots

**What.** Send tracking inputs, not poses: root position (origin-relative, quantised ~2 mm) + smallest-three quaternion (29 bits), head/jaw/left/right hand targets (6-point tracking adds hip and feet), bounded velocity, and the bit-packed parameter block of item 4. Each client re-runs its own IK and animator — the payload is rig-independent, which is what makes arbitrary glTF/VRM skins shareable (VRChat's architecture, corroborated by its TrackingType taxonomy and its 10 Hz IK-sync / 0.1–1 s Playable parameter modes). Interpolate with a buffer of ≥3× send interval, slerp rotations, skip lost snapshots; distance-tiered send rates (e.g. 10 / 5 / 1 Hz) targeting ≈150 kb/s upstream at 45 visible avatars.

**Why players care.** Without this nothing social exists; with it, 45-avatar rooms fit typical home upstreams and remote avatars stay smooth.

**Expected cost.** ≈124 bytes per avatar snapshot (estimate from the report D bit layout) → ≈1 kB/s/avatar at 10 Hz; encode/decode is trivial bit-packing. The real CPU cost is 45 remote IK solves plus blendshape application — budget that, not the encoder. **[engine]**: networking sits outside the physics-free animation library; the library exposes a deterministic `IKTargetSet` sampler and a pose-application API shared by local tracking and remote snapshots.

**Builds on.** BodyIK (must run identically for local and remote targets), item 4 parameters, item 6 face channel.

**Risks.** Hand jitter at low tier rates (interp tuning); authority for grabbed bones (item 10); cross-platform determinism of the IK solve.

**References.** Fiedler's [Snapshot Compression](https://gafferongames.com/post/snapshot_compression/) and [Snapshot Interpolation](https://gafferongames.com/post/snapshot_interpolation/) (free-to-read articles, no open licence — own code only); VRChat's [Animator Parameters](https://creators.vrchat.com/avatars/animator-parameters); Meta's [Avatars networking doc](https://developers.meta.com/vr/documentation/unity/meta-avatars-networking/) (proprietary SDK — reading only); Ford's [Overwatch netcode talk](https://www.gdcvault.com/play/1024001/-Overwatch-Gameplay-Architecture-and) [video].

## 4. Avatar parameter system + OSC bus

**What.** Typed avatar parameters (bool / int / float with explicit bit widths, Saved / Synced / local-only flags, fixed serialisation order, a 256-bit sync budget enforced at authoring time), radial expression menus (≤8 controls, sub-menus), and a text-addressed OSC bus with discovery (`/avatar/parameters/Name`, configurable in/out ports, per-avatar JSON config, chatbox-style API).

**Why players care.** This substrate is what the entire VRChat tool ecosystem rides on — face-tracking apps, heart-rate bridges, chat tools — without any engine code. Making the sync cost visible at authoring time (bits per parameter, tick rate per sync mode) prevents "Very Poor" surprises before they reach users.

**Expected cost.** Trivial CPU; bandwidth bounded by design (≤256 bits at ≤10 Hz ≈ ≤320 B/s per avatar). No probe calls.

**Builds on.** AnimGraph parameters; feeds items 3, 5, 7.

**Risks.** The parameter API is a public contract — freeze it carefully. OSC servers need rate limiting and address validation; VRChat documents none, so design ours defensively.

**References.** VRChat's [Animator Parameters](https://creators.vrchat.com/avatars/animator-parameters), [Expressions Menu](https://creators.vrchat.com/avatars/expression-menu-and-controls), [OSC docs](https://docs.vrchat.com/docs/osc-overview); the in-editor testing-harness pattern from [Av3Emulator](https://github.com/lyuma/Av3Emulator) (MIT — usable).

## 5. Contacts: tag-matched senders and receivers

**What.** Sphere/capsule/box volumes on avatars with case-sensitive string tags; receivers with matching tags write AnimGraph parameters via Constant / OnEnter / Proximity modes, with opt-in metadata (sender velocity, sender type, point separation). A standard collider set is auto-generated from the rig (head, torso, hands, feet, fingers) so every avatar is touchable without authoring.

**Why players care.** Head pats, boops, hand-on-shoulder — the micro-gestures VR social play runs on — are exactly this system, and it also feeds grabbing (item 7) and two-avatar interactions (item 10).

**Expected cost.** Shape-vs-shape tests are cheap; the cost driver is volume count × pair count, so cap components per avatar (VRChat ranks gate contacts at 8/16/24/32 and allow 256 local-only) and distance-prefilter pairs by bounding sphere before testing. **[probe]**: overlap/sphere queries returning hit pairs and relative velocity.

**Builds on.** Item 4 parameters (receivers are parameter writers).

**Risks.** O(pairs) growth in crowded rooms — the prefilter and caps are not optional; tag taxonomy needs discipline or interactions fragment.

**References.** VRChat's [Contacts docs](https://creators.vrchat.com/common-components/contacts) and [built-in tags](https://creators.vrchat.com/common-components/contacts/built-in-contact-tags); Unity XRI attach docs for the interaction-object side (EULA — ideas only).

## 6. Face, viseme and eye pipeline

**What.** Audio→viseme driving of glTF morphs (the 15-index set sil/pp/ff/th/dd/kk/ch/ss/nn/rr/aa/e/ih/oh/ou plus a Voice volume float, generated locally from the voice stream — never synced as parameters), Unified Expressions (~144 anatomical shapes, superset of ARKit-52 and SRanipal) as the morph-target naming convention, gesture-weight layers (the GestureLeft/Right int + analog weight pattern), and eye look / eyelid data on a separate lossy, distance-tiered channel (the 102-byte, one-byte-per-expression quantised blob is a proven wire shape).

**Why players care.** Faces are the strongest presence signal in VR; our Gaze system already covers eye behaviour, but it needs the input side (visemes, tracking data) and a morph naming convention that makes third-party trackers work without engine code.

**Expected cost.** MFCC-style audio analysis is small and job-friendly ([uLipSync](https://github.com/hecomi/uLipSync), MIT, demonstrates it scales); ~102 blendshape weight updates per frame; the remote channel is ~102 bytes at 10 Hz to near avatars only. No probe calls; a small audio-analysis module interface instead.

**Builds on.** Gaze (saccades, pursuit, vergence, blinks), glTF morph targets, item 4 parameters, item 3's distance tiers.

**Risks.** Performance on the web/mobile builds — tier audio-analysis sample rate; blendshape naming churn; viseme-to-morph authoring quality.

**References.** VRChat's [Face Tracking](https://creators.vrchat.com/avatars/face-tracking) and [OSC face format](https://creators.vrchat.com/avatars/face-tracking/osc) docs; [VRCFaceTracking](https://github.com/benaclejames/VRCFaceTracking) (Apache-2.0 — the one directly reusable codebase in this area); [uLipSync](https://github.com/hecomi/uLipSync) (MIT); [Unified Expressions](https://docs.vrcft.io/docs/tutorial-avatars/tutorial-avatars-extras/unified-blendshapes).

## 7. PhysBone-grade spring bones

**What.** Upgrade the existing Verlet SpringBones to the PhysBone feature set: per-chain pull, spring-or-momentum/stiffness, gravity with falloff; analytic limit cones (angle/hinge/polar) *instead of* colliders (VRChat's docs stress limits are far cheaper than colliders); collision against avatar standard colliders and world via probe sphere casts; grab and pose by remote users (external anchor target, snap-to-hand, per-client grab state that must be networked explicitly); auto-generated `IsGrabbed/IsPosed/Angle/Stretch/Squish` parameters.

**Why players care.** Touchable, grabbable hair, tails and skirts are core VR social play; grab state is the line between decoration and interaction.

**Expected cost.** Verlet chains are O(bones); VRChat's rank data shows collision-check count (32–512 range per avatar) is the cost driver — so limit-cones-first, per-avatar caps, and grab adds one anchor per grabbed chain. **[probe]**: sphere casts plus an avatar/world collider registry.

**Builds on.** SpringBones (already Verlet with capsule collisions), items 4 and 5.

**Risks.** Networking grab state (VRChat's lesson: release/grab transitions are per-client unless explicitly networked); stability at large dt; limit authoring UX.

**References.** VRM's [VRMC_springBone-1.0 spec](https://github.com/vrm-c/vrm-specification/blob/master/specification/VRMC_springBone-1.0/README.md) (spec text; repo licence unverified — implement from scratch, which we already have); VRChat's [PhysBones docs](https://creators.vrchat.com/common-components/physbones); Dynamic Bone (paid asset) and the VNyan clone ([licence unverified]) — reading only.

## 8. Tracking-type fallbacks: seated, AFK, auto-footstep, FBT

**What.** Parameterise the AnimGraph on a TrackingType state (3 = head+hands, 4 = +hip, 5 = +feet, 6 = full body): procedural lower-body locomotion when feet are untracked (auto-footstep), foot-locked stepping when they are tracked, seated/station states with per-seat IK, an AFK pose driven by HMD-off, hip-follow-yaw (already in BodyIK).

**Why players care.** Our player base spans desktop controllers, headset + two hands, and (planned) full-body trackers; the avatar must degrade gracefully or every non-FBT user looks broken. This is mostly state-machine work on systems that already exist.

**Expected cost.** No new probe calls (FootPlacement's rays already exist); trivial state memory. The cheapest item on the list.

**Builds on.** AnimGraph, BodyIK, FootPlacement, item 4 parameters (AFK, Seated, InStation built-ins).

**Risks.** Seated posture coverage per seat type; FBT calibration UX (VRChat's trigger-based calibration is the reference; do not require T-pose); elbow/shoulder heuristics without trackers.

**References.** VRChat's [Full-Body Tracking docs](https://docs.vrchat.com/docs/full-body-tracking) and TrackingType semantics in [Animator Parameters](https://creators.vrchat.com/avatars/animator-parameters); Final IK's VRIK as the community reference solver (paid asset — reading only).

## 9. World-interaction pack: grip selection, doors, leaning

**What.** (a) Grip selection: rank a small pre-authored pose set per object class — power grip vs precision pinch chosen by object size/shape (Napier's taxonomy; Resonite ships the user-facing palm/pinch split) — wrist-pose IK pickup with finger masks retargeted through the VRM hand map. (b) Doors: grab the handle, drive the door angle analytically from hand drag around the hinge axis (the engine never reads a physics joint), switch to a canned push animation when the wrist pose diverges. (c) Leaning: the HandOnWall rail variant — rail-height probe, normal gating, forearm support cast, hip lean bias.

**Why players care.** Object interaction is what makes worlds worth revisiting; grip selection avoids the "clamp claw" look that betrays mugs, doors and handles alike.

**Expected cost.** Grip selection is one-shot (1 overlap + 2 casts); doors 2–3 casts/frame while held; leaning 2–4 casts/frame in contact; 4–6 bones per hand interaction. **[probe]**: overlap AABB query, interactable hinge/DOF query (axis, origin, limits, handle pose), closest-point.

**Builds on.** Reach, HandOnWall, Sit, FootPlacement lean bias, item 5 contacts for grab detection.

**Risks.** Authoring burden of grip pose sets per asset class; the IK-to-animation switch heuristic for doors; interpenetration without physics — probe shell checks required.

**References.** Unity [XR Grab Interactable](https://docs.unity3d.com/Packages/com.unity.xr.interaction.toolkit@2.6/manual/xr-grab-interactable.html) docs (EULA — ideas only); [Resonite Grabbing wiki](https://wiki.resonite.com/Grabbing); [Cluster Grabbable Item](https://docs.cluster.mu/creatorkit/en/item-components/grabbable-item); Napier 1956 (paper); [DeepMimic](https://github.com/xbpeng/DeepMimic) (MIT) if physics-assisted grasping is ever wanted.

## 10. Two-avatar interaction kit: bump reactions, hand-holding, hugs

**What.** Ship in this order: (a) *Bump reactions* — a contacts event with relative velocity injects an impulse-scaled pose offset on a full-body additive layer, decayed inertially; no physics dependency. (b) *Hand-holding* — one shared soft coupling point between two hands, leader-authoritative, tension guard, clasp pose through Reach with an arm+clavicle bone mask; pull = leader drives the shared target, follower leans. (c) *Hugs* — yaw-facing constraint + multi-target arm IK + probe sphere-cast shell. Sync = coupling descriptors (type, roles, attach targets, grip pose id, tension state) + SetOwner-style authority with hysteresis handoff; grab/release transitions must be networked explicitly, never local-only (VRChat's documented lesson).

**Why players care.** Presence in VR social is *touching*: bump feedback and hand-holding are the community features asked for most ([community evidence: hand-hold object pattern](https://www.reddit.com/r/VRchat/comments/1naafua/holding_hands/)), and bump reactions are the cheapest "I was touched" feedback possible.

**Expected cost.** Bump reactions are event-only (1–2 casts); hand-holding touches 2–6 bones per pair with 0–1 casts/frame; hug setup 4–8 casts plus ~1/frame shell; the sync descriptor is tens of bytes on the item 3 channel. **[probe]**: overlap/sphere queries (shared with item 5).

**Builds on.** Items 2, 3, 5; Reach; FootPlacement lean; Gaze for coordinated eye contact.

**Risks.** Authority handoff edge cases (owner leaves mid-hold); avatar-avatar overlap resolution without physics (probe shell); scope creep — do not attempt Euphoria-style full active ragdoll: it is proprietary and needs a physics dependency the animation library must not have.

**References.** VRChat's [Object Ownership](https://creators.vrchat.com/worlds/udon/networking/ownership) and [PhysBones](https://creators.vrchat.com/common-components/physbones) docs; Bollo's inertialization talk; leader/follower compliance literature ([COLA, arXiv 2510.14293](https://arxiv.org/abs/2510.14293) — ideas); Resonite [Grabbing wiki](https://wiki.resonite.com/Grabbing); Gambetta's lag-compensation series for the "don't rewind persistent contacts" rule.

## New engine interfaces this implies (consolidated)

`IAnimationProbe` additions, none of which reintroduce a physics dependency into the animation library: (1) **batched ray casts** — one call, N rays, returning hit position, surface normal, a feature ID, and an explicit "no hit within distance" result (items 1, 9); (2) **sphere/swept casts** with radius (items 1, 7, 9, 10); (3) **overlap queries** against avatar and world volumes returning pairs plus relative velocity (items 5, 9, 10); (4) **interactable queries** — hinge axis/origin/limits and handle poses (item 9); (5) a **standard avatar collider registry** (head/torso/hands/feet/finger capsules with contact tags) so contacts and spring-bone collisions resolve inside the animation domain. Engine-side (outside the animation library): the snapshot networking transport of item 3, the OSC socket of item 4, and the voice-capture module feeding item 6.

## What we deliberately do *not* build

Neural locomotion controllers (PFNN, Learned Motion Matching): performance-per-watt favours springs + blend spaces, and the reference codebases are unlicensed or non-commercial (AI4Animation has no licence file; LAFAN1 data is CC BY-NC-ND — reading only). Euphoria-style full active ragdoll: proprietary and physics-dependent. Full-pose streaming over the network: strictly dominated by IK-target snapshots for rig-independent avatars. VRCFury-style non-destructive build tooling: valuable, but source-available-not-OSI and outside the animation library's scope — model the *idea* (build-time composition) if we ever add an avatar-pipeline layer.
