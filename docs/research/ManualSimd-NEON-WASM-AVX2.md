# MacroEngine — Manual Assembly: NEON, WASM & 256-bit AVX2 Companions

**Context:** Companion to `MacroEngine_manual_assembly.md` (which covers x86 SSE/AVX/F16C at the 128-bit level). This document expands NEON coverage significantly, keeps the WASM mapping, and adds a dedicated **256-bit AVX2 explicit backend** section.
**Date:** 2026-12-14

---

## ISA summary across all four targets

| Feature | x86 SSE (128) | x86 AVX2 (256) | ARM NEON (128) | WASM SIMD128 (128) |
|---|---|---|---|---|
| Vector width | 128-bit | 256-bit | 128-bit (SVE optional) | 128-bit only |
| Float↔half (FP16) | F16C (`vcvtps2ph`) | F16C (same) | FP16 ext (`vcvt_f16_f32`, v8.2a) | **None** — bit-twiddle in `i32x4` |
| Saturating pack | `vpackusdw` + `pshufb` | `vpackusdw` ymm (per-lane) | `vqmovun_s16` (cleanest) | `i8x16_narrow_i16x8_s` |
| Byte shuffle | `pshufb` (SSSE3) | `vpshufb` ymm (**per 128-lane**) | `vqtbl1q_u8` | `i8x16_shuffle` (immediate) |
| Byte shuffle (cross-lane) | n/a | `vperm2i128` | `vextq_u8` | n/a (only 1 lane) |
| Bitwise select (blend) | `pblendvb` | `vblendvps` | `vbslq_f32` (cleanest) | `v128_bitselect` |
| FMA | `vfmadd231ps` (FMA3) | `vfmadd256ps` | `vfmlaq_f32` (v8.2a) | `f32x4_qfma` (relaxed) |
| Negative FMA | `vfnmadd231ps` | `vfnmadd256ps` | `vfmsq_f32` | `f32x4_qfms` (relaxed) |
| Complex multiply | manual (shuffle+FMA) | manual | **`vcmlaq_f32`** (v8.3a FCMA!) | manual |
| Lane permutation | `vpermilps` | `vpermps` (indexed) | `vrev64q` / `vextq` / `tbl` | `f32x4_shuffle` |
| Cross-lane permute | n/a | `vperm2f128` / `vpermps` | `vextq` (adjacent) | n/a |
| Gather (scattered load) | n/a | **`vgatherdps`** | **None** (SVE only) | **None** |
| Mask extraction | `pmovmskb` (16-bit) | `vpmovmskb` (32-bit) | `vshrn`+`vget_lane` (awkward) | **`i8x16_bitmask`** (clean) |
| Int8 dot product | n/a | n/a | `vdotq_s32` (v8.4a DOTPROD) | `i32x4_dot_i16x8_s` (relaxed) |
| Int8 matrix mul | n/a | n/a | `vsmmlaq_s32` (v8.6a I8MM) | n/a |
| Reciprocal estimate | `rcpps` (12-bit) | `vrcpps` (12-bit) | `vrecpeq_f32` (8-bit) | n/a |
| Recip sqrt estimate | `rsqrtps` (12-bit) | `vrsqrtps` (12-bit) | `vrsqrteq_f32` (8-bit) | n/a |
| Horizontal sum | manual (shuffles) | manual (2× faster) | **`vaddvq_f32`** (one op) | `f32x4_extract_lane` sum |
| Non-temporal store | `movntps` | `vmovntps` | n/a | n/a |

---

## Part 1 — Deep NEON optimization guide

### NEON instruction catalog by ARMv8.x extension

MacroEngine's `Cpu::Detect()` currently checks `neon` only. To use the deeper NEON features, extend `CpuFeatures` and detect each extension separately.

#### ARMv8.0 baseline (always available on AArch64)

These are the core NEON instructions — always present on any 64-bit ARM target:

| Instruction | Purpose | MacroEngine use |
|---|---|---|
| `vld1q_f32` / `vst1q_f32` | contiguous load/store | already in `F32x4::Load`/`Store` |
| `vld2q_f32` / `vst2q_f32` | 2-way deinterleave (stereo audio L/R) | **new** — reverb, binaural |
| `vld3q_f32` / `vst3q_f32` | 3-way deinterleave (RGB, no alpha) | **new** — mesh vertex RGB |
| `vld4q_f32` / `vst4q_f32` | 4-way deinterleave (RGBA) | **new** — software rasterizer |
| `vld4q_u8` / `vst4q_u8` | 4-way deinterleave bytes (RGBA8) | **new** — texture pack/unpack |
| `vuzpq_f32` / `vzipq_f32` | deinterleave/interleave pairs | **new** — FFT even/odd split |
| `vtrnq_f32` | transpose 4×4 | **new** — matrix ops |
| `vrev64q_f32` | reverse within 64-bit halves | **new** — complex multiply conjugate |
| `vextq_f32` | extract adjacent lanes | **new** — shift/rotate register |
| `vbslq_f32` | bitwise select | already in `Select` |
| `vaddvq_f32` | horizontal sum (4 → 1) | already in `SumLanes` |
| `vmaxvq_f32` / `vminvq_f32` | horizontal max/min | **new** — splat depth bounds |
| `vpaddq_f32` | pairwise add (4 → 2) | **new** — reduction |
| `vpmaxq_f32` / `vpminq_f32` | pairwise max/min | **new** — bounding box |
| `vqmovun_s16` / `vqmovn_s16` | saturating narrow | **new** — RGBA8 pack |
| `vqtbl1q_u8` | 16-byte table lookup | **new** — byte LUT, JSON scan |
| `vqtbx1q_u8` | table lookup with extend (for >16-byte LUTs) | **new** — 32-byte LUT via 2 tables |
| `vrecpeq_f32` | reciprocal estimate (8-bit) + Newton step | **new** — fast 1/x |
| `vrsqrteq_f32` | reciprocal sqrt estimate (8-bit) | **new** — fast 1/sqrt for normalization |
| `vcvtq_s32_f32` | float→int32 (truncating) | already in `TruncToInt` |

