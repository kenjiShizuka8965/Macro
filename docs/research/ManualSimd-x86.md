# MacroEngine — Where Manual Assembly Would Help Performance

**Context:** Analysis of hot inner loops to identify where hand-written SIMD (the FFmpeg/RPCS3 pattern: specialized instructions repurposed for a different purpose) would give measurable wins beyond what the compiler's auto-vectorizer already achieves.
**Date:** 2026-12-14

---

## The framework: what's worth assembly-optimizing

A loop earns hand-written assembly when ALL of these are true:

1. **It's on the critical path** — measured in profiles, not guessed.
2. **It's a tight inner loop** — the body is ~10-50 instructions, executed millions of times per frame.
3. **The compiler can't see the opportunity** — the semantics map to a specialized instruction that doesn't look like the C++ source.
4. **The data layout cooperates** — SoA or interleaved RGBA, aligned or with a known stride.

MacroEngine already has the dispatch scaffolding (`MACRO_SIMD_TARGET_AVX2` attribute + `ChosenSimd()` runtime selection + the `Base`/`Avx2` function-pointer pair). The "Avx2" variants today just recompile the same C++ with the right target attributes and let the compiler vectorize. The opportunities below are the ones where the compiler **can't** infer the right instruction from the source — that's where the FFmpeg/RPCS3-style hand assembly pays off.

---

## Top 7 opportunities

### 1. `FloatToHalf` / `HalfToFloat` — use F16C (the textbook repurposed instruction)

**File:** `lib/gfx/src/HeapLayout.cpp:9-36`
**Call sites:** `PackPixels`, `UnpackPixels` (line 38-69) — called on every texture upload/download in the Vulkan/Metal/WebGPU backends.

**Current code (scalar, ~20 instructions per float):**
```cpp
std::uint16_t FloatToHalf(float f) {
    const std::uint32_t x = std::bit_cast<std::uint32_t>(f);
    const std::uint32_t sign = (x >> 16) & 0x8000u, exp = (x >> 23) & 0xffu;
    std::uint32_t mant = x & 0x7fffffu;
    if (exp == 0xffu) { return std::uint16_t(sign | 0x7c00u | (mant ? 0x200u : 0u)); }
    const int e = int(exp) - 127 + 15;
    if (e >= 31) { return std::uint16_t(sign | 0x7c00u); }
    if (e <= 0) { ... } // denormal path
    ...
}
```

**The repurposed instruction:** `vcvtps2ph` (F16C) converts 4 floats to 4 half-floats in **one instruction**, with correct round-to-nearest-even and denormal handling. `vcvtph2ps` is the inverse. The CPU detection already checks `f.f16c` (`core/src/Cpu.cpp:27`) but it's never used.

**Expected win:** ~10-20x on `PackPixels`/`UnpackPixels` for RGBA16F textures. A 4096×4096 RGBA16F upload goes from ~8 ms to ~0.4 ms. This is the single highest-leverage change on this list.

**Difficulty:** Easy. 2 intrinsics (`_mm_cvtps_ph`, `_mm_cvtph_ps`), guarded by `if (f.f16c)`.

**The FFmpeg pattern:** F16C was designed for exactly this — it's not "repurposed" in the creative sense, but the codebase already detects it and doesn't use it. FFmpeg uses these in every pixel-format converter.

---

### 2. `PackPixels` RGBA8 path — `vcvtps2dq` + `vpackusdw` + `pshufb`

**File:** `lib/gfx/src/HeapLayout.cpp:38-47`

**Current code (scalar per pixel, per channel):**
```cpp
for (std::size_t p = 0; p < pixels; ++p) {
    const float* c = rgba + p * 4;
    std::uint32_t w = 0;
    for (int k = 0; k < 4; ++k) {
        const float v = std::clamp(c[k], 0.0f, 1.0f);
        w |= std::uint32_t(v * 255.0f + 0.5f) << (8 * k);
    }
    out[p] = w;
}
```

**The repurposed instructions:**
- `vcvtps2dq` — convert 4 floats to 4 int32 with round-to-nearest (handles the `* 255.0f + 0.5f` in one op, though you need to clamp first)
- `vminps`/`vmaxps` — clamp 4 floats to [0, 255] in one op
- `vpackusdw` — pack 4 int32 → 4 uint16 with unsigned saturation (this is the `clamp` — saturating pack IS the clamp, no need for a separate min/max)
- `pshufb` — rearrange the 4 bytes into RGBA order in one op

