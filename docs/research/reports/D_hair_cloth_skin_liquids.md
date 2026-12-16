# D. Real-time hair, cloth, skin and liquid simulation tricks

*Report for MacroEngine research, 16 Dec 2026. Tags [S#] refer to the source list; ESTIMATE is my own arithmetic. Engine context: kernel-graph IR, float4, storage buffers + atomics only, no shared memory / barriers / subgroups yet.*

## 1. Hair (strand simulation on GPU)

**TressFX 4.x (MIT [S1]-[S6])** — a bone-skinned, Verlet + position-based strand solver run as a fixed pass sequence: IntegrationAndGlobalShapeConstraints → CalculateStrandLevelData → VelocityShockPropagation → LocalShapeConstraints → LengthConstraintsWindAndCollision → UpdateFollowHairVertices [S3]. Integration: Verlet with exponential damping, `x_new = x + decay·(x − x_prev) + g·dt²`, `decay = exp(−damping·dt·60)` [S4]. Length constraint (classic PBD): `stretching = 1 − target/distance; delta = stretching·(p1−p0); p0 += m0·delta·k; p1 −= m1·delta·k` [S4]. Global shape matching pulls simulated vertices toward the skinned rest pose (`p += k·(skinnedRest − p)` for the first "range" fraction of the strand) [S4]; local shape matching rotates the bind-pose segment into the current frame and moves both endpoints by `0.5·min(k, 0.95)` of the difference (stiffness 1.0 "makes things unstable sometimes") [S4]. **Fast motion:** Velocity Shock Propagation propagates root velocity down the strand via a quaternion from old/new root segment directions, with a pseudo-acceleration threshold forcing VSP on [S4] — this replaced the old "more stiffness + damping + iterations" answer, which was expensive [S3].

**Guide/follow hairs (the LOD trick):** only guides are simulated; follow hairs are generated at import time (not changeable at runtime) and placed at `guidePos + factor·rootOffset` with `factor = tipSeparation·t + 1`, t from root (0) to tip (1); tangents copied from the guide [S4]. Follow count 0-32 per guide ("try to keep a power of 2"); both guide and follow hairs collide with the SDF — overhead small enough to do so [S3]. TressFX 4.1 added distance LOD (start/end distance, max reduction %, strand-width multiplier) [S3]. Bone skinning: first two vertices per strand to the head mesh with zero inverse mass, up to 4 bones per strand, max 512 bones [S3]; TressFX 5.0 raises binding bones to 16 and adds triangle-based skinning for blend shapes [S8].

**DFTL (NVIDIA 2012, [S24])** — zero stretch in one pass: each particle is projected onto the sphere of radius `l0` around its predecessor; velocity correction hides the uneven mass distribution of FTL at the price of damping [S24]. Hair-hair friction via a density/velocity grid (Petrovic-style): particles scatter trilinear weights to 8 nodes; velocity blends toward grid velocity with a friction weight; repulsion adds the normalised density gradient / dt [S24]. Budgets (GTX 480, 2012): 47k hairs / 776k particles at 25 fps incl. rendering and 8-ellipsoid collision; long hair 47k strands / 1.9M particles at 8 fps; curly 2k strands at 80 fps; fur 100k strands / 684k particles "interactive" [S24]. ESTIMATE: with 64 threads/group and 8 vertices per strand, one group handles 8 strands; a 20k-guide style with 7 followers = 160k strands, only 20k simulated (160k vertices).

## 2. Cloth on animated characters

**NvCloth (NVIDIA 1-Way Commercial — source-available, NOT permissive, reference only [S9]-[S14])** — the pieces worth *reading* (not copying): simulation in a local frame with inertia multipliers (linear/angular/centrifugal in 0..1) so fast motion does not tear cloth, `teleport()`/`clearInertia()` for origin shifts [S12]; motion constraints (a sphere radius limiting how far a particle may move from the skinned mesh, blending skinned↔physical) [S12]; tethers from particles to nearest attached points, cooked at authoring time [S12]; frame-rate-independent stiffness `k_dt = 1 − (1−k)^(f·dt)` stored as `log2(1−k)` [S13]; self-collision via a 32-bit key (16-bit sweep axis + 2×8-bit hashed axes), radix sort, only 5 neighbouring cells tested per particle, rest-distance culling [S14]. Colliders: ≤32 spheres/cloth, capsules as sphere pairs, ≤32 planes, convex as plane bit-masks [S12].

**Unreal Chaos Cloth (proprietary docs, reference only [S17])** exposes the same three inertia scales; Unity Cloth (docs [S21]) has World Velocity/Acceleration Scale and one-way collision with spheres/capsules/conical capsules "to help boost performance".

**Distance-field body colliders (TressFX 4.0, MIT [S3][S5])** — replaces capsules for long hair: a dense SDF grid rebuilt each frame from the skinned collision mesh by three compute passes; floats converted to sortable uints ("FloatFlip") and combined with **atomic-min** (no float atomics) [S5]; collision is one thread per hair vertex: trilinear sample, early-out above margin, gradient by forward differences with `h = 0.1·cellSize`, project `p += n·(margin − d)`, previous position overwritten with the projected point (= friction) [S5]. Dense grid is allocated up-front (choose cell size/bounds carefully; Rat Boy demo used 3 SDFs: body + two hands) [S3]. Our IR has the atomics (AtomicOp includes Min/Max/Exchange/CompareExchange, unsigned [LOCAL Kernel.hpp]) — this pipeline is implementable today.

**Self-collision on a budget:** the NvCloth sort-based sweep [S14]; Unreal's Self Collision Radius + stiffness with a cull-state reduction that "will harm performance" [S17]; Unity's per-vertex sphere diameters ("can take a significant amount of the overall simulation time" [S21]); or skip it — guide-only hair with offset followers [S4], density-grid friction/repulsion [S24].

**Budgets:** 150k-particle cloth: 1 substep × 30 XPBD iterations = 12.4 ms/frame (visible stretch); 30 substeps × 1 iteration = 13.5 ms/frame (stiffer) [S26]. NvCloth/Unity publish no timings. **Per-garment ms in shipped games: NOT FOUND in any opened source.**

## 3. Skin deformation

Few primary sources opened: TressFX 5.0 triangle-based skinning supports blend shapes [S8][S7]; Unreal grooms interpolate strands from simulated guide curves with RBF samples on the skinned mesh to "preserve the original groom shape under large skeletal mesh deformations" [S19]; Unity's hair package attaches strand roots to skinned geometry and simulates a reduced strand set [S22]. Learned skinning papers (NeuroSkinning etc.): NOT OPENED. **Note for us:** NeDO cloth is exactly this slot — a learned deformation layer under garment/skin constraints — and needs no new source.

## 4. Liquids

From Small Steps [S26]: a 936k-particle fluid with 10 iterations "shows significant compression and highly damped motion", while 10 substeps with the same work is "visibly stiffer" — i.e. **substeps beat iterations** for incompressibility. Substepped XPBD detects contacts once per frame (predict the full-frame trajectory, detect, reuse the contact set across substeps) with a per-substep max depenetration speed [S26]. PBF and FleX papers: NOT OPENED (404s at tried URLs). Liquid budgets on game hardware: NOT FOUND.

## 5. Anime-style characters: what makes them look right

**VRM 1.0 spring bones (VRMC_springBone spec [S23]; licence NOT verified — reference only):** per joint, in root-to-tip order: `inertia = (currentTail − prevTail)·(1 − dragForce)`; `stiffness = dt · parentWorldRotation · initialLocalRotation · boneAxis · stiffnessForce`; `external = dt · gravityDir · gravityPower`; `nextTail = currentTail + inertia + stiffness + external`; then the hard length projection `nextTail = bonePosition + normalize(nextTail − bonePosition)·boneLength` [S23]. Colliders are spheres/capsules: if `distance = |delta| − colliderRadius − jointRadius < 0`, push out along `delta` and re-project [S23]. A `center` node evaluates inertia in that node's space — the spec's own remedy when "SpringBones shake too much when the model moves by walking, running" [S23]. Our engine already ships SpringBones in core (`core/include/macro/core/SpringBones.hpp` [LOCAL]) — the spec's inertia-in-center-space is the one detail worth checking against our implementation. **Spring bones vs full cloth:** spring bones are a chain of one-DOF direction constraints with no self-collision and sphere/capsule colliders [S23]; full XPBD cloth with tethers is for garments where silhouette matters (skirts with pleats), not for hair tails. A practical split for anime characters: spring bones for hair tails/accessories, XPBD cloth for skirts/ribbons, guide-hair strands only where styling demands, SDF colliders only for long hair (short hair: capsules suffice — the TressFX guide's own advice [S3]).

