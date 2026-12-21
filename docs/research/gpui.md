# GPUI (Zed's GPU UI framework) — what it does, and what it teaches our UI stack

Studied 21 Dec from source. **Repo note:** GPUI no longer lives in `zed-industries/zed` — it is its own repo,
`github.com/zed-industries/gpui` (Apache-2.0), and **Blade is gone**: Linux now renders through **wgpu**
(Vulkan), macOS through Metal, Windows through DirectX 11, plus a WebAssembly target. Platform (OS
integration) and renderer (GPU API) are separate crate axes (`gpui_platform_*`, `gpui_renderer_*`),
codified in `docs/platform-backends.md`.

## 1. The frame: element tree → Taffy layout → scene primitives → GPU batches

- **Rebuild every frame, React-style without a VDOM:** each frame the window builds the whole element tree
  from `Render::render`, lays it out, paints it, then drops the tree and its callbacks (`README.md`,
  `crates/gpui/src/element.rs`). Element lifecycle is three phases — `request_layout` → `prepaint` → `paint`
  — with state carried between phases via associated types (`RequestLayoutState`/`PrepaintState`); a
  `Drawable<E>` state machine panics if phases are called out of order. Element identity across frames is a
  `GlobalElementId` path with incremental prefix hashing ("never re-hash a path").
- **Layout is Taffy 0.16 flexbox/grid** (`taffy.rs`): `TaffyLayoutEngine` keeps layout nodes **alive across
  frames** so Taffy's internal cache can skip unchanged subtrees; unrequested nodes are evicted at frame end;
  a scale-factor change clears everything (styles are cached in device pixels).
- **Painting produces a `Scene`** (`scene.rs`): nine typed primitive vectors — `shadows, quads, paths,
  underlines, monochrome_sprites, subpixel_sprites, polychrome_sprites, surfaces, native_views`. Note the
  sprite split (mono = 1-byte alpha tinted, subpixel = LCD-style, polychrome = full colour). Everything
  carries `DrawOrder` (u32); `PaddedBool32` keeps GPU instance structs padding-free. `Scene::insert_primitive`
  computes clipped bounds, drops empties, and assigns draw orders through a **BoundsTree**; `PaintedPath`
  **bins itself into tiles** rather than tessellating. `Scene::finish()` sorts each vector by order.
- **To the GPU:** `Scene::batches()` walks all nine vectors and merges contiguous runs that share
  `(order, kind)` — for sprites additionally the atlas texture — into `PrimitiveBatch`es.

## 2. Draw calls: what keeps them low

- **One draw call per batch, fully instanced, no vertex buffers.** Metal: one `drawPrimitives:TriangleStrip`
  (4 vertices, 1 instance per primitive, `baseInstance` = batch start so instances index the uploaded
  instance data directly). wgpu: `pass.draw(0..4, instances)` per batch with `buffers: &[]` — all instance
  data lives in **one shared buffer** packed by `write_instance_data` (2 MiB start, doubles, 256 MiB cap,
  256-byte alignment on Metal).
- **One pipeline per primitive kind**, plus an **opaque-quad pre-pass with depth writes** so later passes
  early-Z-reject covered pixels (`draw_opaque_quads`; depth texture is memoryless on Apple GPUs — tile
  memory).