**Key insight — the deinterleaving loads are NEON's superpower.** `vld4q_f32` loads 16 floats and separates them into 4 registers (all R values, all G, all B, all A) in a single instruction. x86 needs `pshufb` + `punpck` chains (3-4 ops) to do the same. WASM needs `i8x16_shuffle` chains. This is the single biggest reason the software rasterizer can be faster on NEON than on x86 SSE2.

#### ARMv8.1a (rounding converts, atomic)

| Instruction | Purpose | MacroEngine use |
|---|---|---|
| `vcvtpq_s32_f32` | float→int32 with round-to-nearest-even | **new** — RGBA8 pack (no +0.5 needed) |
| `vcvtpq_u32_f32` | float→uint32 rounding | **new** — pack |
| `vrndq_f32` | round to nearest-even (float) | **new** — `RoundTo<F>` |
| `vrndaq_f32` | round away from zero | **new** |
| `vrndmq_f32` | round toward minus infinity | **new** — `Floor` |
| `vrndpq_f32` | round toward plus infinity | **new** — `Ceil` |
| `vrndiq_f32` | round to integer (ties to even) | **new** |
| `vrndxq_f32` | round using current rounding mode | **new** |

**Detection:** `getauxval(AT_HWCAP) & HWCAP_ATOMICS` (Linux), or always-on on Apple silicon (A11+).

#### ARMv8.2a — FP16 and FMA (the big wins)

| Instruction | Purpose | MacroEngine use |
|---|---|---|
| `vcvt_f16_f32` | 4 floats → 4 half-floats | **new** — `FloatToHalf` (10-20x) |
| `vcvt_f32_f16` | 4 half-floats → 4 floats | **new** — `HalfToFloat` (10-20x) |
| `vfmlaq_f32(acc, a, b)` | `acc + a*b` fused | **new** — FFT butterfly, comb filter |
| `vfmsq_f32(acc, a, b)` | `acc - a*b` fused | **new** — FFT negative butterfly |
| `vfmlaq_lane_f32` | FMA with scalar lane | **new** — bilinear weight broadcast |
| `vfminq_f32` / `vfmaxq_f32` | min/max with NaN propagation | **new** |
| `vminnmq_f32` / `vmaxnmq_f32` | NaN-suppressing min/max | **new** — audio (silence NaNs) |

**Detection:**
- Linux/Android: `getauxval(AT_HWCAP) & HWCAP_FPHP` (FP16), `HWCAP_ASIMDFHM` (FMA)
- macOS/iOS: `sysctlbyname("hw.optional.arm.FEAT_FP16", ...)`, `hw.optional.arm.FEAT_FHM`
- Apple silicon: A11+ (2017 iPhone 8/X) has both. M1+ has both.

#### ARMv8.3a — FCMA (complex multiply — the FFT superpower)

| Instruction | Purpose | MacroEngine use |
|---|---|---|
| `vcmlaq_f32(acc, a, b)` | complex multiply-accumulate (0° rotation) | **new** — FFT butterfly |
| `vcmlaq_rot90_f32` | complex mul with 90° rotation (imaginary cross) | **new** — FFT |
| `vcmlaq_rot180_f32` | complex mul with 180° rotation | **new** — FFT conjugate |
| `vcmlaq_rot270_f32` | complex mul with 270° rotation | **new** — FFT inverse |

**Why this is huge:** the FFT butterfly `tr = xr*c - xi*s, ti = xr*s + xi*c` is a single complex multiply. `vcmlaq_f32` + `vcmlaq_rot90_f32` does the entire butterfly (both real and imaginary output) in **2 instructions** instead of 4 multiplies + 2 adds. This is a 2-3x FFT win that x86 cannot match — x86 needs `vpermilps` + 2 FMA to achieve the same.

**Detection:** `getauxval(AT_HWCAP) & HWCAP_FCMA` (Linux), `hw.optional.arm.FEAT_FCMA` (macOS). Apple A11+ has it.

#### ARMv8.4a — DOTPROD (int8 dot product)

| Instruction | Purpose | MacroEngine use |
|---|---|---|
| `vdotq_s32(a, b)` | int8×int8 dot product → int32 × 4 | **new** — if ML inference is added |
| `vdotq_lane_s32(a, b, lane)` | dot product with one lane of b | **new** |
| `vusdotq_s32(a_u8, b_s8)` | uint8×int8 dot → int32 | **new** — palette quantization |

**Relevance:** only matters if MacroEngine adds ML inference (neural-rendered splats, AI upscaling, RL policy networks). The `simd::MatVec` in `Simd.hpp` is float; if it's ever quantized to int8 for inference, DOTPROD gives 4×4 int8 MAC per instruction.

**Detection:** `getauxval(AT_HWCAP2) & HWCAP2_ASIMDDP` (Linux), `hw.optional.arm.FEAT_DotProd` (macOS). Apple A13+ (2019).

#### ARMv8.6a — I8MM (int8 matrix multiply)

| Instruction | Purpose | MacroEngine use |
|---|---|---|
| `vsmmlaq_s32(acc, a_s8, b_s8)` | 2×2 int8 matrix multiply → 2×2 int32 | **new** — ML weight matrices |
| `vusmmlaq_s32(acc, a_u8, b_s8)` | uint8×int8 2×2 matrix mul | **new** — quantized inference |

