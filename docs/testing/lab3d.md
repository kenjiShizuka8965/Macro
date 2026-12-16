# lab3d manual checklist

Build: `zig build -Doptimize=fast`, then run `zig-out/bin/lab3d` (Windows: `lab3d.exe`).

- `--scene physics|gallery|audio` picks the starting scene. F1 / F2 / F3 switch scenes while it runs.
- `--character path/RaddollV3.glb` replaces the capsule with a glTF character.
- `--renderer gfx|gl` picks the renderer. Fog, the VAT crowd, particles, cloth and liquid need gfx (the default on Vulkan / Metal).

Look around with the right mouse button held (or the arrow keys). Move with WASD; hold Shift to run.

## F1 Physics sandbox (CharacterController3D)
1. The capsule lands on the ground. The HUD says GROUNDED and the capsule is yellow (orange means airborne).
2. Walk at the three grey steps at x 4 / 6 / 8. The 0.2 m and 0.35 m steps are climbed with no hop. The 0.6 m step blocks you.
3. The green 25-degree ramp can be walked up and down without bouncing. The red 60-degree ramp cannot be climbed: you slide off it.
4. Walk off the 1.5 m ledge (the tan block at z 8) and press Space just after leaving it. Coyote time should still let you jump.
5. Press Space just before landing. The jump buffer should jump you again the moment you land.
6. A tap of Space gives a short jump; holding it gives a high one (about 1.2 m).
7. Stand on the blue platform: it carries you back and forth. Walking on it still works.
8. Walk into the crate stack. The crates get pushed or knocked over, and you don't climb or stick to them.
9. The 3 m wall at x 12 stops you cleanly, and sliding along it works.
10. B toggles a cloth sheet pinned over the crates. It drapes over the crates, and walking into it pushes it.
11. J toggles a liquid dam break in the corner.
11b. N toggles the same kind of sheet solved by NeDO (the neural optimiser), draped over a grey ball next to the crates. Compare how it hangs and folds with B (XPBD), and the fps cost (gfx renderer only; run from the repository root so assets/nedo is found). `--cloth both` starts with both.
12. R resets the character.
13. With `--character RaddollV3.glb`:
    - The model renders correctly. Before today, its 257-joint skins broke skinning.
    - The log says "spring bones: 84 bones, 11 colliders".
    - Walking, turning and jumping make the skirt, hair, sleeves, ribbons and tail swing and settle.
    - The skirt should not go through the legs.
    - The character has no animations, so it slides in its bind pose. That is expected.
    - I toggles toon shading on the character: two flat tones (pinkish shade, never black), a warm band where light meets shade, a light rim at the edges, and a thin dark outline about 3 mm wide. The log says "toon shading on". Check the outline has no gaps at the hair and skirt edges and does not flicker (gfx renderer; GL draws it normally).

## F2 Rendering gallery
1. The material spheres: metallic increases left to right, roughness increases bottom to top (gold and red).
2. The forest: 1,800 instanced trunks and crowns cast shadows. K toggles shadows.
3. The crowd: 400 blue figures sway, each at its own point of the cycle (VAT). The frames should blend smoothly with no popping, and they cast shadows.
4. Sparks fountain with an orange point light.
5. H toggles volumetric fog: haze with distance, thicker near the ground, and sun glow when looking towards the sun. Check the cost in fps.
6. 1 cycles anti-aliasing (SMAA, FXAA, off). Look at the edges of the trunks.
7. Ray tracing (gfx renderer):
   - T turns on ray-traced sun shadows. They should be sharp, with no acne or peter-panning, and reach far beyond the shadow map's range. Compare with K.
   - Y turns on reflections. The mirror wall and the glossy spheres reflect the scene; rough spheres don't.
   - U cycles the fovea (whole view, 0.5, 0.25). Reflections only near the centre of the view should save time; the edge should fade out.
   - Note the fps for each combination. The BVH holds the nearest 150k triangles, so the far forest is left out of reflections and shadows.

## F3 Ray-traced audio room (headphones)
You start in a 14 x 10 m concrete hall with a humming machine (orange). A corridor leads +z to a small room with a chime (blue).

1. With G = ON (ray-traced acoustics), walk around the hall: you hear long reverb (the HUD RT60 is about 1 s or more). In the corridor, the reverb is shorter.
2. Go round the corner into the corridor. The hum gets muffled when a wall is between you and it (occlusion), and it opens up again in the doorway.
3. From the hall, the chime is muffled until you look down the corridor through both doorways.
4. G off: no occlusion and no room reverb. The difference should be obvious.
5. B toggles binaural (HRTF) and plain stereo panning. Turning your head (arrows / mouse) should move the sources around you, including front and back.
6. The HUD numbers (enclosure, mean free path, RT60) should change as you move between rooms.

Please report: anything that looks wrong, the fps per scene, and which machine and renderer you used.
