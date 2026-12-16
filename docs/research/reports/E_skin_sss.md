# E. Subsurface scattering for skin (real time) — anime/toon first

*Report for MacroEngine research, 16 Dec 2026. Engine: forward PBR, one colour target per pass, later full-screen passes can read previous colour images, depth NOT readable, Fwidth available. Tags [S#] = sources at the end; ESTIMATE = own arithmetic; community write-ups are labelled as such.*

## 1. Anime / toon skin (priority)

### 1.1 Ramp shading

Half-Lambert wrap: `lns = saturate(dot(N,L)·0.5 + 0.5)` — lilToon's diffuse term, then tooned by a border+blur step (MIT, verified from the shader) [S2]: `toon(v, border, blur) = saturate((v − (border − blur/2)) / ((border + blur/2) − (border − blur/2)))`, with `fwidth(v)·aascale` optionally added to the denominator for AA. Three tones (shadow/base/highlight) plus border-range gradation. **Shade colour multiplies albedo; light never adds in shadow**: `indirectCol = lerp(albedo, shadowTex.rgb, shadowTex.a) · shadowColor`, `col = lerp(indirectCol, albedo·lightColor, lns)`, with `indirectCol = min(indirectCol, directCol)` — energy-conserving (shadows stay darker than lit regions) [S2]. ChiliMilk's variant (MIT) samples a 1D ramp texture at half-Lambert [S3]. A 1D ramp texture is one texture read per pixel; the analytic two-tone is pure ALU. For our IR: ramps = 1D texture sampled by half-Lambert (we have texture sampling); toon step = `Select`/`Smoothstep` on the boundary — all available.

### 1.2 SDF face shadows

The face gets a dedicated SDF texture (author-time); runtime compares the light direction to the SDF value. ChiliMilk (MIT) [S3]: `radiance = 1 − saturate((1 − sdfShadowMask − LdotF − (shadowStep·2 − 1)) / shadowFeather + 1)` with `LdotF = dot(lightDir.XZ, faceForward.XZ)` computed CPU-side; the UV mirrors across the face centre when the light crosses to the other side. x-wflo's community write-up [S6]: threshold `angle = 1 − clamp(dot(Front, light)·0.5 + 0.5)`, `isShadow = step(tex_direct, angle)`, blur `bias = smoothstep(0, lerpMax, |angle − tex_direct|)`. lilToon's `_ShadowMaskType==2` blends the SDF into the shading term [S2]. **How the SDF is generated offline from light directions: NOT verified from any opened source** (UTS is Unity-Companion, reference only). Cost: one texture read + ~5 ALU per face pixel. Artifacts to control: shadow leaking across nose/eyes — the threshold band and per-region masks handle it; the face light direction is usually decoupled from scene lighting (fixed "art light") in Genshin-style setups (community write-ups [S6][S7]).

### 1.3 Rim light + warm terminator

Rim: `pow(saturate(1 − |N·V|), rimPower)`, tooned, blended by a border step [S2]. The toon "subsurface fake" is lilToon's Backlight (MIT) [S2]: `backlightFactor = pow(saturate(−hl·0.5 + 0.5), directivity)`, `backlightLN = dot(normalize(−headV·viewStrength + L), N)·0.5 + 0.5`, tooned, then **additive**: `col.rgb += backlight · backlightColor.a · backlightColor.rgb · lightColor`. This is the warm/red band at the terminator (day/night boundary) that makes toon skin look subsurfused; a range band `t = 1 − |NdotL·2|` tinted warm and multiplied in the terminator region is the same idea without the head-vector term. All ops exist in our IR (Dot3, Pow, Mix).

### 1.4 Outlines

- **Inverted hull** (lilToon, MIT [S2]): expand vertices along normals in object space: `positionOS += outlineN · (width·0.01 · mask · lerp(1, saturate(length(headDir)), fixWidth))`, minus a view-depth bias `−normalize(V)·zBias`. Constant screen-space width needs scaling the displacement by view distance and fov (`w_screen ∝ w_world · cot(fov/2) / dist`) — derivable, standard. Cost: a second draw of the mesh with back faces. Works in our forward renderer today.
- **Post-process edge detection**: needs depth/normal/id buffers — **not available in our forward renderer (depth not readable). Say no.**
- **Jump flooding (JFA)** [S8]: constant-pass-count GPU Voronoi/distance transform (I3D 2006) — buildable with our full-screen colour passes on silhouette colour IDs; ~log₂(max(w,h)) passes, each one texture read per pixel per seed. Viable but heavier; use only if hull outlines prove insufficient.

### 1.5 Genshin / Blue Protocol / Guilty Gear Xrd

What could actually be verified: the GDC 2015 Xrd talk page exists (abstract only — no technique detail) [S9]; Genshin-style setups are documented in *community* reverse-engineering write-ups (x-wflo, xmohe; label: community, not official) [S6][S7]: lightmap packing R=specular mask, G=AO + fixed shadows, B=material ID selecting the ramp branch, A=outline width; decoupled face art-light; stencil-based outlines; ramp shading + SDF face shadow + rim. Blue Protocol CEDEC talks: NOT OPENED. StarRailNPRShader (a community Genshin/Star-Rail-style Unity implementation): licence NOT verified — reference only [NOT OPENED].

## 2. Realistic SSS methods (quality / cost / needs)

| Method | Reported cost | Needs | Fits our renderer? |
|---|---|---|---|
| Pre-integrated skin (Penner) | no ms published; ~2 LUT reads + ALU [S10][S13] | curvature (fwidth or baked) — no extra buffers, no depth | **Yes** — fully forward |
| Screen-space separable SSS (Jimenez 2015) | 0.489 ms @1080p on Radeon HD 7970; "under 0.5 ms" [S11] | colour + **depth** + stencil; 2 passes | **No** (depth) — blocked until depth reads exist |
| Burley normalised diffusion | offline (Big Hero 6; screen-space fit unverified) [S12] | profile params; screen-space eval needs colour+depth | Later, as the profile *function* for LUT baking |
| Texture-space diffusion (GPU Gems 3) | 84 texel accesses/output texel; full-screen skin ≈ a GeForce 8800 Ultra (2007) [S14] | UV-space irradiance texture (~1024², 4 texels/mm), stretch map, 6 Gaussian blurs | Possible (works in UV space, no depth!) but heavy + seams |
| Wrap + transmittance (cheap) | ~4 ALU + 1 thickness-map read [S10 est.] | thickness (bakeable into albedo alpha) | **Yes** |
| UE5 Subsurface/Shading modes | docs page empty body — NOT OPENED | (deferred paths) | — |
| Unity HDRP diffusion profiles | radius < 1 pixel → skipped [S15] | diffusion profile asset; thickness map for transmission | — |
| Filament | SSS method NOT verified in opened sources (licence only) [S16 licence] | — | — |

**Pre-integrated skin (Penner 2011, via MJP's write-up [S10], Simon's blog [S13], JonManatee's port [S12-port])** — the LUT is 2D (NdotL × curvature), built offline by convolving a 1D diffusion profile over a sphere's ring of a given radius; a second 2D LUT handles shadow-boundary scattering (penumbra width × position) [S10]. Curvature from quad derivatives: `curvature ≈ length(fwidth(N)) / length(fwidth(P))` (a tuning scale included) — our Fwidth exists. Verified limitations: derivative-based curvature is faceted (constant per triangle — discontinuities at edges, worse with skinning); thin parts (ears) not covered; original covered point lights only; penumbra-width estimation unreliable with dithering/TAA [S10]. **This is the realistic-path candidate: no buffers, no depth, forward-friendly.**

**Separable SSS (Jimenez et al. 2015)** [S11]: the 2D diffusion convolution approximated by a single separable kernel = two 1D convolutions; with importance sampling and jittering, "only seven samples per pixel are required"; models "need under 0.5 milliseconds per frame"; 0.489 ms @1080p on HD 7970; kernel scaled by per-pixel depth; skin pixels culled by stencil. The reference repo (iryoku/separable-sss) licence: README shows "Copyright (C) 2011… All rights reserved"; LICENSE 404 — **licence NOT verified → reference only, no code copying** [S17].

**Burley normalised diffusion (2015)** [S12]: profile closed form (extracted from the PDF): `Rd(r) = (e^(−r/d) + e^(−r/(3d))) / (8πdr)`, intrinsically normalized (unit integral — no albedo inversion, multiply by baseColor at the end); for typical skin the profile incl. single scattering ≈ sum of two exponentials (skin1.r fit: 0.031·e^(−0.41r) + 0.02·e^(−1.7r)); more accurate than dipoles at shadow boundaries; used for all skin on Big Hero 6 [S12]. Engines evaluate it in screen space as Gaussian fits — the count of Gaussians was NOT verified in opened sources.

**Texture-space diffusion (d'Eon & Luebke, GPU Gems 3 ch.14)** [S14]: 6 Gaussians fitted to the three-layer skin model (weights in a figure, not extractable text); 4 global-scatter falloffs quoted: `float4 a_values = (0.433, 0.753, 1.412, 2.722)`; irradiance at ~4 texels/mm (~1024²); per Gaussian a separable 7-tap blur in U then V; 84 texture accesses per output texel vs 4096 for direct convolution; stretch-correction texture modulates taps; translucent shadow maps pack thickness as `exp(−20·thickness)`. Why it died for games: needs unique UVs, off-screen UV renders, texel-per-mm resolution and seam fixes — superseded by screen-space and pre-integrated [S10][S14].

**Cheap wrap + transmittance:** wrapped diffuse `(NdotL + w)/(1 + w)`; thin-object transmittance ≈ `pow(saturate(dot(L, −V)), power) · scale · thickness` (GPU Pro 2 "Approximating Translucency" — NOT OPENED directly; formula via MJP's survey [S10], labelled unverified-direct); thickness bakeable in albedo alpha (HDRP does exactly this [S15]). Wrapped diffuse alone: 1-2 ALU, no reads — the "good enough for toon" term and the toon Backlight band of 1.3 is its stylised cousin.

**UE5**: the docs page body returned empty (placeholder) — modes/costs NOT OPENED, do not quote. **Unity HDRP** [S15]: Diffusion Profile asset with Scattering Distance RGB, Max Radius, Texturing Mode Post- vs Pre+Post-Scatter, Transmission Thick/Thin Object, Thickness map + remap; "when the radius is smaller than a pixel on screen, HDRP doesn't apply SSS" — i.e. it is a screen-space filter whose footprint is compared to pixel size; algorithm name not in docs; URP SSS status NOT verified.

## 3. Path for later (our renderer)

1. **Now/toon:** ramp shading (1D ramp or analytic border+blur), SDF face shadows (1 texture + CPU light angle), rim + additive backlight band, inverted-hull outlines — all verified implementable in the current IR.
2. **Realistic v1: pre-integrated skin** — bake the two 2D LUTs offline (Burley's `Rd(r)` closed form [S12] is the profile to convolve; Penner's sphere-ring recipe [S10]); curvature via fwidth (with its faceting caveat — offer a baked curvature map later); transmittance term with thickness in albedo alpha. Cost: ~2 LUT reads + a handful of ALU; zero extra buffers; works in forward. Risk: derivative curvature on skinned/blend-shaped faces (faceting) — mitigate with per-vertex curvature baked at authoring time.
3. **Realistic v2 (when depth becomes readable): screen-space separable convolution** of a diffuse-only second colour target (17 samples/pixel class [S11]), gated by a skin mask in alpha (our stand-in for ggml's stencil): risk — without depth, silhouette bleeding across the mask edge cannot be fully suppressed; that is exactly why it stays blocked on depth.

ESTIMATE (1080p, our float4 full-screen pass): a 17-sample two-pass separable kernel at 1 read/sample = 2 passes × 17 reads ≈ 34 reads/pixel ≈ 2.0 MB per full-screen read set (rgba8) — i.e. bandwidth-cheap but only correct with depth; pre-integrated stays 2 reads.

## 4. Sources

Toon: [S1] lilToon repo — https://github.com/lilxyzw/lilToon — **MIT** [S2] licence https://raw.githubusercontent.com/lilxyzw/lilToon/master/LICENSE; shader files read (ramp/backlight/outline formulas). [S3] ChiliMilk URP_Toon (files + LICENSE saved) — **MIT**. [S4] Unity Toon Shader licence — **Unity Companion License (restricted): reference only** — https://raw.githubusercontent.com/Unity-Technologies/com.unity.toonshader/master/LICENSE.md. [S5] akasaki face-SDF sample — MIT (licence saved). [S6][S7] x-wflo / xmohe write-ups — community blogs, not official; formulas reproduced as community-sourced. [S8] JFA — Rong & Tan, I3D 2006 — https://www.comp.nus.edu.sg/~tants/jfa.html. [S9] GDC Vault Xrd talk (abstract only) — https://www.gdcvault.com/play/1022031/GuiltyGearXrd-s-Art-Style-The.

SSS: [S10] MJP, "An Introduction to Real-Time Subsurface Scattering" — https://therealmjp.github.io/posts/sss-intro/ (opened; the survey I relied on for method structure and limitations). [S11] Jimenez et al. 2015 — https://www.cg.tuwien.ac.at/research/publications/2015/Jimenez_SSS_2015/Jimenez_SSS_2015-paper.pdf (PDF + text saved). [S12] Burley 2015 — https://blog.selfshadow.com/publications/s2015-shading-course/burley/s2015_pbs_disney_bsdf_notes.pdf (PDF saved; formula extracted). [S13] Simon's Tech Blog pre-integrated post — http://simonstechblog.blogspot.com/2015/02/pre-integrated-skin-shading.html. [S12-port] JonManatee skin post — https://www.jonmanatee.com/blog/2012/4/18/skin-shading-in-unity3d.html (curvature line). [S14] GPU Gems 3 ch.14 — https://developer.nvidia.com/gpugems/gpugems3/part-iii-rendering/chapter-14-advanced-techniques-realistic-real-time-skin. [S15] Unity HDRP Diffusion Profile docs — https://docs.unity3d.com/Packages/com.unity.render-pipelines.high-definition@14.0/manual/Diffusion-Profile.html. [S16] Filament LICENSE — Apache-2.0 (licence only; SSS method unverified). [S17] iryoku/separable-sss README — https://raw.githubusercontent.com/iryoku/separable-sss/master/README.md — **licence NOT verified → reference only**. [S18] Daqi Lin's SSS overview — https://dqlin.xyz/tech/2016/12/02/03_sss/ (opened).

## NOT OPENED / unverified

UE5 subsurface docs (empty body); Blue Protocol CEDEC; StarRailNPRShader licence; offline face-SDF generation pipeline; Penner's GPU Pro 2 chapter itself (paywall — reached via [S10][S13]); Dachsbacher's "Approximating Translucency" original (formula via survey only); Filament's SSS implementation files; URP SSS; FaceWorks GTC PDF; Jimenez expanded tech report; separable-sss full licence text and tap-count details beyond "seven samples per pixel"; Genshin/Star Rail official material (none exists publicly).