**Relevance:** same as DOTPROD — only for ML. One instruction does a 2×2 matrix multiply of int8 operands producing int32 results. A 4×4 weight tile takes 4 instructions. This is the ARM equivalent of x86 VNNI's `vpdpbusd`.

**Detection:** `getauxval(AT_HWCAP2) & HWCAP2_I8MM` (Linux), `hw.optional.arm.FEAT_I8MM` (macOS). Apple M1+.

### New NEON-specific opportunities (beyond the original 7)

#### N-1. FCMA complex multiply for FFT (ARMv8.3a) — 2-3x on FFT

**File:** `core/src/simd/Fft.cpp:38-44`

```cpp
// Current: 4 multiplies + 2 adds per butterfly
const F32x4 tr = xr * c - xi * sn;
const F32x4 ti = xr * sn + xi * c;

// With FCMA (ARMv8.3a): 2 instructions, interleaved [xr,xi] and [c,s]
// Load [xr0, xi0, xr1, xi1, ...] and [c0, s0, c1, s1, ...]
float32x4_t acc_tr = vdupq_n_f32(0);
float32x4_t acc_ti = vdupq_n_f32(0);
acc_tr = vcmlaq_f32(acc_tr, x_ri, c_s);           // tr = xr*c (real part)
acc_tr = vcmlaq_rot90_f32(acc_tr, x_ri, c_s);     // tr += -xi*s (rotation 90°)
acc_ti = vcmlaq_rot90_f32(acc_ti, x_ri, c_s);     // ti = xr*s
acc_ti = vcmlaq_rot180_f32(acc_ti, x_ri, c_s);    // ti += xi*c
```

Actually the cleanest form: arrange the data as `[xr, xi]` interleaved, twiddle as `[c, s]` interleaved. Then:
```cpp
float32x4_t res = vcmlaq_rot90_f32(vcmlaq_f32(vdupq_n_f32(0), x_ri, w_cs), x_ri, w_cs);
// res = [tr, ti, tr, ti] — both outputs in one register
```

**Win:** 2-3x on the FFT butterfly. Apple A11+ and any ARMv8.3a+ target. This is the single biggest NEON-only win — x86 has no equivalent.

#### N-2. Deinterleaving loads for the software rasterizer — the RGBA→SoA transform

**File:** `lib/gfx/src/SoftwareRaster.cpp:66-89`

The current loop loads one pixel (RGBA, 4 floats) per iteration and processes it scalar. The NEON approach: load 4 pixels at once with `vld4q_f32`, which separates them into 4 SoA registers (R-regs, G-regs, B-regs, A-regs), then process 4 pixels in parallel.

```cpp
// Load 4 RGBA pixels (16 floats) → 4 SoA registers in ONE instruction:
float32x4x4_t rgba = vld4q_f32(src);  // rgba.val[0]=R, [1]=G, [2]=B, [3]=A
// Now apply the same operation to all 4 pixels simultaneously:
rgba.val[0] = vmlaq_n_f32(rgba.val[0], rgba.val[0], 255.0f);  // R * 255
rgba.val[1] = vmlaq_n_f32(rgba.val[1], rgba.val[1], 255.0f);  // G * 255
// ... or with FMA (ARMv8.2a):
rgba.val[0] = vfmlaq_n_f32(rgba.val[0], rgba.val[0], 255.0f);
// Store back (interleaving store):
vst4q_f32(dst, rgba);
```

**For the bilinear texture fetch** (`SoftwareRaster.cpp:51-63`): load 4 texels with `vld4q_f32`, apply the bilinear weights with `vfmlaq_lane_f32` (FMA by a scalar lane — the weight is one float, applied to 4 channels). This collapses the 8-lerp inner loop to 4 FMA ops.

**Win:** 3-6x on the span loop. NEON-only (x86 needs `pshufb` chains, WASM needs `i8x16_shuffle` chains to achieve the same deinterleave).

**The `vld4q_u8` variant** for RGBA8 textures: loads 16 bytes and deinterleaves into 4 `uint8x16_t` registers (R-channel, G-channel, B-channel, A-channel, each 16 bytes wide = 16 pixels). Then `vmovl_u8` widens to u16, `vmovl_u16` widens to u32, `vcvtq_f32_u32` converts to float. The whole RGBA8→float-SoA pipeline is 5-6 instructions for 16 pixels.

#### N-3. `vld2q_f32` for stereo audio — the reverb and binaural paths

**File:** `core/src/audio/Dsp.cpp:67-88` (Reverb::Process), `core/src/audio/Dsp.cpp:182-191` (SphericalHeadBinaural::Process)

Audio data is interleaved L/R. The current code processes one sample at a time with scalar `interleaved[f]` and `interleaved[f+1]`. With `vld2q_f32`:

```cpp
// Load 4 stereo frames (8 floats) → 2 SoA registers in one instruction:
float32x4x2_t stereo = vld2q_f32(interleaved + f);
// stereo.val[0] = [L0, L1, L2, L3], stereo.val[1] = [R0, R1, R2, R3]
// Process left and right independently, 4 samples at a time:
stereo.val[0] = ProcessLeft4(stereo.val[0]);  // 4-wide comb filter
stereo.val[1] = ProcessRight4(stereo.val[1]);
// Store back interleaved:
vst2q_f32(out + f, stereo);
```

**Win:** 2-4x on stereo audio DSP. This is the cleanest way to vectorize interleaved audio — no manual deinterleave/interleave shuffles needed.

#### N-4. Reciprocal estimates for normalization — `vrecpeq_f32` + Newton step

**File:** `core/src/render/Splats.cpp:290` (depth divide), any normalization in `Math3D.hpp`

