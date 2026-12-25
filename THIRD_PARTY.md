# Third-party code

Macro includes the libraries below under vendor/, unmodified except for the small fixes listed under "Local changes". Each folder has the library's full licence text, and
any NOTICE file it ships. Every licence here allows commercial use and closed or open redistribution, provided the
notices are kept.

| Library | Folder | Licence | Used for |
|---|---|---|---|
| Basis Universal transcoder (Binomial LLC) | vendor/basisu | Apache-2.0 (LICENSE, NOTICE) | KTX2 / Basis textures |
| Zstandard decoder (Meta) | vendor/basisu/zstd | BSD-3-Clause | KTX2 supercompression |
| meshoptimizer (Arseny Kapoulkine) | vendor/meshoptimizer | MIT | glTF meshopt decoding (its LOD simplification: not used yet) |
| Recast & Detour (Mikko Mononen et al., v1.6.0) | vendor/recastnavigation | zlib (License.txt) | navigation meshes (core/ai/NavMesh.hpp); Recast + Detour only, no crowd / tile cache / debug libs |
| Draco decoder (Google) | vendor/draco | Apache-2.0 | glTF KHR_draco_mesh_compression |
| SMAA lookup textures (Jimenez et al.) | vendor/smaa | MIT | SMAA anti-aliasing (passes ported in lib/gfx/src/effects/Antialias.cpp) |
| ENet (Lee Salzman) | vendor/enet | MIT | UDP networking transport |
| Box2D (Erin Catto) | vendor/box2d | MIT | 2D physics |
| Box3D (Erin Catto) | vendor/box3d | MIT | 3D physics |
| miniaudio (David Reid) | vendor/miniaudio | Public domain or MIT-0 | audio devices, fallback decoders |
| minigamepad (Riley Mabb) | vendor/minigamepad | zlib | gamepads |
| RGFW (Riley Mabb) | vendor/rgfw | zlib | windows, input |
| OpenXR headers and loader (Khronos) | vendor/openxr | Apache-2.0 | XR |
| Vulkan headers (Khronos) | vendor/vulkan | Apache-2.0 / MIT (LICENSE.md) | Vulkan backend |
| stb, qoi (Sean Barrett et al.; Dominic Szablewski) | vendor/stb | Public domain or MIT | images, fonts, Vorbis |
| ufbx (Samuli Raivio) | vendor/ufbx | MIT or public domain | FBX import |
| tinyexr 1.0.9 (Syoyo Fujita and contributors; includes OpenEXR code, ILM) | vendor/tinyexr | BSD-3-Clause (vendor/tinyexr/LICENSE) | OpenEXR HDR images |

"Basis Universal" is a trademark of Binomial LLC. Basis Universal is provided "as is", without warranty of any kind
(see Apache 2.0 §§7–8 in vendor/basisu/LICENSE).

### What shipping a game requires

MacroEngine itself is under the zlib licence (LICENSE): credit is welcome but not required. The libraries above
are what bring obligations, and they are the same whatever licence a game uses:

- **Keep their notices with every copy, including binaries.** MIT, BSD-3-Clause and Apache-2.0 require the
  copyright notice and licence text to accompany redistributed software, compiled or not. zlib (RGFW, minigamepad)
  and public domain / MIT-0 (miniaudio, stb) do not require it for binaries.
- **Apache-2.0** (Basis Universal, Draco, OpenXR, Vulkan headers, NeDO weights): ship its licence and the library's
  NOTICE file; modified files must say so (ours do: "Macro:" comments, listed under Local changes); no use of the
  licensors' trademarks beyond describing the origin.
- **BSD-3-Clause** (zstd): no use of the authors' names to endorse a product.
- **SIL OFL** (Noto Sans): the font ships with its licence, and may not be sold on its own.

The build does this for you: every game build installs `licenses/` next to the host (`engine.namedWriteFiles("licenses")`:
MacroEngine's LICENSE, this file, and each library's licence and NOTICE files), and `tools/package.py` puts it in
every player package.

Not allowed in this repository: copyleft licences (GPL, LGPL, MPL...), non-commercial licences, and code with
patent restrictions (for example fdk-aac). Patent-encumbered formats (AAC, H.264/H.265) are decoded only through
the operating system's own codecs.

## NeDO - Neural Deformable Optimizer (weights + algorithm)
- Source: https://github.com/zhojyu/nedo (Jingyu Zhou, Chenyang Zhou, Junjie Cao, Miles Macklin, Anka He Chen)
- Licence: Apache-2.0 (assets/nedo/LICENSE-NeDO.txt)
- Used: the released checkpoint 2026-12-08.pt converted to assets/nedo/nedo-2026-12-08.bin (tools/nedo/convert.py,
  layout change only); lib/gfx/src/sim/Nedo.cpp re-implements the network and energies following the reference code.

## WebXR input profile controller models
- Source: https://github.com/immersive-web/webxr-input-profiles (packages/assets/profiles)
- Licence: MIT (assets/vr/controllers/LICENSE-webxr-input-profiles.md); trademarks depicted are not licensed
- Used: generic-trigger-squeeze-thumbstick, oculus-touch-v3, valve-index, meta-quest-touch-plus,
  meta-quest-touch-pro, pico-4 and samsung-odyssey (left/right .glb + profile.json) and htc-vive's
  profile.json in assets/vr/controllers (vr_lab; the moving parts are posed by core's ControllerAnimator)

## Assets

| Asset | Folder | Licence | Used for |
|---|---|---|---|
| Noto Sans Regular (The Noto Project Authors) | assets/fonts/NotoSans-Regular.ttf | SIL OFL 1.1 (assets/fonts/OFL-NotoSans.txt) | the UI's default font (Latin, Greek, Cyrillic) |
| Archivo Black, GFS Baskerville (test fonts); DejaVu Sans subset | tests/data/fonts | SIL OFL 1.1; DejaVu (Bitstream Vera) licence (files beside them) | shaping and outline tests only; not shipped |

Other scripts (Japanese, Chinese, Korean, Indic, Arabic...) come from the fonts installed on the user's system at run
time; none are shipped.

## Local changes

- RGFW (`vendor/rgfw/RGFW.h`):
  - The macOS clipboard read takes the text's exact UTF-8 length (`lengthOfBytesUsingEncoding:`); the maximum
    length pasted bytes past the end of the string.
  - macOS typed text uses `characters`, so Option and Shift layouts work (Option+m is µ), and the bytes of
    multi-byte text are walked.
- Basis Universal (`vendor/basisu/transcoder/basisu_transcoder_internal.h`): includes `<cfloat>`, with an `FLT_MIN`
  fallback for libc++ builds without transitive includes.

## Opus 1.5.2 (vendor/opus)

Voice codec (media module, build option `-Dopus`, default on). BSD-3-Clause, Copyright Xiph.Org Foundation, Skype Limited, Octasic, Jean-Marc Valin, Timothy B. Terriberry, CSIRO, Gregory Maxwell, Mark Borgerding, Erik de Castro Lopo, Mozilla, Amazon. Full text: vendor/opus/COPYING. Portable float C sources only (no SIMD, no DNN).
