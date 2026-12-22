# C. Interaction between characters and the world — verified research draft

Report C for the MacroEngine research brief (22 Dec 2026). Audience: animation/VR engine developers. Verified 2026-12-22 against the sources at the end; every claim carries a link; `[unverified]` / `[community]` / `[video]` / `[estimate]` / `[licence unverified]` mark partial verification. Engine context: C++20, animation library with no physics dependency, world access only via `IAnimationProbe` (ray/sphere casts), AnimGraph layers + bone masks, humanoid retargeting, full-body IK (head + 2 hands), FootPlacement, HandOnWall, Reach, Sit, Gaze, Verlet spring bones, glTF2.0/VRM rigs, OpenXR social platform, ~45 visible avatars per client.

## 1. Contact resolution: how social VR platforms handle two tracked avatars

### VRChat (official docs)

VRChat avatars are driven by animation and IK, and the platform does not run rigid-body collision between two players' avatar bodies — avatars walk through each other. A literal doc sentence saying "avatars do not collide" was not found; mark that wording `[unverified]`. What the docs do say is consistent with a trigger-based model: the only cross-avatar physical contact documented is hands-versus-PhysBones — when a PhysBone's Allow Collision is on, "this PhysBone will collide with global colliders. This includes each player's hands as defined by their avatar" ([PhysBones docs](https://creators.vrchat.com/common-components/physbones/)). Nothing in the docs gives bodies any mutual collider.

Interaction between avatars is instead event-based. [Contacts](https://creators.vrchat.com/common-components/contacts/) "are a system that allows avatars and worlds to detect collisions with other contacts": a Contact Sender "defines a volume of space that will send a Contact signal upon contact with a Contact Receiver", matched by string tags — "For a successful collision to occur, both the sender and receiver need at least one matching pair of strings" (sphere/capsule/box shapes). These are trigger-like signals, not forces: avatar receivers set animator parameters, world receivers fire Udon events, and the enter event carries "the relative velocity of the Contact Sender against the Contact Receiver at the point of contact" — exactly what a bump-reaction layer needs. `Local Only` contacts "limit this contact to only work on the local client", so platforms deliberately distinguish local-only detection from network-visible state; avatars allow up to 256 contact components.

Two players can directly manipulate each other's secondary motion. PhysBones support grab and pose: "You can grab PhysBones to move them around, and pull the Trigger while holding the PhysBone to 'Pose' it and hold it in position", "other people can grab and pose your PhysBones too if your interaction settings allow it", and "when a bone is grabbed it will snap to the bone grabbing it" ([PhysBones docs](https://creators.vrchat.com/common-components/physbones/)). Permissions gate this — users can opt out entirely or restrict interaction to friends — and default avatars ship "standard colliders defined, such as the head or hands" ([Avatar Dynamics blog](https://hello.vrchat.com/blog/avatar-dynamics-open-beta)).

Who owns the bone while grabbed: the official docs do not state that a grabbed PhysBone's network ownership transfers to the grabber `[unverified]`. The documented ownership model is for networked objects — "The first player to join an instance becomes the owner of all networked objects by default", ownership transfers via `Networking.SetOwner`, "If the owner leaves the instance, VRChat automatically assigns a new owner", and "Only the owner of a networked object can modify its synchronized Udon variables" ([Object Ownership](https://creators.vrchat.com/worlds/udon/networking/ownership)). One documented sync subtlety matters for us: PhysBone-related Udon release methods "only run on the local client, so if you want to release grabs or poses for everyone, you'll need to call these from a Network Event" ([PhysBones docs](https://creators.vrchat.com/common-components/physbones/)) — i.e. grab state is per-client unless explicitly networked. Grab fidelity: AV3 parameters "are already updated on both the local and remote machines", so every client re-simulates PhysBones locally from synced input.

### Resonite, Cluster, ChilloutVR

[Resonite](https://wiki.resonite.com/Grabbing) is physical rather than trigger-based: "In Resonite, most items (Including some avatars) can be grabbed and moved around by users", with per-hand "Grab Areas" on the palm; grab selection distinguishes "Palm Grab" and "Precision" modes ("Uses the space between the tip of your index finger and the tip of your thumb"), auto-selected by hand orientation ("If the hand is facing up Palm Grab is used, otherwise Precision"), and hand tracking triggers grabs by pinch strength; climbing via LocomotionGrip. Resonite wiki content licence `[licence unverified]`; reading only.

[Cluster](https://docs.cluster.mu/creatorkit/en/item-components/grabbable-item) uses an explicit handle pose: Grabbable Items "allow players to grab and move objects", with a `Grip` property — "A reference to a Transform specifying the handle coordinates and rotation" — and fallback "If not set, the point specified by the player will be grabbed"; attaching Grabbable Item automatically adds Movable Item. For ChilloutVR no official grabbing/avatar-physics documentation was found `[unverified]`.

## 2. Two-character interactions shipped in VRChat-likes `[community]`

Publicly documented systems are thin; the common community pattern uses a shared world object as the coupling medium: a Reddit thread describes an "object with two Grabbable points to 'Hold hands'" ([r/VRchat](https://www.reddit.com/r/VRchat/comments/1naafua/holding_hands/)) — both hands constrained to two attach points on one world item, a natural network boundary: the item has an owner, both clients see the same anchors, each hand IK-targets its local anchor. Hug/dance systems follow the same shape — paired pose/anchor sets per role, contact senders for effects, stations for positions. Specifics `[community]`.

## 3. Hand-holding and pulling: a soft shared-target constraint

Design informed by the above: model the hold as one shared virtual coupling point between the two hands rather than two independent IK targets. Each avatar's hand solves IK toward its projection of the shared point; a tension term resists over-stretch; the leader is authoritative and the follower is compliant. This mirrors leader/follower splits in humanoid-robotics: COLA "combines leader and follower behaviors" for human-humanoid collaborative carrying ([COLA, arXiv 2510.14293](https://arxiv.org/abs/2510.14293)), and TUM's compliant human-humanoid interaction balances "in the presence of unknown external forces" ([TUM paper](https://mediatum.ub.tum.de/doc/1545378/0866517395811.pdf)) — in VR that unknown force is the other tracked hand.

Pseudo-code (own words):

```
hold = { A_hand, B_hand, leader=A, p_shared, max_len=0.35 }
each frame (on leader):
  p_target = mid(leader_hand_pos, remote_hand_est_pos)
  p_shared += (p_target - p_shared) * k_coupling * dt
  tension  = max(0, |A_hand - B_hand| - max_len)      // stretch guard
each frame (both clients):
  my_target = lerp(my_hand_pos, project(p_shared, my_side), blend)
  my_hand_IK_target = my_target + tension_dir * tension
  blend = ease_in(Reach layer weight, 0..1 over ~0.3 s)
pull: leader moves p_shared ahead of their own hand by grip_offset;
  follower's whole-body lean from FootPlacement biases the root
  toward tension_dir (no force, only IK/lean targets).
```

Blend the hold into the existing Reach/hand-IK layer with a bone mask limited to arm + clavicle; hand pose switches to a fixed clasp pose (retargeted per VRM hand) on both sides.

## 4. Hugs

A hug is a two-sided multi-target IK problem plus a facing constraint. Approach: yaw-align the two torsos (angular spring toward face-to-face, capped speed), gate on distance so the hug only enables inside ~0.5–0.9 m `[estimate]`, then set 2–3 targets per arm (shoulder wrap, elbow flare, hand-to-opposite-back) derived from the other avatar's chest frame. Derive chest dimensions from the rig each time so hugs retarget across body sizes (VRM humanoid defines the skeleton; [vrm.dev features](https://vrm.dev/en/vrm/vrm_features/), spec repo [vrm-c/vrm-specification](https://github.com/vrm-c/vrm-specification), `[licence unverified]`). Avoid interpenetration with probe sphere casts: cast short spheres from each wrap target toward the other torso and push targets out along the normal until the cast clears — a collision-aware shell using only `IAnimationProbe`. Trigger reactions via the Contacts-style tag pattern (hug sender meets receiver). Duration is free-running: exit on either player breaking distance, with an inertialized blend-out (see §8). No shipped platform system was verified; `[community]`/design.

## 5. Leaning on railings and sitting next to someone

Leaning is a probe-driven extension of HandOnWall: cast forward-down from each hand at rail height; if a hit lands with a shallow normal (hinge/dof query of the surface slope), set the hand target to the hit point plus a wrist-orientation target aligned to the rail; confirm support with a downward cast under the forearm; relax the same-side elbow. The rail variant differs from HandOnWall only in target height, normal gating, and adding a hip/lean weight to FootPlacement.

Sitting side-by-side builds on Sit plus stations. VRChat's [VRC Station](https://creators.vrchat.com/worlds/components/vrc_station/) exposes a "Seated parameter to detect whether Seated-IK is enabled for the avatar in the station"; the wiki describes stations as "interactive objects that place a user at a defined position and rotation" ([VRChat wiki: Stations](https://wiki.vrchat.com/wiki/Stations)). For social sitting, define paired stations with side-by-side transforms, then add Gaze coordination: each seated avatar gets a gaze bias toward the neighbor's head, and per-seat IK still runs so body sizes resolve against the seat. Both are existing-systems work, not new subsystems.

## 6. Doors: pushing with IK

VR interactable handles are the reference. Unity's [XR Grab Interactable](https://docs.unity3d.com/Packages/com.unity.xr.interaction.toolkit@2.6/manual/xr-grab-interactable.html) supports three movement types — velocity ("by setting the velocity and angular velocity of the Rigidbody"), kinematic ("moving the kinematic Rigidbody towards the target position and orientation"), and instantaneous ("by setting the position and rotation of the Transform every frame") — and an attach system: "Use Dynamic Attach ... make the effective attachment point based on the pose of the Interactor when the selection is made", "Snap To Collider Volume ... keep it on or inside the Colliders that make up this object", plus "Attach Ease In Time" easing and a "Secondary Attach Transform ... for two-handed interaction". A door is the hinge case of this: the handle is a grab point whose follow target is a rotating frame, typically constrained by a hinge joint.

MacroEngine version (no physics): probe for the handle (sphere cast along reach), align the wrist to the stored handle pose (Cluster's `Grip` transform is the same idea), drive the door angle analytically from hand drag projected around the hinge axis, and solve two-bone IK plus shoulder stretch to keep contact. The hand target each frame = hinge origin + rotate(handle_offset, axis, door_angle) — the engine never reads a physics joint, only an angle state the door publishes. Switch from IK to a canned push animation when the door angle passes a threshold and the handle pose diverges from plausible wrist poses `[estimate]`; blend back with inertialization if the player re-grabs. New probe need: hinge/limit queries on interactables (axis, origin, min/max angle) so gameplay code does not hardcode them.

## 7. Picking up objects: grip selection

The biomechanics baseline is [Napier 1956](https://pubmed.ncbi.nlm.nih.gov/13376678/): "movements of the hand consist of two basic patterns of movements which are termed precision grip and power grip", and grip is selected by intent — "The intended activity, not the object's form" dominates ([summary](https://orthopedicindex.com/library/napier-1956-the-prehensile-movements-of-the-human-hand)). Robotics formalizes the selection problem as grasp synthesis: [Bohg et al.'s survey](https://is.mpg.de/en/publications/13092660v1) reviews "data-driven grasp synthesis and the methodologies for sampling and ranking candidate grasps" — for us, rank a small pre-authored set rather than synthesize. Resonite already ships the user-facing split: palm grab vs. precision pinch chosen by hand orientation ([Grabbing](https://wiki.resonite.com/Grabbing)).

Pseudo-code (own words):

```
size = overlap_query(obj).aabb_diagonal          // new probe
grip = size > POWER_THRESHOLD ? POWER : PINCH    // + shape tag
pose = grasp_lib[grip][obj.shape_class]           // authored per grip type
wrist_target = obj.anchor(grip)                   // authored handle/anchor
solve 2-bone IK + wrist rotation to pose; fingers to grip pose
contact check: 2 sphere casts near finger pads -> reject if inside
```

Keep VRM hand poses from being destroyed: retarget grip poses through the VRM humanoid hand bone map, and blend finger masks from the object's grip pose rather than the source animation `[estimate]`. Licence note: grasp libraries are research code — InterGen/InterHuman assets are CC BY-NC-SA 4.0 (non-commercial; see §8), so describe ideas in own words.

## 8. Bump reactions: active ragdoll and lightweight alternatives

Euphoria (NaturalMotion) is the reference for full active ragdoll but is proprietary. Public description: it animates "on-the-fly" using "a full simulation of the 3D character, including body, muscles and motor nervous system", so reactions are "different every time, even when replaying the same scene" ([Wikipedia: Euphoria (software)](https://en.wikipedia.org/wiki/Euphoria_(software))). Shipped examples include GTA IV (first Rockstar game with it), GTA V ("integrated into the source code of RAGE"), Red Dead Redemption 1/2, The Force Unleashed, and Backbreaker; NaturalMotion "end[ed] licensing of Euphoria" in 2017 — reading only, describe ideas in own words.

The academic base is real and citable: Geijtenbeek & Pronost 2012 [unverified venue] "Interactive Character Animation Using Simulated Physics: A State-of-the-Art Review" (2012) presents "a structured review of over two decades of research on physics-based character animation" — note the correct title differs from the sometimes-cited "Interactive Control of Physically Simulated Humanoid Characters"; venue details (Computer Graphics Forum / Eurographics 2012) are `[unverified]` beyond search snippets. [DeepMimic (Peng et al., SIGGRAPH 2018)](https://github.com/xbpeng/DeepMimic) imitates example motion with RL-driven simulated characters; its code is MIT licensed (verified on the repo), usable. For two-character contact, [Ready-to-React](https://arxiv.org/html/2502.20370v1) proposes "a novel reaction policy ... for generating two-character interactions", and [Physics-Based Motion Tracking of Contact-Rich Interacting Characters](https://arxiv.org/html/2604.07984v1) tracks interacting characters with physics; research-grade, not shipping paths.

The lightweight non-physics route fits MacroEngine better: impulse → inertialized pose offset. The technique is from Gears of War 4 — David Bollo's GDC talk "Inertialization: High-Performance Animation Transitions in Gears of War" `[video]` ([GDC Vault media](https://www.gdcvault.com/play/mediaProxy.php?sid=1025331)); note it is Gears of War, not Ghost of Tsushima — a commonly misattributed pairing. Unreal's implementation doc states the node "records the offset between the incoming and outgoing animations and fades this out to prevent the pose from popping" ([Unreal blend nodes](https://dev.epicgames.com/documentation/unreal-engine/animation-blueprint-blend-nodes-in-unreal-engine?lang=en-US)). Design: a bump (Contacts-style tag event with relative velocity) injects an impulse-scaled pose offset per hit zone on a full-body additive layer, decayed inertially; a stronger bump raises the layer weight and adds a stagger state on the AnimGraph; no physics dependency.

## 9. Networking: what to sync so both players see the same contact

Sync coupling descriptors, not raw transforms: {type, participants, roles, attachment targets, grip pose id, tension state}. Each client animates its own avatar authoritatively and replicates hand/attach poses for others; the shared contact object follows the VRChat ownership model — an owner writes canonical state ("Only the owner of a networked object can modify its synchronized Udon variables"), ownership transfers via a SetOwner-style call, and a new owner is assigned if the owner leaves ([Object Ownership](https://creators.vrchat.com/worlds/udon/networking/ownership)). VRChat's VRC Object Sync reportedly transfers "ownership of the object ... if it collides with another object owned by another player" `[unverified — snippet seen in search result, page not opened]`. Fusion's authority vocabulary matches this shape: Input Authority "indicates which Player's inputs should be returned for this Object" ([Fusion NetworkObject](https://doc.photonengine.com/fusion/v2/manual/network-object)) — state authority writes canonical state, input authority drives it.

Handoff rules `[estimate]`: grabber (or leader) holds authority; on release or distance-violation, authority snaps to the nearest participant or back to the world; hysteresis prevents rapid re-granting. Remote avatars are interpolated on the receiving client ([Gambetta, entity interpolation](https://www.gabrielgambetta.com/client-side-prediction-live-cs-and-qc.html)); for grabs, validate against slightly-aged hand poses rather than rewound ones — full lag compensation rewinds the server to the shooter's timestamp ("the exact timestamp of your shot, and the exact aim" — [Gambetta Part IV](https://www.gabrielgambetta.com/lag-compensation.html)), which is appropriate for hits, not for persistent handholds. Remember the VRChat lesson: release/grab transitions must be networked explicitly, not left local.

### Runtime costs `[estimate]` — no ms figures found in sources; counts are design estimates

Per interacting pair: contact validation 2–6 sphere casts; hug setup 4–8 casts once, then ~1/frame for shell; door engagement 2–3 casts/frame while held; grip selection 1 overlap + 2 casts one-shot; bump 1–2 casts on event only. Bones touched: hand-hold 2–6 (arms/clavicles); hug 10–14 (+spine/fingers); door 4–6; lean 2–4. Two-bone IK is O(1) per hand; all costs scale with nearby pairs, so distance-gate contact candidate pairs before casts — with 45 avatars, budget by bounding-sphere prefilter. VRChat's published budget hints: avatar contacts cap at 256 components and affect the performance rank, Local Only contacts are free of rank impact ([Contacts docs](https://creators.vrchat.com/common-components/contacts/)), and "Avatars are limited to a maximum of four PhysBone colliders with Global Collision enabled" ([PhysBones docs](https://creators.vrchat.com/common-components/physbones/)).

### What applies to MacroEngine

- Contacts → probe overlap queries producing AnimGraph parameter events (tags = string set, sender/receiver shapes as spheres/capsules/boxes; new probe need: overlap + relative-velocity query).
- PhysBone grab → Verlet spring-bone chains gain an external grab target + local/owner grab state; "Snap To Hand" behaviour maps to locking the spring anchor to the interactor.
- Hand-hold/pull → Reach layer + soft shared target (§3); leader/follower authority from COLA.
- Hug → Reach + torso-facing constraint + probe shell (§4); needs chest-frame measurement at retarget time.
- Lean → HandOnWall rail variant (§5); Sit + station pairs + Gaze bias for side-by-side sitting.
- Door → Reach wrist-pose target + analytic hinge from an interactable hinge/dof query (new probe: axis, origin, limits, closest-point-on-collider).
- Grip selection → authored pose sets per grip class, selected by overlap size/shape; retarget through VRM hand map.
- Bump → inertialized additive hit-react layer (GoW4 technique), active ragdoll deferred pending physics decision.
- Network → coupling descriptors + SetOwner-style authority + handoff hysteresis; never leave grab transitions local-only.

## Sources

1. [PhysBones | VRChat Creation](https://creators.vrchat.com/common-components/physbones/)
2. [Contacts | VRChat Creation](https://creators.vrchat.com/common-components/contacts/)
3. [Object Ownership | VRChat Creation](https://creators.vrchat.com/worlds/udon/networking/ownership)
4. [Avatar Dynamics is Now in Open Beta! (VRChat blog)](https://hello.vrchat.com/blog/avatar-dynamics-open-beta)
5. [VRC Station | VRChat Creation](https://creators.vrchat.com/worlds/components/vrc_station/)
6. [Stations - VRChat Wiki](https://wiki.vrchat.com/wiki/Stations)
7. [Grabbing - Resonite Wiki](https://wiki.resonite.com/Grabbing)
8. [Grabbable Item component | Cluster Creator Kit](https://docs.cluster.mu/creatorkit/en/item-components/grabbable-item)
9. [Holding hands : r/VRchat](https://www.reddit.com/r/VRchat/comments/1naafua/holding_hands/) `[community]`
10. [COLA: Learning Human-Humanoid Coordination for Collaborative Object Carrying (arXiv 2510.14293)](https://arxiv.org/abs/2510.14293)
11. [Full-Body Compliant Human-Humanoid Interaction (TUM)](https://mediatum.ub.tum.de/doc/1545378/0866517395811.pdf)
12. [Napier 1956, The prehensile movements of the human hand (PubMed)](https://pubmed.ncbi.nlm.nih.gov/13376678/)
13. [Napier 1956 summary (Orthopedic Index)](https://orthopedicindex.com/library/napier-1956-the-prehensile-movements-of-the-human-hand)
14. [Data-Driven Grasp Synthesis — A Survey (MPI)](https://is.mpg.de/en/publications/13092660v1)
15. [XR Grab Interactable | Unity XRI 2.6](https://docs.unity3d.com/Packages/com.unity.xr.interaction.toolkit@2.6/manual/xr-grab-interactable.html)
16. [Euphoria (software) - Wikipedia](https://en.wikipedia.org/wiki/Euphoria_(software))
17. [Inertialization: High-Performance Animation Transitions in Gears of War (GDC Vault)](https://www.gdcvault.com/play/mediaProxy.php?sid=1025331) `[video]`
18. [Inertialization node | Unreal Engine docs](https://dev.epicgames.com/documentation/unreal-engine/animation-blueprint-blend-nodes-in-unreal-engine?lang=en-US)
19. [DeepMimic (github, MIT licence)](https://github.com/xbpeng/DeepMimic)
20. Geijtenbeek & Pronost, "Interactive Character Animation Using Simulated Physics: A State-of-the-Art Review" (2012) - title verified via search snippets only; no stable open URL found this session [unverified venue]
21. [InterGen: Diffusion-based Multi-human Motion Generation (arXiv 2304.05684)](https://arxiv.org/abs/2304.05684) — code/data CC BY-NC-SA 4.0
22. [Ready-to-React (arXiv 2502.20370)](https://arxiv.org/html/2502.20370v1)
23. [Physics-Based Motion Tracking of Contact-Rich Interacting Characters (arXiv 2604.07984)](https://arxiv.org/html/2604.07984v1)
24. [VRM features (vrm.dev)](https://vrm.dev/en/vrm/vrm_features/) + [vrm-c/vrm-specification](https://github.com/vrm-c/vrm-specification) `[licence unverified]`
25. [Fusion NetworkObject (Photon docs)](https://doc.photonengine.com/fusion/v2/manual/network-object)
26. [Gambetta, Fast-Paced Multiplayer Part IV: Lag Compensation](https://www.gabrielgambetta.com/lag-compensation.html)
27. [Gambetta, Fast-Paced Multiplayer series index](https://www.gabrielgambetta.com/client-side-prediction.html) `[Part III URL guessed — 404 on fetch]`