```cpp
// Current: full float division
depth[i] = -(r[0]*x + r[1]*y + r[2]*z + r[3]) / w;  // 1 div

// NEON: reciprocal estimate + 1 Newton-Raphson refinement (gives ~22-bit accuracy)
float32x4_t w = vld1q_f32(ws);          // 4 w values
float32x4_t recip = vrecpeq_f32(w);     // 8-bit estimate
recip = vmulq_f32(recip, vrecpsq_f32(recip, w));  // Newton step → 22-bit
float32x4_t result = vmulq_f32(numerator, recip);  // 22-bit accurate division
```

**Win:** 4-6x on division-heavy code (perspective divide, quaternion normalize, AABB center calc). The estimate is 8-bit (1/256 accuracy); one Newton step gives ~22-bit (enough for graphics). Two Newton steps give full float precision.

**Trade-off:** only safe where ~22-bit accuracy is acceptable (graphics, audio). Don't use for deterministic RL replay or financial math.

#### N-5. `vqtbl1q_u8` as a parallel LUT — palette lookup, JSON character class

**File:** `core/src/Json.cpp` (lexer), any palette/index lookup

```cpp
// Build a 16-entry LUT: byte value → class (0 or 1)
uint8_t lut[16] = {0};
lut[' '] = 1; lut['\t'] = 1; lut['\r'] = 1; lut['\n'] = 1;
uint8x16_t lut_v = vld1q_u8(lut);
// For each of 16 bytes, look up its class:
uint8x16_t keys = vld1q_u8(json + pos);       // 16 bytes of JSON
uint8x16_t isWs = vqtbl1q_u8(lut_v, keys);    // 1 if whitespace, 0 otherwise
// For >16-entry LUTs (256-byte ASCII table), use vqtbl4q_u8 (4 tables):
uint8x16x4_t full_lut = ...; // 4×16 = 64 bytes; use vqtbx1q_u8 to chain for 256
uint8x16_t class_ = vqtbl4q_u8(full_lut, keys);  // full ASCII class lookup
```

**Win:** 4-8x on JSON tokenization (the simdjson approach). NEON's `vqtbl1q_u8` is the exact equivalent of x86 `pshufb`, but with out-of-range indices returning 0 (cleaner than `pshufb` which sets the high bit).

**For 256-byte LUTs** (full ASCII): ARMv8.1a adds `vqtbl4q_u8` / `vqtbx4q_u8` which index into 4 concatenated 16-byte tables (64 bytes). For a full 256-byte ASCII table, chain 4 `vqtbx1q_u8` calls.

#### N-6. `vuzpq` / `vzipq` for FFT even/odd split — the no-shuffle butterfly

**File:** `core/src/simd/Fft.cpp:35-45`

The FFT butterfly reads `ar[k]` (even) and `br[k]` (odd). If the data is stored interleaved `[even0, odd0, even1, odd1, ...]`, `vuzpq_f32` deinterleaves it into two registers `[even0, even1, even2, even3]` and `[odd0, odd1, odd2, odd3]` in one instruction — no shuffle mask needed.

```cpp
// Instead of loading ar[k..k+3] and br[k..k+3] separately:
float32x4x2_t eo = vuzpq_f32(vld1q_f32(data + k), vld1q_f32(data + k + 4));
// eo.val[0] = [even0, even1, even2, even3], eo.val[1] = [odd0, odd1, odd2, odd3]
// Apply butterfly:
eo.val[0] = vaddq_f32(eo.val[0], tr);  // even + twiddle*odd
eo.val[1] = vsubq_f32(eo.val[0], tr);  // even - twiddle*odd (simplified)
// Re-interleave for store:
float32x4x2_t result = vzipq_f32(eo.val[0], eo.val[1]);
vst1q_f32(out + k, result.val[0]);
vst1q_f32(out + k + 4, result.val[1]);
```

**Win:** 1.3-1.5x on FFT when combined with FMA/FCMA. The deinterleave/interleave is free (1 instruction each) vs x86's 2-3 shuffle instructions.

### NEON feature detection — extending `CpuFeatures`

```cpp
// core/include/macro/core/Cpu.hpp — extend the existing struct
struct CpuFeatures {
    // ... existing fields ...
    bool neon = false;
    // New NEON sub-features:
    bool neon_v8_1 = false;   // rounding converts, atomic
    bool fp16 = false;        // ARMv8.2a-FP16 (vcvt_f16_f32)
    bool fma_neon = false;    // ARMv8.2a-FMA (vfmlaq_f32)
    bool fcma = false;        // ARMv8.3a complex multiply (vcmlaq_f32)
    bool dotprod = false;     // ARMv8.4a int8 dot product (vdotq_s32)
    bool i8mm = false;        // ARMv8.6a int8 matrix multiply (vsmmlaq_s32)
    bool wasm_relaxed = false; // WASM relaxed SIMD (host-validated)
};

// core/src/Cpu.cpp — detection
#if defined(__linux__) && (defined(__aarch64__) || defined(__arm__))
#include <sys/auxv.h>
void DetectNeonFeatures(CpuFeatures& f) {
    const unsigned long hw = getauxval(AT_HWCAP);
    const unsigned long hw2 = getauxval(AT_HWCAP2);
    f.neon = (hw & HWCAP_ASIMD) != 0;
    f.fp16 = (hw & HWCAP_FPHP) != 0;
    f.fma_neon = (hw & HWCAP_ASIMDFHM) != 0;
    f.fcma = (hw & HWCAP_FCMA) != 0;
    f.dotprod = (hw2 & HWCAP2_ASIMDDP) != 0;
    f.i8mm = (hw2 & HWCAP2_I8MM) != 0;
}
#elif defined(__APPLE__)
#include <sys/sysctl.h>
void DetectNeonFeatures(CpuFeatures& f) {
    auto yes = [](const char* key) {
        int v = 0; size_t s = sizeof(v);
        sysctlbyname(key, &v, &s, nullptr, 0); return v != 0;
    };
    f.neon = true; // all Apple silicon has NEON
    f.fp16 = yes("hw.optional.arm.FEAT_FP16");
    f.fma_neon = yes("hw.optional.arm.FEAT_FHM"); // note: FHM is half-precision FMA, check naming
    f.fcma = yes("hw.optional.arm.FEAT_FCMA");
    f.dotprod = yes("hw.optional.arm.FEAT_DotProd");
    f.i8mm = yes("hw.optional.arm.FEAT_I8MM");
}
#endif
```