## 6. Techniques (own words)

**XPBD compliance [S25][S26]:** per substep predict positions; per constraint, `dLambda = (−C − αT·Λ) / (gradC·M⁻¹·gradC + αT)` with `αT = α/dt²`; move particles by `M⁻¹·gradC·dΛ`; accumulate Λ; `v = (x_new − x_old)/dt`. Small Steps: replace n iterations by n substeps of 1 iteration — the per-substep prediction error is only dt/n long [S26].

**Guide-hair interpolation [S4][S3][S19][S22]:** follower = guide position + per-follower root offset scaled by a factor growing toward the tip. Unreal's variant: rigid transform from the nearest skin triangle, or RBF global deformation. Drawback (FTL paper): interpolated hairs don't collide properly; few guides make smooth hair clumpy [S24].

**Local-space simulation with inertia scaling [S12][S17][S16][S21]:** simulate in a frame following the character; frame motion enters as impulses scaled by the three multipliers; teleport/clear on jumps.

**SDF colliders [S3][S5]:** dense grid in a fixed local box, rebuilt per frame, atomic-min on bit-flipped floats, vertex projects to the margin surface, gradient by forward differences.

## 7. Costs table

| System | Count | Time | Hardware / year | Source |
|---|---|---|---|---|
| DFTL hair short+repulsion+8 ellipsoids | 47k hairs, 776k particles | 25 fps incl. render | GTX 480, 2012 | [S24] |
| DFTL long hair | 47k strands, 1.9M particles | 8 fps | GTX 480, 2012 | [S24] |
| DFTL curly | 2k strands, 38k particles | 80 fps | GTX 480, 2012 | [S24] |
| Cloth XPBD 1×30 | 150k particles | 12.4 ms/frame | (GPU not captured), 2019 | [S26] |
| Cloth XPBD 30×1 | 150k particles | 13.5 ms/frame | (GPU not captured), 2019 | [S26] |
| TressFX group size | 64 threads | — | — | [S6] |
| TressFX bones/strand, max bones | 4 / 512 (4.x), 16 (5.0) | — | — | [S3][S8] |
| UE groom solver | base 24 Hz, N substeps, M XPBD iters | — | — | [S16] |

