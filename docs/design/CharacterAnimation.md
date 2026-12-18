# Character animation: the layers and their order

Plain core code in `core/anim/`. Every layer edits the same posed glTF model (or a `Pose` before it), so each one
adapts what the layer before it produced. The order each frame:

1. **Animation graph** (`AnimGraph.hpp`): clips, blend spaces and state machines give a pose of the character's
   own skeleton.
2. **Retargeting** (`Retarget.hpp`). Use it when the clip was made for another skeleton, e.g. a Mixamo walk on a VRM
   avatar:
   - Bones are matched by humanoid role, then by name with rig prefixes stripped.
   - Each matched bone takes the source's rotation relative to the source's rest pose, in model space, applied on
     top of the target's rest pose. Rest orientations and bone axis conventions may differ.
   - The hips' movement is scaled by the ratio of hip heights. Bone lengths stay the target's.
   - Where the source's foot is planted (low and slow), the target's foot is locked where it landed and the leg is
     solved to it. In the test, a skeleton with short thighs and long shins walks with 2-3 mm of foot drift; with
     rotations only it drifts 46 mm.
3. **Procedural layers** (`Procedural.hpp`), all reaching the world only through `IAnimationProbe`:
   - feet on stairs and slopes;
   - a hand on a wall;
   - reaching for a point;
   - sitting;
   - gaze (main-sequence saccades, head following, blinks);
   - breathing.
4. **Body IK** (`BodyIk.hpp`). Use it for an avatar driven by a headset and controllers:
   - **Head and hips:** the hips follow the head's yaw only past a 25° dead zone and then catch up. The head's
     rotation is shared over spine, chest and neck.
   - **Feet:** they stay planted and step when the hips leave them behind.
   - **Arms:** two-bone IK towards a smoothed comfort pole, with a shoulder lift on long or high reaches and soft
     reach near full extension. The hand's twist is shared with the forearm.
   - **Lost controllers** (inside-out tracking behind the back or at the hip): the hand coasts on its last velocity,
     then holds where it went (`BehindBack`, `AtHip`, for backpack and holster gestures) or hangs at the side. It
     blends back when tracking returns.
5. **Collision**, inside body IK before the arm solve:
   - Hand targets are pushed out of the body's capsules (from the rig's proportions; `Capsules()` can take ones
     fitted to the skin) and stopped at the first surface between shoulder and target.
   - Moving the target rather than bending bones afterwards keeps the chain solution consistent.
6. **Spring bones** (`SpringBones.hpp`) and cloth last, on the final pose.

Units are metres and radians. `BodyIk` expects the model's world matrix to turn the rest pose to face -z. glTF
characters face +z, so they are turned 180°, as in `apps/vr_lab --avatar`. Everything is per character, with no
allocation per frame. Body IK costs about 10 µs per update on the 30-bone test rig; `PoseEditor` refreshes only the
edited subtree.