### Dispatch pattern for guarded NEON intrinsics

Since ARMv8.2a+ intrinsics aren't available on ARMv8.0, guard them with `__attribute__((target("+v8.2a")))` and a function-pointer dispatch:

```cpp
// Compile two variants; pick at runtime based on CpuFeatures.
template <bool HasFma, bool HasFcma>
MACRO_FORCE_INLINE void ButterflyBody(float* re, float* im, /* ... */) {
    if constexpr (HasFcma) {
        // vcmlaq path — 2 instructions
    } else if constexpr (HasFma) {
        // vfmlaq/vfmsq path — 4 instructions
    } else {
        // vmulq/vaddq/vsubq path — 6 instructions (ARMv8.0 baseline)
    }
}

__attribute__((target("+v8.3a"))) // compiles only on ARMv8.3a+ toolchains
void ButterflyFcma(float* re, float* im) { ButterflyBody<true, true>(re, im, /*...*/); }

__attribute__((target("+v8.2a")))
void ButterflyFma(float* re, float* im) { ButterflyBody<true, false>(re, im, /*...*/); }

void ButterflyBase(float* re, float* im) { ButterflyBody<false, false>(re, im, /*...*/); }

using ButterflyFn = void(*)(float*, float*);
inline ButterflyFn PickButterfly() {
    static const auto fn = [] {
        const auto f = Cpu::Detect();
        if (f.fcma) return &ButterflyFcma;
        if (f.fma_neon) return &ButterflyFma;
        return &ButterflyBase;
    }();
    return fn;
}
```

This mirrors the existing `MACRO_SIMD_TARGET_AVX2` / `Base` / `Avx2` pattern in `SoftwareRaster.cpp`.

---

## Part 2 — WASM SIMD128 (unchanged from previous)

*(The WASM sections for all 7 opportunities and the relaxed-SIMD recommendation remain as in the previous version of this document. The key points: enable `-mrelaxed-simd` in `build.zig`, feature-detect in the JS shim, use `v128_bitselect` for blends, `i8x16_shuffle` for byte ops, `i8x16_bitmask` for mask extraction, `f32x4_qfma`/`qfms` for FMA. WASM has no FP16 conversion, no gather, and is fixed at 128-bit.)*

---

## Part 3 — 256-bit AVX2 explicit backend

MacroEngine's current 256-bit usage is implicit: the `MACRO_SIMD_TARGET_AVX2` attribute tells the compiler to auto-vectorize into `__m256`, and `f32x8` in `Simd.hpp` is a GCC vector-extension typedef. There are no hand-written AVX2 intrinsics. The opportunities below are the ones where explicit AVX2 intrinsics beat auto-vectorization.

### The 256-bit type design

Extend `F32x4.hpp` with an explicit `F32x8`:

```cpp
// core/include/macro/core/simd/F32x8.hpp (new file)
#pragma once
#include "F32x4.hpp"
#if defined(__AVX2__)
#include <immintrin.h>
namespace macro::simd {
struct F32x8 {
    __m256 v;
    F32x8() = default;
    constexpr F32x8(__m256 n) : v(n) {}
    F32x8(float x) : v(_mm256_set1_ps(x)) {}
    static F32x8 Load(const float* p) { return _mm256_loadu_ps(p); }
    void Store(float* p) const { _mm256_storeu_ps(p, v); }
    F32x4 Low() const { return _mm256_castps256_ps128(v); }
    F32x4 High() const { return _mm256_extractf128_ps(v, 1); }
    static F32x8 FromHalves(F32x4 lo, F32x4 hi) { return _mm256_set_m128(hi.v, lo.v); }
};
inline F32x8 operator+(F32x8 a, F32x8 b) { return _mm256_add_ps(a.v, b.v); }
inline F32x8 operator-(F32x8 a, F32x8 b) { return _mm256_sub_ps(a.v, b.v); }
inline F32x8 operator*(F32x8 a, F32x8 b) { return _mm256_mul_ps(a.v, b.v); }
// FMA (requires -mfma, which AVX2 targets always have):
inline F32x8 MulAdd(F32x8 a, F32x8 b, F32x8 c) { return _mm256_fmadd_ps(a.v, b.v, c.v); }
inline F32x8 MulSub(F32x8 a, F32x8 b, F32x8 c) { return _mm256_fmsub_ps(a.v, b.v, c.v); }       // a*b - c
inline F32x8 NegMulAdd(F32x8 a, F32x8 b, F32x8 c) { return _mm256_fnmadd_ps(a.v, b.v, c.v); }  // -(a*b) + c
inline F32x8 NegMulSub(F32x8 a, F32x8 b, F32x8 c) { return _mm256_fnmsub_ps(a.v, b.v, c.v); }  // -(a*b) - c
// ... comparisons, Min, Max, Select, etc.
} // namespace macro::simd
#endif
```

### AVX2-specific operations that beat auto-vectorization

#### The lane-crossing problem

Most AVX2 instructions operate **per 128-bit lane** — they don't cross the lane boundary. This is the key gotcha that auto-vectorizers handle poorly:

