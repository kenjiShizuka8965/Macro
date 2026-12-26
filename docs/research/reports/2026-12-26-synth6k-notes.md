# Synth-6K (github.com/IanCadle/synth-6k) — notes

MIT licence. JavaScript + WebGPU runtime (WGSL compiled from Slang); training in PyTorch. Read from source on 26 Dec
2026 (v6.1.0; the repository is days old, and the numbers below are the author's own, from one RTX 3060).

## What it is
Two things in one `.s6k` container (up to 12 PBR channels: albedo, normal, roughness, metal, AO, height, opacity SDF,
emissive, anisotropy):
- **Tier 1 (5–11 KiB):** a neural cellular automaton that *synthesises* a lookalike texture from a seed (stochastic, not
  1:1; fine for organic / granular surfaces, poor for geometry and text).
- **Tier 2/3 "NTC" (~126 KiB / ~523 KiB at 1024²):** neural texture compression in the style of NVIDIA's NTC:
  - two quantised latent grids: G0 with 16 channels, G1 coarser with 8 channels, 8-bit with per-channel min / scale;
  - a small MLP (2 hidden layers × 64, Q8 weights) maps the sampled latents to the PBR channels;
  - storage: weights through an arithmetic coder; grids through MED prediction + rANS.

## How it is used
The MLP runs **once at load** on the GPU and the result is re-encoded to BC7 (or ASTC 4×4) on the GPU. So it is a
*transmission / disk* format, not per-sample inference: VRAM is BC7 as usual (2.67 MiB for 12 channels at 1K, in 2
textures).

## Author's results (1024², after BC7)
- At about the same size it beats KTX2 ETC1S q=160 on every metric: albedo 33.1 vs 28.7 dB, normals 3.5° vs 5.4°.
- Same-size AVIF still has better albedo (35.9 dB).
- UASTC is better, at 4.5× the size.

## What could be useful to us
- A load-time neural decode fits our stack: the MLP is a plain `f.Kernel` with latent grids as storage, then our BC7
  path. The gain is download size, which matters most on web builds and asset packs.
- Packing material channels into 2 BC7 textures (instead of glTF's 3–4 maps) saves VRAM whatever the codec.
- Training would be offline (PyTorch or our own trainer). The neural renderer's training loop could share the code.

## Not now
Our order is: path tracer and baker, then the neural renderer. Revisit after the neural renderer, when we have a
training loop. Don't vendor the JS; any adoption would be our own implementation of the idea (MIT allows reading and
porting with attribution).
