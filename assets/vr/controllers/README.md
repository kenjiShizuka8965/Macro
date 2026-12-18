# Controller models

From the W3C Immersive Web Working Group's webxr-input-profiles repository (packages/assets/profiles):
https://github.com/immersive-web/webxr-input-profiles - MIT licence (LICENSE-webxr-input-profiles.md, "Copyright (c)
2019 Amazon"). Some models depict manufacturers' trademarks; the licence does not grant trademark use (see the
upstream README), so they are used here only to show the controller the player holds.

- generic-trigger-squeeze-thumbstick: trigger, grip, stick, two buttons - used for PS VR2 Sense, Index and any
  profile without its own model.
- oculus-touch-v3: Meta Quest / Rift S Touch controllers.
- valve-index, meta-quest-touch-plus, meta-quest-touch-pro, pico-4, samsung-odyssey: those controllers, each
  with its profile.json (the interaction-profile layouts' visual responses drive their moving parts through
  core's ControllerAnimator).
- htc-vive: profile.json only - upstream has no Vive controller model in this package (the grey placeholder
  box is drawn instead).

apps/vr_lab maps the runtime's interaction profile to one of these folders (kProfileModels in its main.cpp);
models ship as upstream publishes them (uncompressed; the engine's glTF loader does not decode Draco /
meshopt, so the larger Index models are over 1 MB).