| Instruction | Behavior | Gotcha |
|---|---|---|
| `vpshufb` ymm | per-lane shuffle | shuffle indices 0-15 only; index 16 maps to 0, not to the other lane |
| `vpackusdw` | per-lane pack | output is `[lo_A, lo_B, hi_A, hi_B]` not `[lo_A, hi_A, lo_B, hi_B]` — needs `vperm2i128` |
| `vpunpck*` | per-lane interleave | interleaves within each 128-bit half, not across |
| `vpmovmskb` | full 256-bit mask | works correctly (32-bit output) |

**The fix for `vpshufb` cross-lane:** use `vperm2i128` to move data between lanes after the shuffle, or restructure the algorithm to avoid cross-lane shuffles.

**The fix for `vpackusdw` output order:** insert a `vperm2i128` after the pack:
```cpp
__m256i packed = _mm256_packus_epi16(a, b);  // [a0-7, b0-7, a8-15, b8-15]
packed = _mm256_permute4x64_epi64(packed, _MM_SHUFFLE(3,1,2,0)); // [a0-7, a8-15, b0-7, b8-15]
// or the older 2-lane version:
packed = _mm256_permute2x128_si256(packed, packed, 0x20); // just the low halves
```

#### A-1. 256-wide FMA for FFT and convolution — 2× the 128-bit throughput

**File:** `core/src/simd/Fft.cpp:38-44`

```cpp
// Current (128-bit, 4 butterflies):
const F32x4 c = F32x4::Load(wc + j), sn = F32x4::Load(ws + j);
const F32x4 xr = F32x4::Load(br + j), xi = F32x4::Load(bi + j);
const F32x4 tr = xr * c - xi * sn;  // mul + mul + sub = 3 ops, no FMA
const F32x4 ti = xr * sn + xi * c;  // mul + mul + add = 3 ops

// AVX2+FMA (256-bit, 8 butterflies):
const F32x8 c8 = F32x8::Load(wc + j), sn8 = F32x8::Load(ws + j);
const F32x8 xr8 = F32x8::Load(br + j), xi8 = F32x8::Load(bi + j);
// tr = xr*c - xi*sn → NegMulAdd(xi, sn, Mul(xr, c)) = xr*c - xi*sn (2 FMA ops, 8-wide)
const F32x8 tr8 = NegMulAdd(xi8, sn8, xr8 * c8);
const F32x8 ti8 = MulAdd(xr8, sn8, xi8 * c8);  // ti = xr*sn + xi*c (2 FMA ops, 8-wide)
```

**Win:** 2x over the 128-bit FMA path (8 butterflies per iteration vs 4). Combined with the negative-FMA trick (`fnmadd` = `-(a*b) + c`), the compiler can't infer this from `a*b - c` source — it emits separate `vmulps` + `vsubps`.

#### A-2. `vgatherdps` for the reverb comb bank — the 256-bit gather

**File:** `core/src/audio/Dsp.cpp:77-79`

This is the one opportunity that ONLY exists on AVX2 (no 128-bit equivalent, no NEON, no WASM):

```cpp
// 8 comb filters, each with its own delay index. Gather all 8 delay-line values:
__m256i indices = _mm256_set_epi32(pos7, pos6, pos5, pos4, pos3, pos2, pos1, pos0);
// Each comb buffer is separate; gather from 8 different base addresses using 8 gather ops
// (AVX2 gather uses one index register per gather, not per element):
float* bases[8] = {comb[0].buffer, comb[1].buffer, ..., comb[7].buffer};
__m256 vals[8];
for (int i = 0; i < 8; ++i) {
    vals[i] = _mm256_i32gather_ps(bases[i], indices, 4); // gather 8 from comb[i]
}
// Or restructure to ONE buffer with 8-way stride (same as the NEON recommendation):
// buffer layout: [c0_s0, c1_s0, ..., c7_s0, c0_s1, c1_s1, ..., c7_s1, ...]
__m256 buf = _mm256_loadu_ps(interleaved + pos * 8);  // contiguous load, no gather needed
__m256 out = _mm256_fmadd_ps(_mm256_set1_ps(input), feedback, buf);
_mm256_storeu_ps(interleaved + pos * 8, out);
```

**Win:** 4-6x on the reverb comb bank. **The contiguous-load approach (interleaved layout) is faster than gather even on AVX2** — gather is ~4-8x slower than contiguous load on most Intel/AMD µarchs. Prefer the data-layout restructuring from the NEON section; only use gather if restructuring is impossible.

**Gather performance note:** `vgatherdps` on Skylake (client) is ~12 cycles latency, 4-cycle throughput. On Zen 3+ it's faster (~6 cycles). On Ice Lake / Tiger Lake with AVX-512 it's 2-3x faster. It's never as fast as a contiguous load. Use it only when the data genuinely cannot be restructured.

#### A-3. `vpmovmskb` for 32-byte JSON scanning — 2× the 128-bit scan

**File:** `core/src/Json.cpp`

```cpp
// 128-bit (16 bytes per iteration):
__m128i keys = _mm_loadu_si128(reinterpret_cast<const __m128i*>(json + pos));
__m128i eq = _mm_cmpeq_epi8(keys, _mm_set1_bits8('"'));
unsigned int mask = _mm_movemask_epi8(eq);  // 16-bit mask
int first = _tzcnt_u32(mask);               // first quote position

// 256-bit (32 bytes per iteration):
__m256i keys = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(json + pos));
__m256i eq = _mm256_cmpeq_epi8(keys, _mm256_set1_epi8('"'));
unsigned int mask = _mm256_movemask_epi8(eq);  // 32-bit mask
int first = _tzcnt_u32(mask);                   // first quote in 32 bytes
```

