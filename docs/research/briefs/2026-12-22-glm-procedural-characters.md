# Research brief for GLM (22 Dec 2026): interactive / procedural characters (VRChat community and similar) and predictive locomotion

This brief is self-contained: it assumes you know nothing about the project. Read it all before starting.

## Your job

You are doing **research only**. Do not write engine code and do not open pull requests. Deliver **one markdown report
per section (A-E)**, each under about 3,000 words. Every report should contain:
- concrete techniques, with the maths or pseudo-code needed to implement them (not just names);
- what each costs at run time (per character per frame: ray casts, bones touched, milliseconds where sources say);
- what applies to our engine (described below) and what does not, and why;
- a list of sources with links (papers, talks, docs, repositories, forum / Discord write-ups, videos with timestamps);
- a licence note for every codebase or asset you mention.

**Licence rule.** We may only take code from permissive licences (MIT, BSD, zlib, Apache-2.0, public domain / CC0).
GPL, LGPL, "no derivatives", non-commercial, paid-asset-store and unlicensed code is **reading only**: say so next to
it, and never paste its code into your reports. Describe the idea in your own words instead. Avatars, models and
animations are assets with their own licences: note them, never copy them.

If a claim comes from a forum post or a video rather than documentation or a paper, say so. If you could not verify
something, say so instead of guessing.

## Context: the engine

- **MacroEngine** is a C++20 game engine written from scratch (Windows, macOS, Linux, web). Priorities: performance
  per watt first, learnability second (a competent programmer should understand a subsystem in an afternoon).
- It is modular: animation lives in a small core library with no physics dependency. The animation code reaches the
  world only through an interface the game implements, `IAnimationProbe` (ray casts / sphere casts against the level).
- Characters are **glTF 2.0** models (skins, morph targets, VRM-style humanoid rigs). Units are metres and radians.
- VR uses **OpenXR** (headset + two controllers; hand tracking and full-body trackers are planned).

What the animation library already has (so you can focus on what is missing or better):
- **AnimGraph**: clips, 1D / 2D blend spaces (phase-synchronised), state machines, layered additive / override with
  bone masks (like Unreal's AnimGraph / Unity's Animator).
- **Retargeting** between humanoids of different proportions and bone names (Mixamo -> VRM style).
- **BodyIk**: full-body IK for a VR avatar from head + two hands (hips follow head yaw past a dead zone, spine shares
  head rotation, feet stay planted and step when the hips have moved too far, crouching).
- **Procedural** behaviours after the graph: FootPlacement (a ray down per foot, pelvis drops to the lower foot,
  two-bone leg IK, foot tilted to the ground normal), HandOnWall, Reach, Sit, Gaze (saccades, smooth pursuit,
  vergence, blinks, lids follow eyes), Breathing.
- **SpringBones**: Verlet chains for hair / skirts / tails with capsule collisions (VRM spring-bone style).
- **XPBD** cloth and hair on the GPU; face blendshapes (glTF morph targets) with a viseme driver planned.

## A. The VRChat community and its neighbours: what they build for interactive characters

Survey VRChat (and ChilloutVR, Resonite / NeosVR, Cluster, VRM / VSeeFace / Warudo / VNyan for VTubers, Unity
avatar tooling). For each system: what it does, how it works underneath, what creators love and complain about, and
what an engine should offer natively. At least:
- **PhysBones** (VRChat's bone physics): parameters (pull, spring, stiffness, gravity, immobile, limits, grab / pose
  by other players, collision), how it differs from VRM spring bones and Dynamic Bone; performance ranks and limits.
- **Contacts** (senders / receivers between avatars: head pats, boops, hand-holding), **OSC** (external programs
  driving avatar parameters: face tracking apps, heart-rate monitors, chat boxes), **Avatar Parameters / Expression
  menus**, synced vs local parameters and the bandwidth budget for syncing them over the network.
