# D. Networking characters (what to send)

Audience: MacroEngine (C++20) developers planning avatar networking for a VR social platform on OpenXR with glTF/VRM avatars. Rooms hold hundreds of users; interest management keeps ~45 avatars visible per client. This section covers what VRChat and comparable platforms transmit per avatar, update rates and quantisation, pose interpolation, face/eye data compression, and derives a minimal IK-target protocol for 45 visible avatars. VRChat is the primary case study; its networking internals are only partly documented, so reverse-engineered or community-derived claims are flagged [community] or [unverified].

## D.1 The VRChat avatar sync model

VRChat does not send joint poses or skeletal animation data. It sends *tracking inputs* — the same targets its local IK system consumes — plus animator parameters, and each remote client re-runs IK and animation locally. The community-maintained VRC School notes describe the sync model this way: "IK Targets are the parts of the body that get tracked by VRChat to determine how your avatar should pose", and these are "combined with the Playable Layers to get the final result" — i.e. the animator layers themselves run locally and are not streamed as data ([Network Sync](https://vrc.school/docs/Other/Network-Sync)) [community].

The IK target set depends on tracking configuration:

- Desktop / 3-point VR: head, jaw, left hand, right hand.
- 6-point (full-body) tracking adds hip, left foot, right foot ([Network Sync](https://vrc.school/docs/Other/Network-Sync)) [community].
- Index controller users also get finger positions synced [community, same source].

Official documentation corroborates the tracking taxonomy without describing the wire format: the built-in `TrackingType` parameter encodes 3 = "Head and hands tracking", 4 = "Head, hands, and hip", 5 = "Head, hands and feet tracked", 6 = "Full Body Tracking VR user. Head, hands, hip, and feet tracked" ([Animator Parameters](https://creators.vrchat.com/avatars/animator-parameters)). IK 2.0 (2022.2.1) is "a complete revamp of every aspect of tracking in VRChat" with support for more tracking points, but its documentation contains nothing about network synchronisation or interpolation ([IK 2.0 Features and Options](https://docs.vrchat.com/docs/ik-20-features-and-options.md)) — confirming that official wire-format docs are sparse.

Beyond IK targets, community analysis says each avatar also syncs its root transform (player position, avatar scale) and PhysBone grab/pose state; avatar impostors — the low-detail LOD substitutes — carry "only tracking IK data" ([Further Thoughts on VRChat Avatar Synchronization](https://note.com/mimyquality/n/n608ea4f5bead)) [community]. Root motion is inferred: the IK sync type "may also just be calculated based on the avatar's locally rendered IK state", and `VelocityX/Y/Z` are synced as IK-type values ([Animator Parameters](https://creators.vrchat.com/avatars/animator-parameters)).

Update rates are documented indirectly through the *sync types* assigned to parameters ([Animator Parameters](https://creators.vrchat.com/avatars/animator-parameters)):

- **Speech** — viseme parameters, "updated locally, not directly synced (because it's driven by audio)".
- **Playable** — "a slower sync mode meant to synchronize longer-running animation states. Updates every 0.1 to 1 seconds as needed based on parameter changes (1 to 10 updates per second)".
- **IK** — "a faster sync mode meant to synchronize frequently-changing values. Updates continuously every 0.1 seconds (10 updates per second), and interpolates float values locally for remote users."

So the officially stated baseline for IK-synced values is 10 Hz with local float interpolation; Puppet-style expression controls temporarily promote parameters from Playable to IK sync ([Animator Parameters](https://creators.vrchat.com/avatars/animator-parameters)). The 2022.2.1 release notes state avatar parameters "are now updated in Desktop Mode as quickly as they are in VR" and that parameter memory doubled from 128 to 256 bits ([VRChat 2022.2.1](https://store.steampowered.com/news/app/438100/view/3333239252211934349)). Actual avatar-pose packet rates (higher than 10 Hz per target set) have not been published by VRChat; any specific figure beyond the 10 Hz parameter rate would be [unverified].

## D.2 The expression-parameter budget

The custom-parameter budget is the clearest officially documented cost model in social VR ([Animator Parameters](https://creators.vrchat.com/avatars/animator-parameters)):

| Type | Range | Synced size | Notes |
| --- | --- | --- | --- |
| bool | true/false | **1 bit** | |
| int | 0–255 | **8 bits** | unsigned default; min width 2 bits; signed option halves max |
| float | −1.0–1.0 | **8 bits** | network precision **1/127**; exactly representable: −1, 0, 1; min width 2 bits |

"VRChat can synchronize up to **256 bits** of custom parameters", with a hard limit of 8192 total parameters (synced or not); built-ins do not count ([Animator Parameters](https://creators.vrchat.com/avatars/animator-parameters)). Locally (e.g. values set over OSC), floats are stored as native 32-bit floats — the 8-bit quantisation is a wire-only transformation. Cross-platform (PC/Quest) sync matches parameters by *position in the list and type*, not by name. Remote interpolation policy: local values snap; remote ints and bools snap; remote floats "interpolate over a short, automatically determined period" ([Animator Parameters](https://creators.vrchat.com/avatars/animator-parameters)).

OSC interacts with this budget only as a local input path: OSC-written parameters are local until synced, and synced floats are quantised to the network range on send. The OSC face-tracking input, by contrast, bypasses the budget entirely: "You do not need custom synced parameters for basic face tracking" because VRChat "syncs face tracking data separately" ([Face Tracking](https://creators.vrchat.com/avatars/face-tracking)).

## D.3 Quantisation maths

**Quaternion smallest-three.** Glenn Fiedler's Snapshot Compression is the canonical reference ([Snapshot Compression](https://gafferongames.com/post/snapshot_compression/), licence: see D.10). Because a unit quaternion satisfies x²+y²+z²+w² = 1, "you can drop one component and reconstruct it on the other side", e.g. w = sqrt(1 − x² − y² − z²). q and −q are the same rotation, so "you can make w always positive by negating the entire quaternion if w is negative" — no sign bit. Find the largest-magnitude component, send its index in 2 bits, and send the other three quantised. The remaining components can never exceed 1/√2 ≈ 0.707107 in magnitude, so quantise to [−0.707107, +0.707107] rather than [−1, +1], recovering one bit of precision. Fiedler's counts: 2 + 9 + 9 + 9 = **29 bits per orientation**, down from 128 bits for four float32s. Delta-encoding against the previous snapshot (same dominant-axis index in ~90% of cases) averaged **23.3 bits**, about 80% of the absolute encoding.

**Positions.** Bounding each axis and quantising relative to an origin (room- or avatar-relative) beats absolute float32: Fiedler used 512 quantisation steps per metre ("roughly 2mm precision") — 18 bits per axis, 50 bits for a position. Small per-axis deltas ("1 bit small per delta component followed by 5 bits") averaged 26.1 bits versus an absolute fallback. For avatars the same trick applies per IK target relative to the avatar root: root deltas are small, head/hand excursions are bounded by arm length.

**Animation parameters.** VRChat's 8-bit floats are exactly this pattern: map [−1,1] onto 255 steps of 1/127. Face-tracking input uses per-channel byte quantisation: "Value range 0 to 255. VRChat decodes each byte as byte/255.0 to produce a tracking strength from 0 to 1" ([OSC Face Tracking](https://creators.vrchat.com/avatars/face-tracking/osc)).

**Wire layout sketch** (MacroEngine estimate, not a documented format):

```
snapshot/avatar:
  u16 seq | u16 avatar_id | u8 flags
  root:   pos(18,18,14) | quat smallest-3 (2+9+9+9) = 79 bits
  x7 targets (head, jaw, L/R hand, hip, L/R foot):
          pos relative to root (18,18,14) | quat (2+9+9+9) = 83 bits each
  vel:    6+5 bits per axis (bounded 32 m/s) = 33 bits
  params: up to 256 bits, bit-packed in declaration order
```

## D.4 Interpolation and extrapolation

Fiedler's Snapshot Interpolation ([Snapshot Interpolation](https://gafferongames.com/post/snapshot_interpolation/)) is the standard model: buffer snapshots, render each object interpolated "between the position and orientation for the two slightly delayed snapshots" — trading added latency for smoothness. Buffer depth: "the amount of delay that works best at 2–5% packet loss is 3× the packet send rate" — 300 ms at 10 packets/s, 150 ms at 30/s, 85 ms at 60/s, plus a small jitter margin. Lost packets are not retransmitted: "we can just skip past it and interpolate towards a more recent snapshot". Orientation should be slerped "to ensure constant angular speed"; nlerp was insufficient in his tests.

On extrapolation, Fiedler is blunt: "extrapolation doesn't work very well for rigid bodies because their motion is non-linear and unpredictable", permitting it only for near-linear motion "for short time periods (50–250 ms or so)". For social avatars — kinematic, IK-driven, no physics collision — short-horizon extrapolation on buffer underrun (e.g. constant-velocity for ≤100 ms, then freeze) is a common pragmatic choice [unverified — design convention, not a cited measurement].

The same trade-offs appear in production talks: Blizzard's 'Overwatch' Gameplay Architecture and Netcode (Tim Ford, GDC 2017) discusses buffering remote characters for smooth playback ([GDC Vault](https://www.gdcvault.com/play/1024001/-Overwatch-Gameplay-Architecture-and), [video]). Valve's Source multiplayer docs describe the same two-snapshot interpolation at a 100 ms default (`cl_interp`), but the wiki was unreachable from this network (403), so that figure is [unverified]. Meta's Avatars SDK takes a related approach: "Avatars can interpolate between streaming packets", letting apps "send data at a less frequent rate to save bandwidth", and v37+ added a "built-in adaptive jitter buffer algorithm" that auto-calculates playback delay ([Networking Avatars using Meta Avatars SDK](https://developers.meta.com/vr/documentation/unity/meta-avatars-networking/)).

VRChat's own documented behaviour matches this pattern at the parameter level: remote floats interpolate, ints/bools snap ([Animator Parameters](https://creators.vrchat.com/avatars/animator-parameters)). The local avatar is never interpolated over the network path — it is driven by local tracking every frame; only remote avatars consume the snapshot buffer.

## D.5 Face and eye tracking compression

**What is synced.** Mouth movement is audio-driven: the `Viseme` parameter is the "Oculus viseme index (0–14)" (sil, pp, ff, th, dd, kk, ch, ss, nn, rr, aa, e, ih, oh, ou), with a 0–100 volume variant for jawbone/flap modes; the `Voice` float is microphone volume ([Animator Parameters](https://creators.vrchat.com/avatars/animator-parameters)). Visemes are generated locally from the voice stream and are *not* separately synced parameters — "Only used for visemes... updated locally, not directly synced (because it's driven by audio)" (same source). Remote clients derive visemes from the received voice audio.

Full face tracking is synced natively and lossily: "VRChat synchronizes the full set of Unified Expressions tracking data to remote viewers... This does not consume your custom synced parameter budget", and "like NetIK (networked body motion), face tracking synchronization can be lossy, with fidelity varying based on factors such as distance from the avatar. Nearby avatars receive higher-fidelity tracking" ([Face Tracking](https://creators.vrchat.com/avatars/face-tracking)). This is a distance-prioritised, fidelity-tiered channel for roughly 100 blendshape strengths. Eye look and eyelid data likewise reach remote clients: "received eye look or eyelid data sets UserEyeTracking, and legacy face tracking data sets UserFaceTracking" ([Animator Parameters](https://creators.vrchat.com/avatars/animator-parameters)).

**Wire format on the input side.** Third-party trackers feed VRChat locally over OSC: the face payload is a single blob of "exactly 102 bytes", one unsigned byte per tracking key (byte/255 → 0..1) — i.e. 8-bit quantisation of ~102 expression channels ([OSC Face Tracking](https://creators.vrchat.com/avatars/face-tracking/osc)). Eye input accepts pitch/yaw/vec addresses with a 10-second timeout before reverting to auto eye/blink behaviour ([OSC Eye Tracking](https://docs.vrchat.com/docs/osc-eye-tracking.md)). No OSC input rate limit is documented on those pages [unverified].

**VRCFaceTracking** is described by its docs as "a open-source program that bridges your face-tracking hardware with VRChat", packaging hardware data as OSC avatar parameters ([VRCFaceTracking Program](https://docs.vrcft.io/docs/vrcft-software/vrcft)) — it runs on the wearer's machine and drives the local avatar; remote users see the values because VRChat's native face-tracking sync forwards the received tracking data, not because VRCFT networks anything [community-inference, consistent with the official statements above]. Its GitHub repository reports no licence via the GitHub API (checked 2026-12-22) despite the "open-source" description — treat as [licence unverified]; reading only, own words only.

**Meta Avatars SDK.** Face and eye poses are first-class inputs ("Adding Face and Eye Pose to a Meta Avatar", [Meta docs](https://developers.meta.com/horizon/documentation/unity/meta-avatars-40-face-eye-pose)), but the networking doc describes compression only at StreamLOD granularity: `Full` = "the full Avatar state with lossless compression", `High`/`Medium`/`Low` = full or partial state with lossy compression, with `Medium` recommended ("anything above High is unnecessary") ([Networking Avatars using Meta Avatars SDK](https://developers.meta.com/vr/documentation/unity/meta-avatars-networking/)). The SDK serialises (RecordStreamData/ApplyStreamData) but transport is the developer's job. Note the SDK "has reached End-of-Feature (EOF) status. Version 40.0.1 is the final release" (same source). Licence: the Oculus Avatar SDK License Agreement — a proprietary, non-permissive agreement ([Oculus Avatar SDK License Agreement](https://developers.meta.com/vr/licenses/avatar-sdk-1.0)); binary use under its terms, reading-only for design ideas.

## D.6 Other platforms, compactly

- **Resonite (FrooxEngine):** the opposite design point — a fully synchronised data model. "The world is the data, and changes propagate automatically across all users"; every field on every component is a Sync Element replicated as queued change events; avatar rigs are part of the data model, but computed rig state such as IK is achieved via *driven* fields, "computed locally on each client rather than synced over the network" ([Tutorial: Data Model Flow](https://wiki.resonite.com/Tutorial:Data_Model_Flow)). Per-avatar bandwidth is dominated by fine-grained field deltas; no public send-rate numbers.
- **Cluster (JP):** official release notes for v2.101 (2023-11-20) state "we added a feature that adjusts the sync frequency of other users' avatars based on distance, reducing the load on the device... it now changes automatically according to distance and the number of avatars" ([cluster v2.101](https://note.com/cluster_official/n/n35bb5ec1f659)). Explicit distance-based send-rate tiering, but no published Hz tiers.
- **ChilloutVR:** no official public documentation of its avatar sync payload or rates was found in this research [unverified]; community tooling (e.g. VRChat→CVR avatar bridges) indicates visemes and blink sync plus optional face tracking, but treat as [community] hearsay.
- **Meta Avatars SDK:** see D.5 — StreamLOD tiers (Full/High/Medium/Low), developer-owned transport, per-LOD send intervals, EOF at v40.0.1 ([Networking Avatars using Meta Avatars SDK](https://developers.meta.com/vr/documentation/unity/meta-avatars-networking/)).

## D.7 Interest management and aggregate bandwidth

Verified precedents: VRChat exposes "Hide Avatars Beyond" ("if set to 15m, it will hide all avatars more than 15m away" — hidden avatars lose their renderers and become a "ghost diamond", but "some components will continue to run to avoid consistency issues (animators)"), "Maximum Shown Avatars" ("the closest 10 avatars will be shown"), with friend/Show-Avatar overrides ([VRChat Performance Options](https://docs.vrchat.com/docs/vrchat-configuration-window)). Note the implication: VRChat's culling is *render* culling — the doc says animators keep running, and does not claim network traffic stops for hidden avatars [unverified whether data keeps flowing]. Cluster reduces *sync frequency* with distance (D.6); Meta reduces *fidelity and rate* with StreamLOD ("Lower StreamLOD levels can also be sent at less frequent rates"; for client–server, "consider recording and sending multiple StreamLOD levels to the server," letting clients request LODs) ([Meta networking doc](https://developers.meta.com/vr/documentation/unity/meta-avatars-networking/)).

**Worked example for MacroEngine** (all numbers are *estimates* from the D.3 bit layout, not measurements):

Per-avatar snapshot ≈ root 79 b + 7×83 b targets + 33 b velocity + 256 b params + 40 b header ≈ **989 bits ≈ 124 bytes** (7 tracked targets at FBT fidelity; desktop-only users have 4 targets ≈ 93 bytes).

Flat 10 Hz to all 45 avatars: 45 × 124 B × 10 Hz ≈ **55.8 kB/s payload ≈ 446 kb/s** — too much for typical home upstreams once UDP/IP overhead is added.

Distance-tiered rates (5 avatars ≤5 m at 10 Hz, 15 at ≤15 m at 5 Hz, 25 at 1 Hz): 5×124×10 + 15×124×5 + 27… using 25×124×1 → ≈ **18.5 kB/s ≈ 148 kb/s payload**, roughly **171 kb/s** with per-packet UDP/IP overhead when targets are batched per packet. At 15 Hz tiers ≈ 227 kb/s (≈250 kb/s with overhead); 20 Hz tiers ≈ 321 kb/s (≈344 kb/s). Face channels add ~102 bytes per near avatar at 10 Hz ≈ 1 kB/s each — send the 102-byte expression blob only to the nearest tier, or delta/lossy-compress it.

## D.8 Costs

- **Bandwidth per avatar:** see the table in D.7 — 124 B/avatar snapshot (estimate), i.e. ~1 kB/s/avatar at 10 Hz full fidelity, ~0.5 kB/s at 5 Hz, ~0.12 kB/s at 1 Hz. Visemes ride the voice channel, not the pose channel ([Animator Parameters](https://creators.vrchat.com/avatars/animator-parameters)).
- **Encode/decode CPU:** no published measurements for VRChat or Meta exist [unverified]; quantise/decode of ~30 fields of integer bit-packing per avatar is trivially cheap (memory-bandwidth-scale work), the real costs are the IK solve and blendshape application, which VRChat explicitly keeps running even for culled avatars ([Performance Options](https://docs.vrchat.com/docs/vrchat-configuration-window)) — budget CPU for 45 remote IK solves, not 45 encoders.

## D.9 What applies to MacroEngine

A minimal IK-target protocol for 45 visible avatars, following the verified precedents:

1. **Send tracking inputs, not poses.** Stream head/hand (desktop: + jaw; FBT: + hip/feet) 6-DOF targets + root transform + a compact parameter block; each client runs its own IK and animator. This matches VRChat's architecture (D.1) and keeps the payload skeletal-count-independent — essential for arbitrary glTF/VRM rigs.
2. **Quantise aggressively.** Smallest-three quaternions (29 b), root-relative positions (≈50 b), parameters bit-packed at 1/8/8 bits per bool/int/float with a 256-bit budget (D.2/D.3). These are proven, and 1/127 float precision is demonstrably "good enough" for expressions at social scale.
3. **Interpolate, never extrapolate far.** Snapshot buffer at ≥3× send interval (300 ms at 10 Hz; less at higher rates), slerp rotations, skip lost snapshots; constant-velocity extrapolation only for ≤100 ms as a freeze-prevention measure (D.4).
4. **Tier by distance.** 10 Hz for the nearest handful, 5 Hz mid-range, 1 Hz + face-off beyond (D.6/D.7 precedents: VRChat render culling, Cluster sync-frequency reduction, Meta StreamLOD). Target ≈150 kb/s upstream at 45 avatars (estimate, D.7).
5. **Face/eye data on a separate lossy channel.** Visemes derive from voice audio locally on each client; expression strengths go as byte-quantised blobs (102-byte Unified-Expressions-style layout is a documented, proven shape) to near avatars only, with distance-based fidelity (D.5).
6. **Library boundary.** MacroEngine's animation library is physics-free and stays so: networking must sit *outside* it as a producer/consumer of snapshots. What the animation library must expose: (a) a deterministic `IKTargetSet` (root + per-target position/rotation) sampled at fixed Hz; (b) a pose-application API that accepts a reconstructed IKTargetSet and solves to the rig (shared by local tracking and remote snapshots); (c) a parameter block serialiser (bit-packed bool/int/float in fixed order — VRChat's order-not-names cross-platform matching shows why fixed ordering matters (D.2)); (d) local-only vs synced parameter flags and remote float interpolation. The physics-free guarantee is preserved because networking feeds *targets*, and IK/animation run as pure local solves on both sides.

## D.10 Sources and licences

Articles: [Snapshot Compression](https://gafferongames.com/post/snapshot_compression/), [Snapshot Interpolation](https://gafferongames.com/post/snapshot_interpolation/) (gafferongames.com — all rights reserved, no open licence; cite ideas, write own code). Official: [Animator Parameters](https://creators.vrchat.com/avatars/animator-parameters), [Face Tracking](https://creators.vrchat.com/avatars/face-tracking), [OSC Face Tracking](https://creators.vrchat.com/avatars/face-tracking/osc), [OSC Eye Tracking](https://docs.vrchat.com/docs/osc-eye-tracking.md), [IK 2.0 Features](https://docs.vrchat.com/docs/ik-20-features-and-options.md), [VRChat Performance Options](https://docs.vrchat.com/docs/vrchat-configuration-window), [VRChat 2022.2.1 notes](https://store.steampowered.com/news/app/438100/view/3333239252211934349), [Meta Avatars networking](https://developers.meta.com/vr/documentation/unity/meta-avatars-networking/), [Meta face/eye pose](https://developers.meta.com/horizon/documentation/unity/meta-avatars-40-face-eye-pose), [Oculus Avatar SDK License Agreement](https://developers.meta.com/vr/licenses/avatar-sdk-1.0), [cluster v2.101](https://note.com/cluster_official/n/n35bb5ec1f659), [Resonite Data Model Flow](https://wiki.resonite.com/Tutorial:Data_Model_Flow). Community: [VRC School Network Sync](https://vrc.school/docs/Other/Network-Sync) [community], [mimyquality note.com essay](https://note.com/mimyquality/n/n608ea4f5bead) [community], [VRCFaceTracking docs](https://docs.vrcft.io/docs/vrcft-software/vrcft) [licence unverified]. Talk: ['Overwatch' Gameplay Architecture and Netcode](https://www.gdcvault.com/play/1024001/-Overwatch-Gameplay-Architecture-and) [video]. Codebases: none of the above ships reusable netcode under a permissive licence; gafferongames sample code has no open licence, Meta Avatars SDK is proprietary under the Oculus SDK License Agreement, VRCFaceTracking has no licence file detected — reading-only for all.