**Win:** 2x over 128-bit. The `vpmovmskb` correctly produces a 32-bit mask across both lanes (unlike `vpshufb` which is per-lane). This is the one operation where AVX2 is unambiguously better than 128-bit SSE without any lane-crossing workaround.

#### A-4. `vmovntps` — non-temporal stores for large texture uploads

**File:** `lib/gfx/src/vulkan/VulkanBackend.cpp:830` (heap memcpy), `lib/gfx/src/HeapLayout.cpp` (PackPixels for large textures)

When writing a large frame heap (multi-MB) that will be read by the GPU and not re-read by the CPU, non-temporal stores bypass the cache to avoid polluting L2/L3:

```cpp
// Current: regular memcpy (caches the data, evicts useful data)
std::memcpy(slot.upload.mapped, staged.data(), staged.size() * 4);

// AVX2 non-temporal store (streaming write, bypasses cache):
const float* src = staged.data();
float* dst = slot.upload.mapped;
std::size_t i = 0;
for (; i + 8 <= staged.size(); i += 8) {
    _mm256_stream_ps(dst + i, _mm256_loadu_ps(src + i));
}
for (; i < staged.size(); ++i) { dst[i] = src[i]; }
_mm_sfence();  // ensure stores are visible before the GPU reads
```

**Win:** 20-40% on large heap uploads (>1 MB) on CPUs with small L3 (common on mobile x86 / older desktops). The data goes directly to memory without filling cache lines that will be evicted before they're read again.

**Caveat:** only beneficial when the write size exceeds the cache (typically > L3 size / 4). For small uploads (<64 KB), regular stores are faster because they hit L1/L2. Add a size threshold.

#### A-5. 256-bit saturating pack for RGBA8 — with the lane-crossing fix

**File:** `lib/gfx/src/HeapLayout.cpp:38-47`

```cpp
// 256-bit: process 8 pixels at once
__m256 v = _mm256_loadu_ps(rgba + p * 4);  // wait — this loads 8 floats = 2 pixels (RGBA each)
// Need to load 8 pixels = 32 floats = 4 ymm registers
// Actually for RGBA8 pack: load 8 pixels' R, G, B, A separately, or use the deinterleave approach

// Pragmatic 256-bit pack (8 channels → 8 bytes):
__m256 floats = _mm256_mul_ps(_mm256_loadu_ps(src), _mm256_set1_ps(255.0f));
__m256i ints = _mm256_cvtps_epi32(floats);          // 8 int32
__m256i shorts = _mm256_packus_epi32(ints, ints);   // 8 uint16 (per-lane! order is wrong)
shorts = _mm256_permutevar8x32_epi32(shorts, _mm256_set_epi32(7,5,3,1,6,4,2,0)); // fix lane order
__m128i bytes = _mm256_castsi256_si128(shorts);     // low 128 bits = 8 bytes
// store 8 bytes
```

**Win:** 2x over 128-bit. The `vpackusdw` lane-ordering gotcha requires the `vpermutevar8x32_epi32` fix — this is the exact case where auto-vectorization fails and hand-written intrinsics win.

#### A-6. `vbroadcastf128` — broadcast a 128-bit value across both lanes

**File:** any matrix-multiply or broadcast-heavy code

```cpp
// Load one RGBA pixel and broadcast it to both 128-bit lanes of a 256-bit register:
__m256 broadcast = _mm256_broadcast_ps(reinterpret_cast<const __m128*>(pixel));
// Both lanes now contain [R, G, B, A]
```

Useful for splat rendering where one splat's color is applied to many pixels. The broadcast is 1 cycle vs 2 for load+duplicate.

### AVX2 dispatch — the `F32x4` → `F32x8` promotion pattern

MacroEngine already has the `Base`/`Avx2` function-pointer pattern. Extend it to choose between 128-bit `F32x4` and 256-bit `F32x8`:

```cpp
// In the hot function:
template <class Vec> void ButterflyBody(float* re, float* im, /*...*/) {
    Vec c = Vec::Load(wc), sn = Vec::Load(ws);
    Vec xr = Vec::Load(br), xi = Vec::Load(bi);
    Vec tr = NegMulAdd(xi, sn, xr * c);
    Vec ti = MulAdd(xr, sn, xi * c);
    // ... store
}

void ButterflyF32x4(float* re, float* im) { ButterflyBody<F32x4>(re, im); }      // 128-bit
MACRO_SIMD_TARGET_AVX2 void ButterflyF32x8(float* re, float* im) { ButterflyBody<F32x8>(re, im); } // 256-bit

using ButterflyFn = void(*)(float*, float*);
inline ButterflyFn PickButterfly() {
    static const auto fn = ChosenSimd() >= SimdLevel::Avx2 ? &ButterflyF32x8 : &ButterflyF32x4;
    return fn;
}
```

This is the same pattern as `SoftwareRaster.cpp:96-101`, just with `F32x8` instead of recompiling the same `F32x4` code with the AVX2 target attribute. The explicit `F32x8` type lets you use the 256-bit intrinsics (`vgatherdps`, `vmovntps`, `vbroadcastf128`) that the attribute approach can't reach.

### When 256-bit is NOT worth it

| Case | Why | Recommendation |
|---|---|---|
| Small arrays (<16 elements) | setup overhead > throughput gain | use 128-bit |
| Loop body is memory-bound | 256-bit doesn't help bandwidth | fix data layout first |
| Heavy cross-lane shuffles | `vperm2f128` / `vperm2i128` overhead eats the gain | restructure to per-lane |
| Zen 2 / older AMD | 256-bit instructions are cracked into 2×128-bit (no real gain) | check `CpuFeatures.avx2` AND the µarch |
| Mobile x86 (Atom, older Celeron) | 256-bit units are slow / power-hungry | use 128-bit SSE |