- **Paths are never tessellated**: one instance per *tile*, curve data bound to the fragment shader and
  evaluated per-pixel (`path.append_to(...)`; "all three arrays are bound together, so they must not be
  split by a grow"). Subpixel sprites use dual-source blending, with a mono-pipeline fallback when
  unsupported.
- **Texture binding is batched by atlas texture** — sprites sharing an `AtlasTextureId` are one batch, so the
  atlas is bound once per batch.
- Our comparison: `BatchRenderer2D.cpp` sorts by a 64-bit key `(space, layer, shader, texture)` and merges
  runs with identical GPU state into one `DrawCommand::Kind::Instances` — the same instancing idea, but state
  changes (shader/texture/clip) split runs more often, and there is no opaque-first early-Z pass, no
  shared-instance-buffer packing, and text is a separate font-atlas path. **Changing to GPUI's model would
  save:** one instance buffer upload per frame instead of per-command, early-Z rejection of covered quads
  (measurable on the settings screens, which stack full-width rows), and per-batch texture binding instead of
  per-run rebinding. The BoundsTree-driven draw-order assignment is also more batch-friendly than our
  sort-key ties: GPUI deliberately shares draw orders between overlapping primitives "to preserve GPU
  batching".

## 3. Text

- **Shaping/rasterisation is per-platform**: CoreText on Apple (`gpui_platform_apple/src/text_system.rs`),
  DirectWrite on Windows (`direct_write.rs`), and **cosmic-text 0.19** (rustybuzz shaping + swash raster)
  on Linux/wgpu. The core `TextSystem` only forwards and caches (raster-bounds LRU, font metadata,
  `line_wrapper`).
- **Glyph atlas** (`atlas.rs`): `etagere` rectangle packing into pages (1024² default, never resized, cap
  16384; tiles > 512 px get dedicated pages; 16384 tiles max per page); three page kinds — Monochrome
  (A8, 1 byte/px), Polychrome (BGRA8), Subpixel. Freed slots go to a free list and are reused with a bumped
  generation. **Eviction is reference-counting + frame-deferral, not LRU**: a `PendingTileDeallocation` is
  freed only after every in-flight frame that could reference it is done (`required_frame < oldest`), with a
  frame-guard dropped on GPU completion. A stale batch meeting a released texture logs "the batch belongs to
  a stale paint" and skips.
- **Subpixel positioning:** no fractional re-rasterisation layer was found in the shared code — quantisation
  happens inside the per-platform rasterisers; what GPUI does own is the three-way atlas split and the
  dual-source-blended subpixel pipeline (wgpu path).
- Ours: one font atlas + `macro_easy_font_print` behind BatchRenderer2D, monochrome-style only. Adopting the
  **three-kind split** would cut text texture memory 4× for the dominant case (A8 pages) and enable true
  subpixel AA on the desktop backends later.

## 4. Redraw, idle, power

- **No damage regions.** Dirty *views* (subtrees) are tracked (`invalidate_view` → `dirty_views` + effect
  `Notify`), but the frame is composited whole-window. What GPUI optimises is *when* to frame at all:
  **demand-driven** — after a frame, it only re-arms if demand remains (dirty state, next-frame callbacks,
  `needs_present`, high-rate input, or a sprite animation interval). Idle windows get zero frames; platforms
  "stop requesting frames for idle windows".
- **Pacing:** a `FramePacer` keeps throttled frames on a fixed grid despite callback jitter; `minimum_frame_
  interval` folds in background/low-power/thermal/animation intervals; an `InputRateTracker` enables
  selective VRR only when input exceeds 60 fps; macOS has a display-link path, Windows a vsync worker.
- Ours: the engine's frame limiter (`FrameLimiter`, fixed grid, sleep-then-yield) is the same shape; the
  background-fps setting is coarser than GPUI's per-interval folding, and we redraw the UI every frame it is
  open. GPUI's **dirty-view → no-frame-when-idle** discipline is the transferable lesson: our UI module
  could skip Present (not just work) when nothing changed and no animation is registered.

## 5. Backends

| | macOS | Linux/FreeBSD | Windows | Web |
|---|---|---|---|---|
| GPU API | Metal (`gpui_renderer_metal`, fully implemented) | wgpu (Vulkan/GL fallback via wgpu) | DirectX 11 (`gpui_renderer_d3d11`) | wgpu → WebGL2/WGSL |
| Text | CoreText | cosmic-text | DirectWrite | cosmic-text |
| Notes | memoryless depth, direct-to-display option, surfaces (CVPixelBuffer video) as primitives | storage-buffer instance transport, uint-texture fallback | fxc-compiled shaders at build time; surfaces stub; native views Metal-only | `desired_maximum_frame_latency: 2` |

Shared across all backends: the Scene format, `batches()`, the atlas vocabulary (`AtlasTile` is `#[repr(C)]`
"for Metal Shader Language compatibility"), and the demand-driven frame scheduler. Renderer-specific is only
the instance packing and pipeline per primitive kind. That split is what lets them add a renderer without
touching app code — our `--renderer gl|gfx|software` switch plays the same role.

## 6. Architecture lessons for `modules/ui` + BatchRenderer2D + gfx

1. **Separate "what to draw" from "how to draw it" completely** (Scene ↔ renderer crates). Our RenderFrame →
   BatchRenderer2D already does this; the missing piece is GPUI's batch iterator over *typed* primitive
   vectors — it makes per-kind pipelines and per-kind instance layouts natural instead of a mega-vertex.
2. **Draw order via an overlap tree, not sort-key ties** — explicit design for batching.
3. **Atlas eviction must be frame-aware** (defer frees until in-flight frames retire) — our UI rebuilds
   atlases less often, but the same rule belongs in the glyph/cache paths of gfx.
4. **Idle = no frames at all**; animation intervals are the only legitimate frame demand. Power lesson for the
   engine's background behaviour.
5. **Keep layout caches keyed by style identity across frames** (Taffy keeps nodes alive) — our own
   `Document::LayoutNode` re-lays-out per frame; a style-hash → layout cache would save most of the flex walk
   on static screens.
6. **Paths as tiles, evaluated per-pixel** — no tessellation dependency, trivially portable; relevant to
   DebugDraw and any future vector art in the UI.

## 7. Measurement (honest status)

The brief asks for draw calls / vertices / frame time of `tests/ui/coverage/interaction.html` in `ui_demo`
via `--profile` / `--bench`, compared against "what GPUI would do". **This was not run in this session** (the
session's step budget went to the stress/render-validation patch; the numbers must come from a built binary).
Method for the follow-up: `ui_demo --page tests/ui/coverage/interaction.html --frames 600 --no-vsync --bench
ui.json` (gives p50/p99 + per-system rows), `--profile` for the live overlay, and `IRenderer2D::Stats()` /
the `[Render]` counts for draws and vertices. What GPUI would do with the same content: every quad in one
instanced batch, text in one mono-sprite batch per atlas page, zero state changes between them — i.e. O(kinds
× atlas-pages) draw calls instead of O(state-changes).