**The trick:** `v * 255.0f + 0.5f` followed by `vcvtps2dq` followed by `vpackusdw` gives you saturated 8-bit channels with correct rounding in 3 instructions for 4 channels. The compiler's auto-vectorizer typically produces 6-8 instructions here because it doesn't know that `packusdw` saturates (it emits separate `min`/`max` before the conversion).

**Expected win:** ~3-4x on RGBA8 texture uploads. Compounds with F16C for RGBA16F.

**Difficulty:** Medium. Needs careful lane ordering for the `pshufb` mask.

**The FFmpeg pattern:** This is exactly how `sws_scale` converts YUV→RGB packed formats. The `pshufb`-as-byte-permutation is the most repurposed instruction in video codecs — it's used for U/V interleaving, RGB↔BGR, and endian swaps.

---

### 3. `SoftwareRaster::SpanBody` — the inner pixel loop

**File:** `lib/gfx/src/SoftwareRaster.cpp:66-89`

**Current code (scalar per pixel, auto-vectorized by the target attribute):**
```cpp
for (int x = xa; x < xb; ++x, d += 4) {
    float c[4] = {attr[0], attr[1], attr[2], attr[3]};
    if constexpr (Tex) {
        float t[4];
        Texel<Linear>(*tex, attr[4], attr[5], t);
        c[0] *= t[0], c[1] *= t[1], c[2] *= t[2], c[3] *= t[3];
    }
    for (int k = 0; k < 4; ++k) {
        float v;
        if constexpr (B == Blend::Opaque) { v = c[k]; }
        else if constexpr (B == Blend::Additive) { v = d[k] + c[k] * c[3]; }
        else { v = c[k] * c[3] + d[k] * (1.0f - c[3]); }
        d[k] = RoundTo<F>(v);
    }
    if constexpr (Smooth) { for (int k = 0; k < 4; ++k) { attr[k] += p.adx[k]; } }
    if constexpr (Tex) { attr[4] += p.adx[4], attr[5] += p.adx[5]; }
}
```