**GPU data layouts:** strands stored as vertex buffers with per-strand headers (root position, bone indices, rest positions) — TressFX packs strand data for sequential per-strand thread mapping [S4][S6]; the SDF grid is dense, pre-allocated, rebuilt in place [S5]. For our IR: keep per-strand state in float4 storage (one float4 per particle for position + one for previous position), one dispatch per pass step, guides in one buffer, followers derived at import.

## 8. Sources

- [S1] GPUOpen-Effects/TressFX — https://github.com/GPUOpen-Effects/TressFX — **MIT** [S2 licence]. [S3] TressFX 4.1 Developer's Guide PDF — MIT repo, "AMD Public Use" doc. [S4] `TressFXSimulation.hlsl`, [S5] `TressFXSDFCollision.hlsl`, [S6] `Simulation.cpp` — MIT — https://raw.githubusercontent.com/GPUOpen-Effects/TressFX/master/src/Shaders/TressFXSimulation.hlsl etc.
- [S7] gpuopen.com/tressfx/ , [S8] gpuopen.com/learn/tressfx5 — articles.
- [S9]-[S14] NVIDIAGameWorks/NvCloth (repo, README, User Guide, Solver internals, Self Collision) — licence "Nvidia Source Code License (1-Way Commercial)" — **source-available, NOT permissive: reference only, no code copied** — https://raw.githubusercontent.com/NVIDIAGameWorks/NvCloth/master/NvCloth/docs/documentation/UserGuide/Index.html etc. [S15] FleX LICENSE — same 1-Way Commercial, reference only.
- [S16][S17][S18][S19] Epic UE5/5.4 Groom docs — https://dev.epicgames.com/documentation/unreal-engine/enabling-physics-simulation-on-grooms-in-unreal-engine — proprietary, reference only. [S20] UE forum cache tutorial (community).
- [S21] Unity Cloth manual — https://docs.unity.com/en-us/engine/current/manual/physics-section/physics-overview/class-cloth — docs. [S22] Unity-Technologies/com.unity.demoteam.hair — **Unity Companion License (restricted, Unity-dependent only): reference only** — https://raw.githubusercontent.com/Unity-Technologies/com.unity.demoteam.hair/master/LICENSE.md.
- [S23] VRMC_springBone 1.0 spec — https://raw.githubusercontent.com/vrm-c/vrm-specification/master/specification/VRMC_springBone-1.0/README.md — **licence NOT verified: reference only.**
- [S24] Müller, Kim, Chentanez, "Fast Simulation of Inextensible Hair and Fur", VRIPHYS 2012 — https://matthias-research.github.io/pages/publications/FTLHairFur.pdf — paper. [S25] XPBD, MIG 2016 — https://matthias-research.github.io/pages/publications/XPBD.pdf — paper. [S26] Small Steps, SIGGRAPH 2019 — https://matthias-research.github.io/pages/publications/smallsteps.pdf — paper.
- Blender (GPL): reference only, not opened. Frostbite/EA SEED talks: not opened. [S27] Blender curves manual — GPL docs, navigation only.

## NOT OPENED / unverified

HairWorks (404, proprietary); FleX paper/docs (licence only); PBF paper (404); Long Range Attachments (404, NvCloth tethers are the stand-in); SDF cloth-collision papers; learned skinning papers; UE Chaos Cloth substep/iteration docs; Unity Cloth defaults; EA SEED/Frostbite digital-human talks; GDC Vault TressFX talk; SIGGRAPH 2010 hair course; Blender hair assets; **all shipped-game per-character ms budgets: NOT FOUND**; Small Steps GPU hardware not captured.
