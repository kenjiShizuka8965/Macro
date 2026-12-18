# Brief for GLM: more VR controller models, with buttons that move (one patch)

Same working rules as the earlier briefs: start from the latest main and say which commit you used. C++20, MSVC-safe,
no `thread_local` in core. Don't hand back the patch until `zig build test -Doptimize=fast` and the wasm build pass;
put the exit codes and the last lines of their output in the report. Permissive licences only, recorded in
THIRD_PARTY.md.

## 1. More models

Copy these from immersive-web/webxr-input-profiles (MIT, already credited in THIRD_PARTY.md and
`assets/vr/controllers/LICENSE-webxr-input-profiles.md`): `left.glb`, `right.glb` and `profile.json` for each.
- valve-index
- htc-vive
- meta-quest-touch-plus
- meta-quest-touch-pro
- pico-4
- samsung-odyssey (Windows MR)
- sony-playstation-vr2-sense, if the repo has it (check the packages/assets folder). If it doesn't, say so.

Keep each model under 1 MB if you can. Map OpenXR interaction profiles to model folders in one table in
`apps/vr_lab/main.cpp`, replacing `ControllerModel` (today: "oculus" or "meta" -> touch-v3, else generic). Profiles to
cover:
- `/interaction_profiles/valve/index_controller`
- `/interaction_profiles/htc/vive_controller`
- `/interaction_profiles/oculus/touch_controller`
- `/interaction_profiles/meta/touch_controller_plus`
- `/interaction_profiles/meta/touch_pro_controller`
- `/interaction_profiles/bytedance/pico4_controller`
- `/interaction_profiles/microsoft/motion_controller`
- `/interaction_profiles/sony/playstation_vr2_sense_controller` (if the runtime reports it; SteamVR currently reports the
  PSVR2 Sense as oculus/touch_controller)

## 2. Buttons, triggers and sticks that move

Each `profile.json` has, per layout, `components` -> `visualResponses`. Each entry names `valueNodeName`, `minNodeName`,
`maxNodeName`, a `componentProperty` (button / xAxis / yAxis / state) and `valueNodeProperty` (transform / visibility).

Implement this in a small reusable piece, `core/include/macro/core/vr/ControllerAnimator.hpp` (+ .cpp), and give it a
unit test. It should:
- parse a profile.json with `core/Json.hpp`;
- take a mutable copy of the controller's `gltf::Model` (`Model3D::data`). For a transform response, it sets the value
  node's local transform to the interpolation (translation lerp, rotation slerp) between the min and max nodes at the
  component's value: trigger 0..1, squeeze 0..1, thumbstick x/y mapped from -1..1 to 0..1, buttons 0/1. For a
  visibility response, it shows or hides the node.
- recompute the world matrices with `gltf::UpdateWorld`, using the scratch overload from the allocations patch.

Map `VrController` fields to the components:
- trigger -> xr-standard-trigger
- squeeze -> xr-standard-squeeze
- stick -> xr-standard-thumbstick (axes and press)
- kVrButtonA / kVrButtonB -> a-button / b-button on the right controller, x-button / y-button on the left

Draw the posed copy in vr_lab. Look at how `Model3D::Draw` uses the node matrices (it may need an overload that takes
a posed `gltf::Model`); keep the change small.

Test: load the generic-trigger-squeeze-thumbstick profile and model from the assets folder, set the trigger to 1, and
check that the trigger node's world matrix equals the max node's (to 1e-5). At 0 it should equal the min node's.

## Deliverable

One patch against latest main, plus a short report: which models were found, which profile maps to which model, and
anything left out with the reason.
