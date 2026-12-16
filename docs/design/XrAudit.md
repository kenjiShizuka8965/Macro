# OpenXR backend audit (16 Dec 2026)

Checked `modules/vr/src/openxr/OpenXrVr.cpp` against the pitfall list in docs/research/OpenXR-and-XPBD.md 1.8
(Godot's OpenXR integration as the reference flow).

| # | Pitfall | Status |
|---|---------|--------|
| 1 | Thread split (wait on the game thread) | Deviation, kept: wait / begin / end all run on the render thread, and the game thread never blocks. The app draws frame N with N's predicted poses. That costs one frame of pose latency compared with Godot's split; revisit if testing shows judder. |
| 2 | Poll events every frame; EVENTS_LOST / INSTANCE_LOSS / LOSS_PENDING / EXITING | **Fixed**: each event is handled. On a loss or exit, the session is torn down, `Failed()` is set with the reason, and the app goes back to flat. EVENTS_LOST is logged. |
| 3 | `xrEndFrame` on every begun frame; no layers when not rendering | OK. **Fixed** a gap: when views come back without a valid orientation, the frame now ends with no layers instead of drawing garbage. |
| 4 | Predicted display time, never wall clock | OK. |
| 5 | Swapchain acquire / wait failures | OK (audit F-014 / F-015). |
| 6 | Multiview with one array swapchain | Deviation: there are two swapchains, which is valid OpenXR. This only becomes worth changing once the renderer draws both eyes in one multiview pass. |
| 7 | Format priority list, sRGB first | OK. |
| 8 | Resize without recreating | Not applicable: the size is fixed at the recommended size. |
| 9 | Recentring; LOCAL_FLOOR emulation | **Fixed**: REFERENCE_SPACE_CHANGE_PENDING now sets `VrFrame::recentered` on the first frame whose poses are in the new space. STAGE falls back to LOCAL. |
| 10 | Input only after attach and while focused | **Fixed**: actions are synced only while FOCUSED. Interaction profile changes are logged. |
| 11 | FOCUSED is not the same as VISIBLE | **Fixed**: `VrFrame::focused` is false while visible but unfocused. The app keeps drawing, and controllers report inactive. |
| 12 | Optional-feature fallbacks | OK. Hands, eyes, trackers and body each fall back independently. |
| 13 | Android boot order | Not applicable (no Android build yet). |
| 14 | Hands: invalidate, never freeze | **Fixed**: a joint without valid pose flags gets radius 0 and an identity pose. A hand is active only while its wrist is valid. |