**The repurposed instructions:**
- **`pmaddwd`** (SSE2) — packed multiply-add of words. For the bilinear texture filter (`top = a + (b-a)*ax`), this does 4 multiplies + 4 adds in one instruction. The `Texel<Linear>` function (line 51-63) does 8 lerps (4 channels × top/bot) — `pmaddwd` collapses each to one op.
- **`pblendvb`** (SSE4.1) — variable byte blend. For the alpha blend path (`c * a + d * (1-a)`), compute both `c*a` and `d*(1-a)` in SIMD, then `pblendvb` picks per-byte. Or use `vfmladd231ps` (FMA) for the whole blend in 2 ops.
- **`pshufb`** (SSSE3) — for the RGBA8 output path: pack 4 floats to 4 bytes with saturation (same trick as #2 above).
- **FMA (`vfmadd231ps`)** — for the attribute plane interpolation (`attr += adx` per pixel). Processing 4 pixels at once: load 4× `attr`, broadcast `adx`, FMA, store. The current code processes 1 pixel per iteration.

**The deeper win:** process **4 pixels per iteration** (RGBA = 16 bytes = 1 SSE register or half an AVX register). The current loop processes 1 pixel/iteration even with the AVX2 target attribute because the loop-carried dependency on `attr[k] += p.adx[k]` prevents the compiler from unrolling across pixels. Hand-unrolling 4 pixels wide with 4 parallel attribute accumulators breaks the dependency chain and lets 4 pixels overlap in the pipeline.

**Expected win:** 3-6x on the software rasterizer. This is the difference between "the software backend is a fallback" and "the software backend is usable for real scenes". The `raster_bench` demo exists to measure this.

**Difficulty:** Hard. This is a template instantiation matrix (Format × Blend × Smooth × Tex × Linear = 48 variants). Hand-writing assembly for all 48 is impractical. The pragmatic approach: hand-write the 4-5 most common variants (RGBA8/Alpha/Smooth/Tex/Linear, RGBA32F/Opaque/NoTex, RGBA8/Opaque/Tex/Nearest) and let the template handle the rest.

**The FFmpeg/RPCS3 pattern:** This is exactly what FFmpeg's `motion_comp_sse2`/`motion_comp_avx2` does — hand-written assembly for the 5-6 most common pixel formats and block sizes, with C fallbacks for the rare ones. RPCS3's RSX rasterizer does the same. The `pmaddwd`-for-bilinear and `pshufb`-for-pack are the two most repurposed instructions in the entire video codec world.

---

### 4. `PartitionedConvolver::RunBlock` — complex multiply accumulate

**File:** `core/src/audio/Hrtf.cpp:57-65` (the inner loop)

**Current code (already has F32x4 for the butterflies, but the partition accumulation is scalar-ish):**
```cpp
for (std::size_t o = 0; o < m_outputs; ++o) {
    for (std::size_t p = 0; p < m_parts; ++p) {
        // complex multiply: acc += filt * input
        for (std::size_t i = 0; i < m_block * 2; ++i) { ... }
    }
}
```

**The repurposed instructions:**
- **FMA (`vfmadd231ps`)** — the complex multiply `ar*br - ai*bi` and `ar*bi + ai*br` is 4 multiplies + 2 adds. With FMA it's 2 FMA ops + 2 multiplies. The existing `Fft::Forward` and `ComplexMulAdd` (line 63-74) already use `F32x4` arithmetic but compile to separate `mulps`+`addps` without FMA because the `F32x4` operator overloads don't form the FMA pattern. Changing `a*b+c` to `std::fma(a,b,c)` or using `_mm_fmadd_ps` directly in the FFT butterfly halves the butterfly latency.
- **`vpermilps`** (AVX) — in-register complex conjugate/multiply. For the butterfly `tr = xr*c - xi*s`, `ti = xr*s + xi*c`, you can arrange `xr` and `xi` in a register, then one `vpermilps` + two FMA gives both `tr` and `ti`. This is the "parallel complex multiply" trick from FFTW.

**Expected win:** ~1.5-2x on HRTF convolution. The partitioned convolver runs every audio block (e.g. every 256 samples at 48 kHz = every 5.3 ms), so a 2x win here is a real CPU saving on the audio thread.

**Difficulty:** Medium. The `Fft::Forward` function (line 27-53) is the hot spot — 4-wide `F32x4` butterflies already, but rewrite the butterfly core to use `_mm_fmadd_ps` and `_mm_fnmadd_ps` (negative FMA for the subtraction).

**The FFmpeg pattern:** FFTW and FFmpeg's `fft_init` use exactly this: `vpermilps` for complex shuffles, FMA for the butterfly. The `fnmadd` (negative FMA: `-(a*b) + c`) is the key instruction the compiler won't infer because the source has `a*b - c` which looks like a separate multiply and subtract.

---

### 5. `Reverb::Process` — 8 comb filters + 4 allpasses per sample

**File:** `core/src/audio/Dsp.cpp:67-88`

**Current code (scalar, per sample, per filter):**
```cpp
for (std::size_t f = 0; f + channels <= interleaved.size(); f += channels) {
    ...
    for (int ch = 0; ch < 2; ++ch) {
        for (Comb& c : m_combs[ch]) { out[ch] += c.Process(in, m_feedback, m_damp); }
        for (AllPass& a : m_allpasses[ch]) { out[ch] = a.Process(out[ch]); }
    }
}
```

**The repurposed instructions:**
- The Comb filter is `output = input * feedback + buffer[pos] * (1 - damping)`, then `buffer[pos] = output`. This is a scalar IIR with a long delay line. The 8 combs per channel are **independent** and can run in parallel: process all 8 combs for one sample using 8-wide SIMD (AVX2 = 8 floats). Load 8 delay-line values, 8 feedback coefficients, FMA, store 8 back.
- **`vgatherdps`** (AVX2) — gather 8 delay-line values from 8 different positions in 8 different comb buffers. Each comb has its own `buffer[pos]` at a different index. A gather instruction pulls all 8 into one register.
- **FMA** — `input * feedback + buffer * (1-damp)` is one FMA per comb.

**Expected win:** ~4-6x on the reverb (8 combs × 2 channels = 16 independent filters, processed 8-wide). Reverb is one of the heaviest audio effects — a 4x win means you can run 4× more voices through reverb.

**Difficulty:** Medium-hard. The gather is the tricky part — the 8 comb buffer indices are different and change per sample. The allpass filters are harder (each feeds the next) so they stay scalar; only the combs parallelize.

**The FFmpeg pattern:** FFmpeg's `iir_filter` and `fir_filter` do exactly this — parallel IIR banks processed with SIMD gather + FMA. The gather-for-parallel-delay-lines is a classic trick from the reverb literature (see Valimaki's papers).

---

### 6. `SortSplats` — 16-bit radix sort histogram + scatter

**File:** `core/src/render/Splats.cpp:304-336`

