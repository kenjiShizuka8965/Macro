# Research: dtypes (tinygrad, GGUF) and HTML/CSS correctness (Ladybird, Firefox)

Written 21 Dec 2026 from the sources themselves: tinygrad `master` (`tinygrad/dtype.py`,
`codegen/decomp/dtype.py`, `codegen/opt/heuristic.py`), ggml (`include/ggml.h`, `src/ggml-common.h`), and Ladybird
(`Libraries/LibWeb`, `Tests/LibWeb`), all shallow clones. Firefox details come from what Stylo (Servo's style system,
in Firefox since 57) is known to do. Read in isolation, a summary like this can drift from upstream, so each claim
names the file it came from.

---

## Part 1. Dtypes

### What tinygrad does

- **One dtype lattice, every type first-class in the IR** (`dtype.py`): bool; i8 / u8 / i16 / u16 / i32 / u32 /
  i64 / u64; four fp8 variants (e4m3, e5m2 and the "fnuz" forms AMD MI300 uses: no negative zero and no infinities,
  with NaN = 0x80); f16, bf16, f32, f64. There are also *weak* int / float types for Python literals, so
  `x * 2.0` keeps `x`'s dtype. Each dtype has a `priority` for promotion. `least_upper_dtype` finds the common type
  by walking the promotion lattice (numpy/JAX-style), and `can_lossless_cast` compares exponent and mantissa bits.
- **Sums accumulate wider** (`sum_acc_dtype`): ints in at least i32, floats in at least f32 (`SUM_DTYPE` env). That
  is why a half matmul still adds in float.
- **Unsupported dtypes are rewritten, not refused** (`codegen/decomp/dtype.py`, `do_dtype_decomps`):
  - The check: for every fp8 / bf16 / f16 / i64 present in a kernel, if the target renderer's `supported_dtypes()`
    lacks it (or `EMULATED_DTYPES` forces it), a graph rewrite turns it into a supported one.
  - Floats are computed in f32. Loads become *integer loads + bit-manipulation decode*, stores become *encode +
    integer stores* (`f2f`, `f2f_store`).
  - i64 becomes pairs of i32 (`l2i`, using the TAOCP 4.3.1 algorithms for multiply / divide).
  - The rewrite runs **before** the optimiser and codegen. So the optimiser does work "through" dtypes: once
    decomposed, an fp8 load is an ordinary u8 load plus ALU ops, and upcasting, vectorising and fusion all apply. On
    a target that has the type natively, nothing is rewritten and it renders directly.
