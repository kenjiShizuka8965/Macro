# Third-party code

Macro includes the libraries below, unmodified, under vendor/. Each folder has the library's full licence text, and
any NOTICE file it ships. Every licence here allows commercial use and closed or open redistribution, provided the
notices are kept.

| Library | Folder | Licence | Used for |
|---|---|---|---|
| Basis Universal transcoder (Binomial LLC) | vendor/basisu | Apache-2.0 (LICENSE, NOTICE) | KTX2 / Basis textures |
| Zstandard decoder (Meta) | vendor/basisu/zstd | BSD-3-Clause | KTX2 supercompression |
| meshoptimizer (Arseny Kapoulkine) | vendor/meshoptimizer | MIT | glTF meshopt decoding, LOD simplification |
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

"Basis Universal" is a trademark of Binomial LLC. Basis Universal is provided "as is", without warranty of any kind
(see Apache 2.0 §§7–8 in vendor/basisu/LICENSE).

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