**On Apple silicon under Rosetta 2:** AVX2 is emulated as 2×128-bit NEON. There's no 256-bit hardware. The `F32x8` code runs but is no faster than `F32x4`. Detect Rosetta at runtime (`sysctl sysctl.proc_translated`) and skip the AVX2 path.

### 256-bit priority list

| Priority | Target | Win (AVX2 over 128-bit SSE) | Effort | Notes |
|---|---|---:|---|---|
| 1 | 256-bit FMA for FFT butterfly (A-1) | 2x | 3 hours | `F32x8` + `fnmadd` |
| 2 | `vpmovmskb` 32-byte JSON scan (A-3) | 2x | 2 hours | No lane-crossing issue |
| 3 | `vmovntps` for large heap uploads (A-4) | 20-40% | 2 hours | Size-gate to >1 MB |
| 4 | 256-bit RGBA8 pack with lane fix (A-5) | 2x | 4 hours | `vpermutevar8x32` fix |
| 5 | `vgatherdps` for reverb (A-2) | 4-6x (but contiguous is better) | 1 day | Only if data can't be restructured |
| 6 | `vbroadcastf128` for splat broadcast (A-6) | marginal | 1 hour | Only for broadcast-heavy code |

---

## Updated cross-ISA comparison

| Opportunity | x86 SSE (128) | x86 AVX2 (256) | ARM NEON (128) | WASM SIMD128 |
|---|---:|---:|---:|---:|
| 1. FloatToHalf | 10-20x (F16C) | 10-20x (same F16C) | 10-20x (FP16 v8.2a) | 3-4x (bit-twiddle) |
| 2. PackPixels RGBA8 | 3-4x | 6-8x (with lane fix) | 4-5x (cleanest) | 3-4x |
| 3. SoftwareRaster span | 3-6x | 6-10x (8-wide) | 3-6x (deinterleave load) | 2-4x (relaxed SIMD) |
| 4. FFT butterfly | 1.5-2x (FMA) | **2-3x** (FMA + 8-wide) | **2-3x** (FCMA v8.3a) | 1.3-1.8x (relaxed) |
| 5. Reverb comb bank | 4-6x (gather) | 4-6x (gather, or contiguous) | 4-6x (interleaved) | 4-6x (interleaved) |
| 6. Radix sort | 2-3x | 2-3x (`vpmovmskb` 32-bit) | 1.5-2x (awkward mask) | 2-3x (`i8x16_bitmask`) |
| 7. JSON scan | 4-8x | **4-8x** (32 bytes/iter) | 3-6x (`vqtbl1q_u8`) | 4-8x (`swizzle`+`bitmask`) |
| N-1. FCMA complex mul | n/a | n/a | **2-3x** (FCMA only) | n/a |
| N-3. Stereo deinterleave | n/a | n/a (manual) | **2-4x** (`vld2q`) | n/a (manual) |
| N-4. Reciprocal estimate | 1.5-2x (`rcpps`) | 1.5-2x (`vrcpps`) | 1.5-2x (`vrecpeq`) | n/a |

### The three ISA-specific superpowers

| ISA | Unique advantage | Best use |
|---|---|---|
| **ARM NEON** | `vcmlaq_f32` (FCMA, v8.3a) — complex multiply in 1 instruction | FFT, HRTF convolution |
| **ARM NEON** | `vld4q_f32` — 4-way deinterleaving load in 1 instruction | Software rasterizer, texture pack |
| **x86 AVX2** | `vgatherdps` — scattered gather (only ISA with it) | Reverb comb bank (if data can't be restructured) |
| **x86 AVX2** | `vmovntps` — non-temporal streaming store | Large heap uploads |
| **x86 AVX2** | 256-bit width (2× NEON/WASM) | FFT, JSON scan, pack — 2× throughput |
| **WASM** | `i8x16_bitmask` — cleanest mask extraction | JSON scan, radix histogram |

---

## Unified priority list (all ISAs)

| Priority | Target | Best ISA | Win | Effort |
|---|---|---|---:|---|
| 1 | Enable WASM relaxed SIMD | WASM | unlocks 40% | 2 hours |
| 2 | Restructure reverb comb bank to interleaved | all | 4-6x | 1 day |
| 3 | FP16 for FloatToHalf/HalfToFloat | x86 (F16C) + NEON (v8.2a) | 10-20x | 2 hours each |
| 4 | FCMA complex multiply for FFT | NEON (v8.3a) | 2-3x | 4 hours |
| 5 | 256-bit FMA FFT butterfly | x86 AVX2 | 2-3x | 3 hours |
| 6 | `vld4q_f32` deinterleaving load in rasterizer | NEON | 3-6x | 1-2 days |
| 7 | Saturating-narrow PackPixels | all | 3-5x | 3 hours |
| 8 | `vpmovmskb` / `i8x16_bitmask` JSON scan | x86 + WASM | 4-8x | 1-2 days |
| 9 | `vmovntps` non-temporal stores for heap | x86 AVX2 | 20-40% | 2 hours |
| 10 | Reciprocal estimates for normalization | x86 + NEON | 1.5-2x | 2 hours |

**The one change that helps all platforms:** restructuring the reverb comb bank to an interleaved layout (#2) is a single code change that gives 4-6x on x86, NEON, and WASM simultaneously, because it replaces a scattered-access pattern with a contiguous one that every ISA handles well.

---

*Companion to `MacroEngine_manual_assembly.md` (x86 128-bit) and `MacroEngine_code_audit.md`. Updated to include deep NEON coverage (ARMv8.0-v8.6a instruction catalog, FCMA/DOTPROD/I8MM opportunities, deinterleaving load patterns) and a dedicated 256-bit AVX2 explicit backend section.*
