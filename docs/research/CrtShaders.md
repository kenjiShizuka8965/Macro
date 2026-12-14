# CRT shaders — survey (5 Dec 2026)

Read from source, not from summaries. Local copies: `/home/claude/research/crt/{crt-beam-simulator,crtview,slang-shaders/crt/shaders}`.

## Licences (decides what we may port)

| Shader | Author | Licence | Use |
|---|---|---|---|
| CRT Beam Simulator (`crt-simulator.glsl`) | Mark Rejhon (Blur Busters) + Timothy Lottes, 2024 | MIT | port (credit both, they ask for it) |
| crt-lottes (`crt-lottes.slang`) | Timothy Lottes | public domain | port |
| CRTS (`crt-lottes-fast.slang`, "CRT-styled scalar" 2018) | Timothy Lottes | public domain | port |
| crtemu / crtview (`crtemu.h`) | Mattias Gustavsson | MIT or public domain (dual) | port |
| newpixie | Mattias Gustavsson | MIT | port |
| crt-beans | Andrew Duffey, 2024 | MIT | port |
| Cathode-Retro (NTSC signal + CRT) | DeadlyRedCube | MIT upstream (check before porting) | later: composite artefacts |
| crt-geom, crt-easymode, crt-guest, crt-royale | various | GPL | read for ideas only, never copy |
| vt220 (shadertoy) | sprash3 | no licence stated (shadertoy default CC BY-NC-SA) | ideas only (glass reflection, bezel) |

## What each one actually does

**Beam simulator (Rejhon/Lottes).** Not a look filter — a *temporal* one. It needs a display refreshing faster than the
simulated tube (e.g. 240 Hz for a 60 Hz CRT, `FRAMES_PER_HZ = 4`). Each output refresh is one slice of the beam's
sweep. Per pixel and per channel it converts the linear colour into a "photon budget" (`colour × framesPerHz × gain`)
and emits it inside the interval where the beam is, spilling into the next refreshes if the budget is bigger than one
refresh can show (bright pixels stay lit longer, like overexcited phosphor). It reads the current and two previous
source frames to avoid seams at the top/bottom. Gamma handling matters: done in linear light, re-encoded with the
display gamma (2.2–2.4), otherwise horizontal bands appear. Recommended order: original-resolution frame → beam
simulation → scaling + masks. Gain ≈ 0.7 at 240 Hz, ≈ 0.5 at 120 Hz. Useless (and harmful) at 60 Hz output.
→ For us: an optional *first* stage when `displayHz ≥ 2 × contentHz`; it is a pure per-pixel kernel over 3 history
images, so it fuses into the scanline kernel. Needs the frame counter as a uniform and three history slots.

**crt-lottes.** Gaussian everything, in linear light: `Gaus(x, scale) = exp2(scale·|x|^shape)` (shape 2).
Horizontal filter = 3/5/7-tap gaussian over *nearest* source texels (`hardPix = -3`), vertical = 3 scanlines each
weighted by a gaussian of the distance to the line centre (`hardScan = -8`). Optional bloom = 5 lines × 7 taps with
softer gaussians (`-1.5`, `-2.0`) × 0.15. Warp: `pos *= 1 + pos.yx² · (1/32, 1/24)` around the centre. Masks
(computed on *output* pixels, unwarped): compressed TV shadow mask, aperture grille, stretched VGA, VGA; dark 0.5 /
light 1.5 (the mask *brightens* lit subpixels so average brightness is kept).

**CRTS (Lottes, faster successor).** Two scanlines only, shaped by a windowed cosine
`a = cos(min(0.5, off·thin)·2π)·½+½`, 4-tap gaussian horizontally (8 fetches; or 2 fetches with a bilinear trick).
Mask is not warped ("want high frequency") — aperture grille, "lite" grille `{dark,1,1}`, stretched shadow mask
`RRGGBB/GBBRRG`. Key idea: **exposure matching** — scanlines darken by ≈ `(1.5 - thin)` and the mask by
`(0.5·mask + 0.5)`; a tone curve computed once on the CPU (`CrtsTone`) boosts mid-grey back to 0.18 while
preserving hue (curve applied to the max channel, ratios kept). Cheap and good.

**crtemu / newpixie (Gustavsson).** Artistic, many small effects, cheap: barrel curve mixed 60/40 with flat; RGB
convergence (per-channel uv offsets ~0.001); **phosphor persistence** via an accumulation buffer
`acc = max(new, acc·0.96)`; ghosting = blurred copy sampled with slow wobbling offsets; sin() scanlines that drift
with time; 3-pixel shadow mask; vignette `16·u·v·(1-u)·(1-v)`; filmic tone map; animated noise; 50 Hz flicker;
optional bezel texture. The `max(new, old·k)` persistence is exactly our History/StoreHistory node.

**crt-beans (Duffey).** The most physical of the permissive ones. Beam *spot width varies with intensity*:
`width = f(sqrt(value), MinSpotSize, MaxSpotSize)` — bright lines get fatter instead of clipping, which is what makes
real CRTs look bright and smooth. Spot = cubic vertical × raised-cosine horizontal, integrated analytically over each
source texel (energy-conserving, no aliasing). Glow = separable blur added at the end, with an 8-bit dither to
hide banding. Masks are subpixel-aware tiles chosen by output resolution (2–5 px per triad, RGB/BGR) with a
**coverage factor** used to restore brightness.

**GPL ones (ideas only).** crt-royale: physically based halation, mask resampling to avoid moiré; crt-guest:
huge parameter set, deconvergence, "humbar" (low-frequency rolling hum bar — matches the WarGames hum idea).

## Common lessons

1. Work in **linear light**; decode sRGB at input, encode once at the end (everyone who gets this wrong bands).
2. Filter at **source resolution**, place masks at **output resolution** without warping (moiré otherwise).
3. Masks and scanlines remove light → compensate (mask "light" > 1, CRTS tone curve, beans coverage factor).
4. Brightness-dependent beam width (beans, guest, royale) is what separates "pretty" from "looks like a tube".
5. Persistence = `max(new, old·k)` or exponential decay on a history buffer; ghosting/halation = blurred copy added.
6. Multi-pass chains (royale 12+, guest ~10) exist because of fixed-function limits; most passes are per-pixel and
   fuse — our compiler's fusion target (ShaderSurvey.md counted 12–26 passes in CRT presets).

## Plan for our CRT demo (what we build)

Source 320×240 linear → [optional beam-sim stage, 3 history images] → persistence `max(new, hist·decay)` →
**CRTS-style 2-scanline beam with beans-style intensity-dependent width** + 4-tap gaussian horizontally →
bright-pass + separable glow at low res (halation) → convergence (per-channel offset) → warp → mask on output pixels
(aperture grille / slot mask, with brightness compensation) → CRTS exposure curve → vignette/bezel → sRGB.
Credit: Lottes (PD), Rejhon/Lottes (MIT), Gustavsson (MIT), Duffey (MIT) in the source header.