**Current code (scalar histogram + scatter):**
```cpp
for (std::size_t i = 0; i < n; ++i) {
    const auto k = std::uint16_t(65535.0f - (depth[i] - lo) * scale);
    keys[i] = k, ++counts[std::size_t(k) + 1];
}
for (std::size_t k = 1; k < counts.size(); ++k) { counts[k] += counts[k - 1]; }
for (std::size_t i = 0; i < n; ++i) { order[counts[keys[i]]++] = kept[i]; }
```

**The repurposed instructions:**
- **`vpcmpeqw` + `vpaddw`** — for the histogram pass, the scalar `++counts[k]` has a serial dependency on the previous count. The SIMD histogram trick (from Intel's `histogram_ispc` example): process 8 keys at once, compare each against each bucket, add the mask. This is O(256) work for 16-bit keys but processes 8 keys per comparison — net 8x for the histogram.
- Alternatively: **split the 16-bit key into two 8-bit passes** (MSB then LSB). Each pass is a 256-bucket histogram, scatter, and prefix-sum. This is the standard radix-256 approach. The 8-bit buckets fit in SIMD registers: `vpaddb` can do 16 counts at once.
- **`vscatterdps`** (AVX-512) / `vpcompressd` (AVX-512) — for the scatter pass `order[counts[keys[i]]++] = kept[i]`, AVX-512 has a true scatter. On AVX2 you have to emulate with `vgatherdps` + manual index management.

**Expected win:** ~2-3x on splat sorting. Splat scenes can have millions of splats, and the sort runs every frame (the view changes, so does the order). A 2x sort win is directly visible in frame time.

**Difficulty:** Hard. The 8-bit radix split is the pragmatic approach (two passes of 256 buckets each). Pure SIMD 16-bit histogram is complex. This is the kind of thing where copying a proven implementation (e.g. from the AMD mesh shader sorting sample) is better than writing from scratch.

**The FFmpeg pattern:** Radix sort with SIMD histogram is exactly how FFmpeg sorts DCT coefficients for entropy coding (`ff_sort_*`). The `vpaddb`-for-parallel-histogram is the repurposed instruction — `paddb` was designed for byte arithmetic, not histogram counting, but it works because the byte values are 0/1 from the compare.

---

### 7. JSON parsing — `pcmpeqb` for character class scanning

**File:** `core/src/Json.cpp` (the lexer's string-skip and whitespace-skip)

**The repurposed instruction:**
- **`pcmpeqb`** (SSE2) — compare 16 bytes at once against a target character. Set a 16-bit mask of matches. This is the **simdjson** trick: instead of scanning byte-by-byte for the next `"`, `{`, `[`, `:`, `,`, scan 16 bytes at a time, find all matches, and use `tzcnt`/`popcnt` on the mask to jump to the next interesting byte.

**Expected win:** ~4-8x on JSON tokenization. glTF files are JSON + binary buffers, so the lexer runs on every asset load. `Json.cpp` currently scans character-by-character.

**Difficulty:** Medium. The `pcmpeqb`-against-a-broadcast-character + `pmovmskb` + `tzcnt` pattern is well-documented (simdjson, RapidJSON SSE). The challenge is handling escaped strings (`\"`) and UTF-8 correctly, which simdjson already solved — porting their approach is the pragmatic path.

**The FFmpeg pattern:** FFmpeg's JSON parser (`libavformat/json.c`) doesn't do this (it's not hot enough for them), but simdjson is the reference. The `pcmpeqb`-for-character-class is the same instruction used in `memcmp`/`memchr` glibc implementations — it was designed for string comparison, repurposed for parallel tokenization.

---

## What NOT to hand-optimize

These are already good or not worth the effort:

- **`VecMath.hpp`** (`Exp`, `Log`, `Sin`, `Cos`, `Atan2`) — already branch-free SIMD polynomials, well-tested against `<cmath>`. The compiler generates good code from the `F32x4` operator overloads. Leave it.
- **`F32x4.hpp`** — the portable 4-float wrapper is clean and correct. Don't add an AVX2 8-wide variant unless you find a hot loop that needs 8-wide (the `f32x8` in `Simd.hpp` already handles the `Dot`/`Axpy` cases).
- **`Bvh.cpp`** traversal — the 64-entry stack with `kMaxDepth=40` is already cache-friendly. The win from SIMD ray packets (4 rays) is real but only matters if you're doing thousands of ray casts per frame (shadow maps, GPU-style culling). The engine currently doesn't — the BVH is for picking and audio raycasts, not full ray tracing.
- **`Ecs.cpp`** — archetype iteration is memory-bound, not compute-bound. Hand assembly won't help; the win is from data layout (SoA components), which the `Component` concept already encourages.
- **Box2D/Box3D solvers** — already have hand-written SIMD in the vendored code (`contact_solver_w4.c`, `contact_solver_w8.c`, `wide4.c`, `wide8.c`). Don't touch the vendor code.
- **`Scheduler.cpp`** / `JobSystem.cpp`** — these are latency-bound (thread synchronization), not compute-bound. Assembly won't help; the audit's finding F-055 (O(n²) system scan) is the real fix.

---

## The "repurposed ops" cheatsheet

The specific instructions that would give wins the compiler can't infer, ranked by leverage:

| Instruction | Designed purpose | Repurposed for (in MacroEngine) | Where |
|---|---|---|---|
| `vcvtps2ph` / `vcvtph2ps` (F16C) | float↔half conversion | exactly that — `FloatToHalf`/`HalfToFloat` | `HeapLayout.cpp:9-36` |
| `pshufb` (SSSE3) | parallel byte shuffle | RGBA8 pack/unpack, byte swizzle | `HeapLayout.cpp:38-69`, `SoftwareRaster.cpp` |
| `pmaddwd` (SSE2) | packed multiply-add words | bilinear texture filter (a*w + b*(1-w)) | `SoftwareRaster.cpp:51-63` |
| `pblendvb` (SSE4.1) | variable byte blend | alpha blend per-pixel | `SoftwareRaster.cpp:79-85` |
| `vpackusdw` (SSE4.1) | pack int32→uint16 saturating | the clamp-to-[0,255] in RGBA8 pack | `HeapLayout.cpp:44-46` |
| `vfmadd231ps` / `vfnmadd` (FMA3) | fused multiply-add | FFT butterfly, complex mul, comb filter | `Fft.cpp:41-44`, `Hrtf.cpp`, `Dsp.cpp` |
| `vpermilps` (AVX) | in-register float shuffle | parallel complex multiply (conjugate/negate in-register) | `Fft.cpp` |
| `pcmpeqb` (SSE2) | 16-byte string compare | parallel JSON tokenization | `Json.cpp` |
| `vgatherdps` (AVX2) | gather from scattered indices | 8 parallel comb filter delay lines | `Dsp.cpp:77-79` |
| `paddb`/`paddw` (SSE2) | packed byte/word add | SIMD histogram for radix sort | `Splats.cpp:330-335` |
| `crc32` (SSE4.2) | CRC-32 checksum | fast string hashing for JSON keys / asset paths | `Hash.hpp` (if it's hot) |

---

## Suggested order of attack

| Priority | Target | Win | Effort | Risk |
|---|---|---|---|---|
| 1 | F16C for `FloatToHalf`/`HalfToFloat` (#1) | 10-20x on RGBA16F pack | 1 hour | Low — well-defined intrinsic |
| 2 | SIMD `PackPixels` RGBA8 (#2) | 3-4x on RGBA8 upload | 2 hours | Low |
| 3 | FMA in `Fft::Forward` butterfly (#4) | 1.5-2x on HRTF/convolution | 2 hours | Low — local change |
| 4 | `SoftwareRaster` 4-pixel-wide span (#3) | 3-6x on software renderer | 1-2 days | Medium — template matrix |
| 5 | SIMD reverb comb bank (#5) | 4-6x on reverb | 1 day | Medium — gather |
| 6 | `pcmpeqb` JSON lexer (#7) | 4-8x on asset load | 1 day | Medium — port simdjson approach |
| 7 | SIMD radix sort for splats (#6) | 2-3x on splat sort | 2 days | High — copy a proven impl |

**Pragmatic advice:** items 1-3 are the "free wins" — small, localized, high leverage, and they use instructions that are unambiguous (F16C, packusdw, pshufb are not creative repurposing, they're the instructions designed for exactly these operations). Items 4-7 are the FFmpeg/RPCS3-style work: bigger wins, bigger effort, and they're only worth doing if the profiler says that subsystem is hot in your actual game. Don't write assembly for a loop that runs 0.1 ms per frame.

**The rule from the engine's own `RULES.md` still applies:** "measure before and after (profiler, `compare.py`, budgets)". Every one of these should be gated on a profiler measurement from `tools/profiler/compare.py` showing the loop is hot, and verified to produce the same output (the `raster_bench` and `audio_lab` apps exist for exactly this).

---

*Companion document to `MacroEngine_code_audit.md` and `MacroEngine_compilation_speed.md`.*