- **Gesture systems** (hand-pose driven expressions), **eye tracking / face tracking** pipelines (VRCFaceTracking,
  unified expressions, the blendshape standards: ARKit 52, SRanipal, Unified Expressions), **lip sync** (visemes from
  audio: Oculus Lipsync and alternatives).
- **Full-body tracking tricks**: how VRChat's IK 2.0 solves 3-point / 6-point / 10-point setups, calibration, "lock
  feet", seated play, how people fake legs with 3-point tracking, Final IK's VRIK as reference.
- **Community tooling**: VRCFury, Modular Avatar, Gesture Manager, AV3Emulator, PoiyomiToon (shader), "GoGo Loco"
  locomotion, "SPS" / interaction systems, avatar performance ranking tools. What problems do these solve that the
  base platform does not?
- **Social / interaction details** players notice: personal space, mirror behaviour, eye contact, idle animations,
  AFK detection, "stations" (seats, poses), grabbing other avatars' bones.

## B. Predictive locomotion: walking up and down stairs and uneven ground

Our next feature is a **predictive walk cycle**: extrapolate the character's walking path into the near future, cast
**ray whiskers** along that path to read how the terrain changes ahead (steps, stairs, slopes, gaps, kerbs), and plan
foot placement, stride length, step timing and body height *before* reaching the change, so the character walks up
and down stairs believably instead of reacting late.
Research:
- How shipped games do it: e.g. Rain World / Overgrowth / Spore-style procedural walkers, Unity "Mecanim foot IK +
  stride warping", Unreal's Motion Warping / Stride Warping / Foot Placement (Lyra / Motion Matching samples), "Inertialization",
  Assassin's Creed / The Last of Us stairs handling, David Rosen's "Animation Bootcamp" GDC talk, motion matching with
  trajectory prediction (Clavet / Ubisoft "For Honor", Daniel Holden's work), learned controllers (DeepPhase / PFNN)
  only as background.
- **Trajectory prediction**: from input and current velocity, predicting positions 0.25-1.5 s ahead (critically
  damped springs, as in Holden's "spring-it-on"); how to sample it.
- **Whisker layout**: how many rays, where (per predicted footfall, per stride, along the trajectory), down-casts vs
  forward sphere casts, step-height and step-depth detection, classifying stairs vs slopes vs ledges, filtering noise.
- **Footstep planning**: choosing footfall positions on step treads (not edges), adjusting stride so steps land on
  treads, step-up / step-down timing, pelvis height and forward lean on stairs, handling the first and last step,
  turning on stairs, descending vs ascending differences, speed limits.
- **Blending with animation**: keeping the clip's style while warping stride and height; foot locking (no sliding);
  IK reach limits; what to do when a planned foothold disappears (re-plan, stumble).
- **Costs**: how many casts per character per frame is typical; caching and temporal reuse; LOD for distant characters.

## C. Interaction between characters and the world

Procedural hand / body interaction beyond what we have: hand-holding and pulling between two characters, hugs,
leaning on railings, sitting next to someone, pushing doors, picking up objects of different sizes (grip selection),
reacting to being bumped (active ragdoll / physics-based animation, e.g. "Euphoria"-style balance controllers), and
the networked version (what to sync so both players see the same contact). Include how VR social platforms resolve
two avatars touching when both are tracked.

## D. Networking characters (what to send)

For up to ~45 visible avatars per client (rooms of hundreds overall, interest-managed by distance): what VRChat and
others sync per avatar (IK targets vs full poses vs parameters), update rates, quantisation (quaternion smallest-three,
position deltas), interpolation / extrapolation, bandwidth per avatar, and how face / eye tracking data is compressed.

## E. Recommendations for our engine

Rank the top 10 things we should build (from A-D), each with: what it is, why players care, expected cost, which of
our existing pieces it builds on, risks, and the best permissive references to learn from. Mark anything that needs
a new engine interface (for example new probe queries in `IAnimationProbe`).