- **Conversions are exact and portable**: fp8 <-> float with round-to-nearest-even and per-variant saturation (taken
  from NVIDIA's `cuda_fp8.hpp`), bf16 by rounding the f32 bits (`u + 0x7FFF + ((u >> 16) & 1)`).
- **The optimiser** (`codegen/opt/heuristic.py`):
  - **Tensor cores first:** try the TC opt on each axis and, if it applies, upcast M / N and add locals.
  - **Otherwise hand-coded heuristics:** image float4 upcasts, matvec special case, grouping, upcasts and locals.
  - **BEAM search** (`search.py`) over the same opt space replaces the heuristics when enabled.
  - Tensor-core selection matches the *dtype pair* (e.g. f16 x f16 -> f32): dtype is part of the search space.

### What GGUF / ggml add: block-quantised types

ggml's types (`include/ggml.h`) are mostly **blocks**: a run of weights sharing a scale. These are weight-storage
formats; arithmetic happens after dequantising (or with integer dot products on the quantised values).

| Type | Block | Layout (bytes) | Bits / weight |
|---|---|---|---|
| Q8_0 | 32 | f16 scale + 32 x i8 | 8.5 |
| Q4_0 | 32 | f16 scale + 16 bytes of nibbles (x = d * (q - 8)) | 4.5 |
| Q4_1 / Q5_0 / Q5_1 | 32 | + f16 min, or + 4 bytes of 5th bits | 5-6 |
| Q2_K .. Q6_K | 256 ("super-block") | f16 d + f16 dmin + 6-bit sub-block scales/mins + quants | 2.6-6.6 |
| IQ1_S .. IQ4_XS | 256 / 32 | codebook (lattice) quants, importance-weighted | 1.6-4.3 |
| TQ1_0 / TQ2_0 | 256 | ternary (-1, 0, 1) | 1.7 / 2.1 |
| MXFP4 | 32 | E8M0 shared exponent + 16 bytes of E2M1 (fp4) | 4.25 |
| NVFP4 | 64 | four UE4M3 sub-block scales + E2M1 | 4.5 |
| F8_E4M3, BF16, F16, F32, F64, I8..I64 | 1 | plain | - |

GGUF itself is the container: a header, key/value metadata (architecture, tokenizer, hyperparameters) and a tensor
table (name, dims, ggml type, offset). Tensor data is aligned, which is what lets it be mmapped straight to a GPU
buffer.

### What we have today

- **Image formats** (`core/gfx/Image.hpp`): RGBA8, RGBA16F, RGBA32F, SRGBA8.
- **Kernel values**: float4 everywhere. Integers are float *bits* (`Bits`, `ToInt`, `IAdd`...); `Less` compares
  floats, a trap that bit the scan code. f16 exists only as `PackHalf2` / `UnpackHalf2`. The matrix units take f16
  inputs (packed).
- **Storage buffers** are untyped 32-bit words.

### Plan: "all of them", tinygrad-style

1. **A dtype on every IR value.** The default stays f32x4 (no change for existing kernels).
   - **The types:** bool, i8 / u8 / i16 / u16 / i32 / u32 / i64 / u64, fp8 e4m3 / e5m2 (+ fnuz), f16, bf16, f32,
     f64; vector widths 1-4.
   - **Promotion:** the lattice rules above.
   - **Integer ops get real int types:** `IAdd` / `Less` on i32 no longer pun through floats. The current bit-punned
     helpers become typed ops.
2. **Typed buffer views**: `LoadAs<T>(buffer, element index)` / `StoreAs<T>`. Sub-word types (u8, i16, fp8, f16, bf16)
   pack into words; a load of one is a word load plus shift / mask / decode.
3. **The block-quantised formats as buffer element types**: Q8_0, Q4_0, Q4_1, Q5_x, Q*_K, MXFP4, NVFP4, IQ4_NL / XS
   (the codebook IQ2/IQ3 later).
   - `LoadQuant(buffer, format, element)` dequantises; `DotQuant` uses int8 dot products where the device has them.
   - A GGUF reader in `lib/gfx/lib/Gguf.*`: metadata + tensor table, mmapped data uploaded as storage.
4. **A decomposition pass per backend**, before fusion / optimisation, as tinygrad does. Each backend declares
   native dtypes:
   - **Vulkan:** shaderFloat16, shaderInt8 / Int16 / Int64, 8- and 16-bit storage, `VK_KHR_shader_integer_dot_product`,
     bf16 on cooperative matrices (VK_KHR_shader_bfloat16), fp8 (EXT_shader_float8).
   - **Metal:** half, short, char, long; bfloat on Apple7+ (MSL 3.1); simdgroup matrices in half / float / bfloat.
   - **WebGPU:** f16 extension only; i64 via pairs.
   - **Software:** everything native in C++ (f16 via F16C where present).

   Anything not native is rewritten to f32 / i32 with encode / decode (fp8 and bf16 rounding exactly as tinygrad's
   reference functions), i64 -> i32 pairs, f64 -> double-single where a GPU lacks f64. **The optimiser then works on
   the decomposed graph,** so fusion and range analysis see through dtypes. Range analysis gains a real use: an i32
   proven < 2^24 can stay in float maths, a u8 load needs no clamp.
5. **Image formats**:
   - **To add:** R8, RG8, R16F, RG16F, R32F, RG32F, R32U, R16U, RGBA16U, RGB10A2, R11G11B10F, plus BC1-7 / ETC2 /
     ASTC as *texture-only* formats (decoded by the hardware; the software backend decodes on upload).
   - **Where to start:** native textures (sampled by hardware) first, heap images (storage words) second.
6. **Tests**:
   - Every dtype round-trips through every backend against the reference encoders (including NaN / inf /
     denormals / saturation per variant).
   - Promotion results.
   - op_bench gets `mem.copy.<dtype>` and `lib.matmul.<dtype>` (f32, f16, bf16, int8, q4_0).

**Order:** typed IR + int types, then f16 / bf16 / fp8 storage + decomposition, then image formats, then quantised
blocks + GGUF reader, then int8 dot / tensor-core dtype pairs in the matmul autotune.

---

## Part 2. HTML / CSS correctness

### What we have (`modules/ui`, ~4.2k lines)

- `Markup.cpp`: a hand-written HTML-ish parser.
- `Document.cpp`: CSS by string splitting, the cascade, layout and input.

Findings from reading it:
- **`display` maps everything to Flex, Grid or None** (`Document.cpp`, `Apply`, the `display` line). `block`,
  `inline`, `inline-block`, `table`, `list-item` all lay out as flex containers. So:
  - **No normal flow:** no block formatting context, no margin collapsing, no floats, no clearance.
  - **No inline formatting context:** text wraps per element (`Wrap()` on one node's text), so
    `<p>some <b>bold</b> text</p>` cannot flow into shared line boxes, and there is no baseline alignment or
    `vertical-align`.
- **The CSS parser splits strings** instead of tokenising (css-syntax-3). Strings, escapes, comments inside values,
  `url()`, nested functions and error recovery differ from browsers. For example, a `}` inside a string ends a block.
- **The cascade:**
  - What exists: specificity is computed and rules apply in order, and `!important` and custom properties
    (`var()`) exist.
  - What is missing: cascade origins (user-agent / user / author), `@layer`, and the specified -> computed -> used
    value stages. Inheritance is per property in code rather than from a property table.
- **The HTML parser** is not the spec tokenizer / tree builder, so implied end tags (`<p>` closing at a block), `<li>`
  auto-closing, raw-text elements (`<style>`, `<script>`, `<textarea>`) and character references in attributes
  differ.

### What Ladybird does (Dec 2026)

- **Layout is in Rust now** (`Libraries/LibWeb/Rust/src/layout/`), one formatting context per file. The layout files
  together are about 25k lines:
  - block (10.7k lines: margin collapsing through clearance, floats);
  - inline (6.2k);
  - line_builder (3k: line boxes, vertical-align, baselines);
  - flex, grid (with grid lanes), table, SVG, MathML.
- **The shared driver** (`formatting_context.rs`) passes a `LayoutInput` with *available space* (definite /
  min-content / max-content) down. It measures intrinsic sizes by laying out under min/max-content constraints, then
  lays out for real.
- **CSS tokenising and value parsing** are in Rust too (`CSS/Parser/RustSyntaxParsing.cpp`,
  `RustValueParsing.cpp`); selectors and rules stay in C++ (`SelectorParsing.cpp`). The cascade is in
  `CSS/StyleComputer.cpp` with explicit `CascadeOrigin`s.
- **HTML**: `HTML/Parser/HTMLParser.cpp` implements the spec tree builder (insertion modes, the adoption agency
  algorithm). The tokenizer follows the spec state machine.
- **Tests** (`Tests/LibWeb`):
  - Counted as files (input and expected output each count): ~34k under `Text/` (DOM / JS output, many imported
    from WPT) and ~9.3k under `Ref/` (reftests: a test page must render pixel-identical to a simpler reference page).
  - ~2.7k under `Layout/` (layout-tree dumps: expected box positions as text).
  - Crash tests, plus a CSS tokenizer suite.

### What Firefox does (Stylo, from Servo)

- **Style is computed in parallel per DOM subtree** (work-stealing). Computed values are grouped into *style structs*
  (font, text, box, position...) shared by reference-counted pointers and copied only when written. Most elements
  share most structs with their parent or siblings.
- **A rule tree** stores the matched rules in cascade order, so elements matching the same rules share the path and
  the computed result.
- **A style sharing cache** lets siblings with the same classes, attributes and state reuse the computed style
  outright.
- **A Bloom filter of ancestors** (tag / id / class hashes) quickly rejects descendant selectors (`.a .b`).
- **Restyle hints**: a change to a class reruns only the selectors that can depend on it.
- These matter for us because a game UI restyles every frame (hover, animations): sharing and invalidation are where
  the time goes, not parsing.

### Plan for a correct, game-sized engine

We cannot match Ladybird's size. Matching the *architecture* is affordable: tokenizer -> tree builder -> cascade
with value stages -> formatting contexts. The order below is by what breaks real pages most often:

1. **css-syntax-3 tokenizer + parser** (the spec algorithm, ~600 lines): correct strings, escapes, comments,
   functions and error recovery. Values are stored as component values, not strings, which also removes the
   per-frame string parsing.
2. **A property table** (name, inherited?, initial value, animation type, parser), driving inheritance,
   `initial` / `inherit` / `unset` / `revert`, and the specified -> computed (-> used at layout) value stages.
3. **Cascade origins + `@layer`**: a user-agent stylesheet for tag defaults, replacing `TagDefaults()` in code.
4. **Normal flow**:
   - **Block formatting context:** margin collapsing (adjacent siblings, parent/first-child, empty blocks), floats and
     clear later.
   - **Inline formatting context with a line builder:** inline boxes split across lines; text runs from several
     elements share line boxes; baseline / `vertical-align`; `white-space`; `text-align` / `justify`.
   - `display` gets its real outer/inner types: block, inline, inline-block, flow-root, flex, grid, list-item,
     contents, none.
5. **Intrinsic sizing done properly**: an available-space model (definite / min-content / max-content), as
   Ladybird's `LayoutInput` does. Flex and grid then take their item sizes from it.
6. **The HTML tokenizer + tree builder** (the spec's insertion modes for the body / table / select subset we use;
   implied end tags; raw text).
7. **Stylo's speedups, where they pay**: style structs shared by pointer, a style sharing cache, an ancestor Bloom
   filter, and class/state-change invalidation instead of restyling everything.

**Tests**:
- Import a WPT subset as reftests (WPT is BSD-3): `css/CSS2/normal-flow`, `css/CSS2/margin-padding-clear`,
  `css/CSS2/linebox`, `css/css-flexbox`, `css/css-grid` basics, `css/css-syntax`, `css/css-cascade`.
- Run them like Ladybird's `Ref/`: render the test and its reference with our engine and compare pixels. This
  needs no browser and runs in CI.
- Add layout-tree dumps (box rectangles as text) for our own pages, so a layout change shows as a text diff.
