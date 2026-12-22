# A. The VRChat community and its neighbours: what they build for interactive characters

*Report A for the MacroEngine research brief (22 Dec 2026). Engine: C++20, glTF 2.0 / VRM-style rigs, OpenXR, physics-free animation library reaching the world via IAnimationProbe. Every claim carries an inline source seen this session; [community] = forum/Reddit-grade, [unverified] = could not confirm this session.*

---

## 1. What this ecosystem is, in one paragraph

VRChat is a Unity-based social VR platform whose community has spent seven years building an enormous body of practice around making avatars feel alive: secondary motion ("PhysBones"), touchable bodies ("Contacts"/Avatar Dynamics), external tool input over OSC, a tiny but precisely budgeted set of network-synced avatar parameters, gesture and face tracking pipelines, and full-body tracking. The parts the community most cares about are all *character-animation* problems, not physics-engine problems — which is exactly why a physics-free animation engine can serve them well. The same needs show up in the neighbouring platforms (ChilloutVR, Resonite, Cluster, VRM-based tools), which mostly converge on the same feature set with different implementations.

## 2. PhysBones: VRChat's bone physics

PhysBones ("a set of components that lets you add secondary motion to objects on avatars and in worlds", replacing the older Dynamic Bone) are the single most-used avatar component. The official component reference ([PhysBones | VRChat Creation](https://creators.vrchat.com/common-components/physbones)) defines these properties, grouped:

- **Transforms:** `Root Transform` (chain root; defaults to the component's GameObject), `Ignore Transforms`, `Ignore Other PhysBones` (default on), `Endpoint Position` (adds a virtual end bone — mandatory for single-bone chains), `Multi-Child Type` (Ignore/First/Average for root objects with several chains).
- **Forces:** `Integration Type` — *Simplified* ("more stable, slower, easier") vs *Advanced* ("less stable, more reactive to impulses"); `Pull` ("amount of force used to return bones to their rest position"); `Spring` (Simplified-only wobble toward rest) or `Momentum`/`Stiffness` (Advanced-only: Stiffness in v1.1 is "ratio keeping prior orientation"); `Gravity` (positive pulls down, negative up); `Gravity Falloff` (at 1.0 gravity is fully removed at rest pose); `Immobile Type` — All Motion (default; dampens playspace + scene movement) or World (Experimental).
- **Limits:** `Limit Type` None/`Angle` (cone via `Max Angle` + Pitch/Yaw/Roll `Rotation`)/`Hinge` (pie slice)/`Polar` (sphere segment via `Max Pitch`/`Max Yaw`). The docs stress limits are "far more performant than a collider" and warn Polar costs are non-zero (keep under ~64 bones; use Angle if Max Pitch ≈ Max Yaw).
- **Collision:** `Radius` (per-bone, used for both collision and grabbing), `Allow Collision` (all / listed-only / filter), `Colliders` list; avatars may have at most **4 global colliders** (worlds: unlimited); shapes are sphere/capsule/plane (`Inside Bounds` flips a collider to a container). A 10×10×10 m bounding box caps grab/collision reach.
- **Stretch & squish:** `Stretch Motion`, `Max Stretch`/`Max Squish` (multiples of bone length).
- **Grab & pose by other players:** `Allow Grabbing`, `Allow Posing` (filterable wearer-vs-others), `Grab Movement` (0 = pull/spring toward hand, 1 = instant), `Snap To Hand` ("when a bone is grabbed it will snap to the bone grabbing it").
- **Options:** `Is Animated` (required for animations to move a chain), `Reset When Disabled`, and a `Parameter` prefix that auto-generates animator params: `_IsGrabbed` (bool), `_IsPosed` (bool), `_Angle` (float 0–1, normalized 180°), `_Stretch`, `_Squish`. Curves ("press the C button") let you override any scalar along the chain length.

Spring maths, in our own words (Simplified mode reads as an angular Verlet-style return-to-rest integrator; VRChat does not publish the exact source, so this is a behavioural sketch, not their code):

```text
per step (chain, root→leaf):
  delta = rest_rot(bone) - cur_rot(bone)
  accel = pull * delta                        # return-to-rest force
  accel += gravity * falloff(alignment_at_rest)  # gravity fades at rest by GravityFalloff
  accel += wobble_residual                     # Spring term keeps a decaying oscillation
  vel    = damp(vel + accel, dt)               # damping from spring curve
  cur_rot += vel * dt
  keep bone length fixed; clamp cur_rot into limit cone/slice (Angle|Hinge|Polar)
  stretch = |cur_len|/rest_len → _Stretch/_Squish params (grab/collision/StretchMotion-driven)
```

**Versus VRM spring bones.** The VRM 1.0 `VRMC_springBone-1.0` glTF extension ([spec README](https://github.com/vrm-c/vrm-specification/blob/master/specification/VRMC_springBone-1.0/README.md)) is explicitly Verlet: the reference implementation "does a simple physics simulation using verlet integration", per-joint params are `stiffness` ("rigidity (force to return to the initial state)"), `gravityPower`/`gravityDir`, `dragForce` ([0–1] deceleration), `hitRadius`; colliders are sphere/capsule only (spec-level; extended colliders add inside-sphere/inside-capsule/plane per the VRMC_springBone_extended_collider-1.0 doc snippet), plus a `center` node to evaluate chains relative to a body node so hair doesn't wobble with every step. It has no grabbing, no posing, no pull-vs-spring split, and no generated animator parameters — VRM's model is transport-friendly, VRChat's is interaction-rich. The VRM 0.x Unity component exposes the same knobs as `Stiffness Force`, `Gravity Power`, `Drag Force` ([VRMSpringBone](https://vrm.dev/en/univrm/springbone/univrm_secondary)). Spec repo licence not visible on the page I fetched → [licence unverified].

**Versus Unity Dynamic Bone.** Dynamic Bone ([Unity Asset Store](https://assetstore.unity.com/packages/tools/animation/dynamic-bone-16743), by Will Hong, **$20.00**) is the legacy paid asset PhysBones replaced — costlier and non-synced. Paid-store item → reading only; describe, never paste.

**Performance and ranks.** The [Avatar Performance Ranking System](https://creators.vrchat.com/avatars/avatar-performance-ranking-system) grades every avatar Excellent→Very Poor. PC limits (max to stay in rank): PhysBone components 4/8/16/32, affected transforms 16/64/128/256, colliders 4/8/16/32, and crucially a **PhysBone Collision Check Count** of 32/128/256/512 — i.e., cost scales with bones × colliders, not just bones. Mobile caps PhysBones entirely at rank Excellent (0 components), 8 components/64 transforms/16 colliders at Poor, and those are hard caps. Also ranked: contacts 8/16/24/32, constraints 100/250/300/350, bones 75/150/256/400, animators, particles, texture memory (40/75/110/150 MB PC). "Very Poor" is unbounded above Poor. Community pain is real: "There is barely any difference between a medium, good, and poor avatar, the only major difference is on the excellent ranking" ([community — Reddit, r/VRchat](https://www.reddit.com/r/VRchat/comments/1sk4rm4/vrchat_needs_a_new_avatar_performance_system)), and one feedback thread claims "the absolute majority of avatars in vrchat is currently ranked as Very Poor" ([community — VRChat feedback](https://feedback.vrchat.com/avatar-30)). Avatar download size complaints ("avatar downloading" stalling instances) are widespread [community] — the ranking system covers complexity but not transfer size, which lives on a separate size-limits page [unverified detail — page not fetched this session].

## 3. Contacts (Avatar Dynamics): touchable bodies

Contacts are the tag-matched proximity/collision system ([Contacts | VRChat Creation](https://creators.vrchat.com/common-components/contacts)). A **sender** ("Root Transform", shape, `Collision Tags`) announces a volume; a **receiver** with matching tags reacts: "for a successful collision to occur, both the sender and receiver need at least one matching pair of strings" — tags are case-sensitive, up to 16 per contact. Shapes: sphere/capsule/box, max radius 3 m / max extents 6 m. Receivers have `Allow Self`/`Allow Others`/`Local Only` filters and three receiver types: **Constant** (active while touching, best with bool), **OnEnter** (single frame, optional `Min Velocity`), **Proximity** (float 0–1 from "closest point from the surface of the sender to the center of the receiver"). Advanced parameters (opt-in, "can be expensive to calculate") expose `{param}_SenderType` (same avatar / different avatar / world / spawned item), sender velocity XYZ+magnitude, `_SenderLocalPositionXYZ`, `_PointSeparation`, `_ProximitySpeed`, per-tag bools. Up to 256 contact components with Local Only; avatar-rank-relevant contacts 8/16/24/32. Built-in tags come from the descriptor's "Standard Colliders": Head, Torso, Hands L/R, Feet L/R, Fingers L/R (Index/Middle/Ring/Little) ([Built-In Contact Tags](https://creators.vrchat.com/common-components/contacts/built-in-contact-tags)); hand/finger colliders double as global PhysBone colliders. This is how head-pats, boops and hand-holding exist at all:

```text
event probe (per receiver, per frame):
  for sender in nearby contacts where tags(sender) ∩ tags(receiver) ≠ ∅
               and (sender.owner ≠ me unless AllowSelf) and not LocalOnly-blocked:
    if shapes_overlap(sender, receiver):
      if receiver.type == OnEnter and not touched_last_frame:
        set param(receiver.param, 1.0) for one frame   # optional MinVelocity gate
      elif receiver.type == Constant:
        set param(receiver.param, 1.0)                 # resets when contact ends
      elif receiver.type == Proximity:
        d = dist(closest_point(sender.surface), receiver.center)
        set param(receiver.param, clamp01(1 - d/receiver.radius))
      write advanced params (sender velocity, sender type, point separation) if enabled
    elif receiver.type == OnEnter and touched: emit exit
```

## 4. OSC: the community's external-input bus

VRChat listens for OSC on **UDP 9000** and broadcasts to **9001** by default, changeable via `--osc=inPort:senderIP:outPort`; OSC is enabled in-game under "Action Menu → Osc → Enabled" ([OSC Overview](https://docs.vrchat.com/docs/osc-overview)). Avatar parameters map 1:1: "incoming values at the address `/avatar/parameters/name` will set the value of a matching parameter's name"; when an avatar loads, `/avatar/change` carries its ID ([OSC Avatar Parameters](https://docs.vrchat.com/docs/osc-avatar-parameters)). Per-avatar JSON configs in `%AppData%LocalLow\VRChat\VRChat\OSC\{userId}\Avatars\` select which params listen/emit, with `input.type` restricted to "Int", "Bool", or "Float" only. Input axes/buttons (`/input/Vertical`, `/input/Jump`…) and the chatbox (`/chatbox/input` string + send-immediately bool + SFX-suppress bool; 144 characters, 9 lines; `/chatbox/typing`) round out the surface ([OSC as Input Controller](https://docs.vrchat.com/docs/osc-as-input-controller)). Built-in read-only params OSC emits match the animator built-ins (below): VelocityX/Y/Z, VelocityMagnitude, AngularY, Grounded, Upright, Seated, AFK, TrackingType, VRMode, MuteSelf, Earmuffs, etc. ([Animator Parameters](https://creators.vrchat.com/avatars/animator-parameters)). The killer app is [VRCFaceTracking](https://github.com/benaclejames/VRCFaceTracking) (Apache-2.0): "OSC App to allow VRChat avatars to interact with eye and facial tracking hardware", extensible via a module registry — plus heart-rate and similar biosignal bridges [community]. Engine takeaway: a text-addressed parameter bus with discovery makes the whole third-party ecosystem possible without touching engine code.

## 5. Avatar parameters and expression menus: a 256-bit budget

Synced custom parameters fit in **"up to 256 bits"** with a fixed price list ([Animator Parameters](https://creators.vrchat.com/avatars/animator-parameters), [Expressions Menu and Controls](https://creators.vrchat.com/avatars/expression-menu-and-controls)):

| Type | Default range | Default cost | Notes |
|---|---|---|---|
| bool | True/False | 1 bit | always 1 bit |
| int | 0–255 | 8 bits | unsigned; min width 2 bits, signed option |
| float | −1.0–1.0 | 8 bits | signed fixed-point, precision 1/127 at 8 bits; unsigned option |

Total budget 256 bits (older SDKs: 128); ≤8192 params total. Params are **Saved** (survive avatar/world switches) and/or **Synced**; custom sync is "Playable" ("updates every 0.1 to 1 seconds as needed") while built-in IK params tick "every 0.1 seconds (10 updates per second)". Read-only built-ins (same source): IsLocal, Viseme (0–14), Voice, GestureLeft/Right (int 0–7: Neutral, Fist, HandOpen, FingerPoint, Victory, RockNRoll, HandGun, ThumbsUp), GestureLeft/RightWeight (0–1 analog triggers), VelocityX/Y/Z, VelocityMagnitude, AngularY, Upright, Grounded, Seated, InStation, AFK ("HMD off / End key / (some) system menus"), TrackingType (3 = head+hands, 4 = +hip, 5 = +feet, 6 = full body), VRMode, MuteSelf, Earmuffs, AvatarVersion, scaling params. Triggers are discouraged: "we don't recommend using Trigger type parameters". Menus are radial, up to **8 controls per menu**, unlimited sub-menu nesting; control types Button, Toggle, Two/Four-Axis Puppet (±1 / 0–1 floats), Radial Puppet (0–1), Sub-Menu; puppets use IK sync and keep their last value on close.

## 6. Gesture, face, eye and lip pipelines

Gestures are hand-pose layers blended by `GestureLeft/Right` (0–7) with analog `*Weight` floats driving layer blending — the pattern is "neutral layer + per-gesture override layer + weight blend", all in the FX animator. Eye/face tracking is now official: SDK 3.10.6 shipped native face tracking whose "Tracking Keys follow the Unified Expressions standard, which serves as a superset of various face tracking standards" ([Face Tracking | VRChat Creation](https://creators.vrchat.com/avatars/face-tracking), snippet; details in the [3.10.6 release notes](https://creators.vrchat.com/releases)) — ranked via Face Tracking Operations (2k/4k/8k/16k, >16k = Very Poor) and Forwarded Parameters (10/20/30/40, >40 = Very Poor) ([Performance Ranks](https://creators.vrchat.com/avatars/avatar-performance-ranking-system)). [Unified Expressions](https://docs.vrcft.io/docs/tutorial-avatars/tutorial-avatars-extras/unified-blendshapes) is VRCFT's "open source face expression standard": ~144 shapes (102 base + 42 blended, anatomically named — `JawOpen`, `EyeClosedLeft`, `BrowLowererLeft`, `MouthSmileLeft`…) built to "unify all shape and tracking standards" so one set of blendshapes works across ARKit/PerfectSync, SRanipal, FACS-based devices (no SPDX licence found on the docs page → treat as [licence unverified] for the standard's text; the VRCFT app itself is Apache-2.0). It generalises Apple's ARKit-52 blendshape set. Lip sync is audio-first: VRChat's built-in Oculus viseme generator feeds `Viseme` (int 0–14: sil, pp, ff, th, dd, kk, ch, ss, nn, rr, aa, e, ih, oh, ou — exactly 15 indices) plus a `Voice` float ([Animator Parameters](https://creators.vrchat.com/avatars/animator-parameters)); community alternatives include [uLipSync](https://github.com/hecomi/uLipSync) (MIT; "MFCC-based LipSync plug-in", Unity Job System + Burst) and its WASM port [wLipSync](https://github.com/mrxz/wLipSync) [licence unverified].

## 7. Full-body tracking

FBT runs on Lighthouse trackers (Vive/Tundra): "a maximum of eight additional trackers in addition to the headset and controllers"; a single elbow-worn tracker maps to both elbow and shoulder; calibration is trigger-based ("Calibrate FBT" quick-menu button, both triggers while looking forward), not T-pose; rigging rules demand clean Hip>Spine>Chest>Neck>Head spacing, zero roll on IK bones, forward-bending knees ([Full-Body Tracking](https://docs.vrchat.com/docs/full-body-tracking)). IK 2.0 is noted there as "a major rework to many Full Body Tracking related systems", still flagged experimental; hip-tracking/foot-lock specifics were not further verifiable this session [unverified]. The point counts the docs actually encode are the `TrackingType` values (3/4/5/6 above). Without feet trackers, locomotion is faked *legally*: "Use Auto Footstep" (default) plays procedural lower-body animation, and "Force Locomotion Animations" (default for 6-point+) can be disabled to mime walking ([Full-Body Tracking](https://docs.vrchat.com/docs/full-body-tracking)). The community's reference IK is RootMotion's **Final IK/VRIK** — paid Unity Asset Store product, reading-only [licence unverified: not fetched this session; Asset Store items are single-seat EULA] [community: near-universal assumption in avatar tooling].

## 8. Runtime costs (per avatar, per frame)

Everything the ranking system counts is a per-instance cost multiplied by room population: PhysBone components (4/8/16/32) and **collision checks** (32/128/256/512 — grab checks and collider sweeps dominate; the docs cap components at 256 transforms each, recommend splitting at ~128, note "multi-threading favors a few components", and that limits beat colliders for cheapness); contacts (8/16/24/32, plus "expensive" opt-in advanced params); constraints (100/350); animators (1/32); particles, lights, cloth (≤1, ≤200 vertices), audio, raycasts (hard cap 80). Mobile is a different planet: 0 PhysBones for Excellent, no lights/cloth/rigidbodies at all, and Medium-or-better enforced ([Performance Ranks](https://creators.vrchat.com/avatars/avatar-performance-ranking-system)). Texture memory is the only memory metric (40–150 MB PC). Sync cost is bounded by the 256-bit param budget at ~10 Hz (IK) or slower (Playable), so *state* is cheap — it is the simulation and draw cost that rank-gates avatars. Networking bandwidth itself is not in the ranking tables [unverified].

## 9. Community tooling (what the base SDK lacks)

- **VRCFury** ([github.com/VRCFury/VRCFury](https://github.com/VRCFury/VRCFury)) — non-destructive prefab/component layer ("Full Controller", toggles, fixes) applied at build time; **source-available, not OSI open source** ("VRCFury is source-available, not OSI open source", per its LICENSE.md: free personal/commercial-use options, no redistribution as stock).
- **Modular Avatar** ([bdunderscore/modular-avatar](https://github.com/bdunderscore/modular-avatar)) — MIT; "a suite of non-destructive tools for modularizing your avatars" (armature/outfit merging, animator merging) — solves SDK3's everything-in-one-controller problem.
- **Gesture Manager** ([BlackStartx/VRC-Gesture-Manager](https://github.com/BlackStartx/VRC-Gesture-Manager)) — MIT; in-Unity avatar animator preview/testing without launching VRChat.
- **AV3 Emulator** ([lyuma/Av3Emulator](https://github.com/lyuma/Av3Emulator)) — MIT; "Emulator for VRChat's Avatars 3.0 system, built on the Unity PlayableGraph API", incl. gesture-weight sliders — the reference test harness for parameter/menu behaviour.
- **Poiyomi Toon Shader** ([poiyomi/PoiyomiToonShader](https://github.com/poiyomi/PoiyomiToonShader)) — MIT on the free GitHub edition (paid tiers sold separately [unverified]); toon/lock-in shader with contact/physbone-driven shader features ("Write to Shaders" expects `VRC_CONTACT_DECLARE` blocks, per the [Contacts docs](https://creators.vrchat.com/common-components/contacts)).
- **GoGo Loco** ([gogoloco.net](https://gogoloco.net)) — Franada's locomotion prefab ("sit/laydown anywhere", playspace adjustment, game-specific moves; PC/Android/iOS; auto-install via VRCFury); **custom licence agreement, not OSI** [licence: site links to its own terms].
- **d4rkAvatarOptimizer** ([d4rkc0d3r/d4rkAvatarOptimizer](https://github.com/d4rkc0d3r/d4rkAvatarOptimizer)) — MIT; mesh/material merging and profiling to push avatars down a rank.
- **SPS / interaction frameworks** — an avatar-interaction prefab family circulated in community stores; I could not verify the acronym or licence this session [unverified] — treat as paid-store, reading-only.

Pattern: every tool patches a gap in the official SDK — no non-destructive layering, no in-editor emulator, no rank-aware optimizer, no locomotion animation pack.

## 10. Social details players actually notice

The platform exposes social state as parameters, and creators wire it into animation: `AFK` (bool) triggers idle poses when the HMD comes off; `Seated`/`InStation` (stations = world seats/pose anchors) drive sit poses via the seated state; `MuteSelf` and `Earmuffs` have facial/animation reactions ([Animator Parameters](https://creators.vrchat.com/avatars/animator-parameters)). Physical sociability is Contacts + PhysBones: anyone's hand/finger standard colliders can grab your hair (if `Allow Grabbing`), pat your head (Head tag receiver), or push your skirt (colliders + `Push Out`-style responses happen through PhysBone colliders; a literal "Push Out" property was not on the current docs page [unverified — older feature]). Eye contact comes from the LookAt/eye-tracking stack rather than player intent. Personal-space bubbles and mirror rendering behaviour matter to players but were not verifiable from official docs this session [community memory only].

## 11. Neighbours, compact

- **ChilloutVR** — closed-source Unity social platform by Alpha Blend Interactive; [unverified].
- **Resonite (ex-NeosVR)** — closed platform focused on user-built interactive gadgets; [unverified].
- **Cluster (JP)** — Japanese Unity social/metaverse platform; [unverified].
- **VRM ecosystem** — the open glTF 2.0-based avatar standard ([vrm.dev](https://vrm.dev/en/univrm/springbone/univrm_secondary); spec at [vrm-c/vrm-specification](https://github.com/vrm-c/vrm-specification)) with `VRMC_springBone-1.0` Verlet springs (above) and MToon materials; spec repo licence not visible in the fetched page [licence unverified].
- **VSeeFace** — closed/free PC face-tracking-to-VRM app ([VSeeFaceReleases](https://github.com/emilianavt/VSeeFaceReleases), no licence shown); SDK experiments exist ([VSeeFaceSDK](https://github.com/emilianavt/VSeeFaceSDK), no licence).
- **Warudo / VNyan** — VTuber anime-style "avatar as rig" programs with their own physics approximations; VNyan has community PhysBone clones ("A close approximation of VRChat PhysBones… pull, spring, stiffness, gravity" — [alienware377/VNyan-PhysBones-JigglePhysics](https://github.com/alienware377/VNyan-PhysBones-JigglePhysics), licence [licence unverified]); both closed-source [unverified].

## 12. What an engine should offer natively (MacroEngine)

For an engine with no physics dependency, glTF/VRM rigs and an `IAnimationProbe` ray/sphere-cast escape hatch:

1. **PhysBone-equivalent chain solver as a first-class animation feature** — Verlet/simplified+advanced modes, pull/spring/stiffness/gravity/falloff per chain with per-chain curves, analytic limit cones (Angle/Hinge/Polar) *instead of* physics colliders; collisions resolve against `IAnimationProbe` sphere casts plus avatar-authoring colliders (capsule bones, hands/fingers auto-tagged). Grab/pose by remote users must be a simulation input, with `IsGrabbed/IsPosed/Angle/Stretch/Squish` emitted as parameters exactly like VRChat's generated params ([PhysBones docs](https://creators.vrchat.com/common-components/physbones)).
2. **A contact/sender-receiver layer in the animation domain** — tag-matched volumes (sphere/capsule/box), Constant/OnEnter/Proximity receiver types, self/other filters, and velocity/point-separation metadata, feeding AnimGraph parameters (Section 3). This costs far less inside the animation library than a physics engine.
3. **The 256-bit sync budget as an API** — typed parameters with bit-width/signedness options, Saved/Synced flags, quantisation (1-bit bools, 8-bit fixed-point floats) and documented tick rates (~10 Hz IK, 0.1–1 s Playable) so networking cost is visible at authoring time ([Animator Parameters](https://creators.vrchat.com/avatars/animator-parameters)).
4. **A text-addressed OSC/parameter bus** with discovery and in/out ports, plus a chatbox-style API — it is what makes VRCFaceTracking-class tools possible without engine code ([OSC Overview](https://docs.vrchat.com/docs/osc-overview)).
5. **Face/viseme pipeline**: 15-viseme audio lip sync, gesture-weight blending layers, and adoption of Unified Expressions (~144 anatomical shapes) as the morph-target naming convention, with a documented cost metric like Face Tracking Operations ([Unified Expressions](https://docs.vrcft.io/docs/tutorial-avatars/tutorial-avatars-extras/unified-blendshapes)).
6. **Tracking-type-aware fallbacks** (`TrackingType` 3/4/5/6): procedural footstep/leg animation when feet are untracked, seated/station states, AFK states — all as AnimGraph states driven by built-in parameters ([Full-Body Tracking](https://docs.vrchat.com/docs/full-body-tracking)).
7. **A performance grading system in the engine**, not as an afterthought: rank avatars by the same axes (transforms simulated, collision checks, contacts, constraints, texture memory) because community trust is built on legible budgets ([Performance Ranks](https://creators.vrchat.com/avatars/avatar-performance-ranking-system)).

## Sources

- [PhysBones | VRChat Creation](https://creators.vrchat.com/common-components/physbones)
- [Avatar Performance Ranking System](https://creators.vrchat.com/avatars/avatar-performance-ranking-system)
- [Contacts | VRChat Creation](https://creators.vrchat.com/common-components/contacts) · [Built-In Contact Tags](https://creators.vrchat.com/common-components/contacts/built-in-contact-tags)
- [Animator Parameters | VRChat Creation](https://creators.vrchat.com/avatars/animator-parameters) · [Expressions Menu and Controls](https://creators.vrchat.com/avatars/expression-menu-and-controls)
- [OSC Overview](https://docs.vrchat.com/docs/osc-overview) · [OSC Avatar Parameters](https://docs.vrchat.com/docs/osc-avatar-parameters) · [OSC as Input Controller](https://docs.vrchat.com/docs/osc-as-input-controller)
- [VRMC_springBone-1.0 spec](https://github.com/vrm-c/vrm-specification/blob/master/specification/VRMC_springBone-1.0/README.md) · [VRMSpringBone (vrm.dev)](https://vrm.dev/en/univrm/springbone/univrm_secondary)
- [VRCFaceTracking (Apache-2.0)](https://github.com/benaclejames/VRCFaceTracking) · [Unified Expressions (VRCFT docs)](https://docs.vrcft.io/docs/tutorial-avatars/tutorial-avatars-extras/unified-blendshapes) · [Face Tracking | VRChat Creation](https://creators.vrchat.com/avatars/face-tracking)
- [Full-Body Tracking (VRChat docs)](https://docs.vrchat.com/docs/full-body-tracking)
- [uLipSync (MIT)](https://github.com/hecomi/uLipSync) · [wLipSync](https://github.com/mrxz/wLipSync)
- [VRCFury](https://github.com/VRCFury/VRCFury) · [Modular Avatar (MIT)](https://github.com/bdunderscore/modular-avatar) · [Gesture Manager (MIT)](https://github.com/BlackStartx/VRC-Gesture-Manager) · [Av3Emulator (MIT)](https://github.com/lyuma/Av3Emulator) · [Poiyomi Toon Shader (MIT)](https://github.com/poiyomi/PoiyomiToonShader) · [GoGo Loco](https://gogoloco.net) · [d4rkAvatarOptimizer (MIT)](https://github.com/d4rkc0d3r/d4rkAvatarOptimizer)
- [Dynamic Bone (Asset Store, $20)](https://assetstore.unity.com/packages/tools/animation/dynamic-bone-16743)
- [community: r/VRchat ranking thread](https://www.reddit.com/r/VRchat/comments/1sk4rm4/vrchat_needs_a_new_avatar_performance_system) · [community: VRChat feedback](https://feedback.vrchat.com/avatar-30)
- [VNyan PhysBones clone](https://github.com/alienware377/VNyan-PhysBones-JigglePhysics) · [VSeeFaceReleases](https://github.com/emilianavt/VSeeFaceReleases)
