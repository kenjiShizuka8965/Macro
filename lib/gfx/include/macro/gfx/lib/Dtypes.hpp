#pragma once
// Data types for storage buffers: every common ML / graphics element type, read and written from kernels as f32
// values, plus GGUF's block-quantised weight formats. Like tinygrad's dtype decomposition, each typed access is
// lowered here into word loads, shifts, masks and float maths that every backend already runs, so the frame
// compiler's optimisations (fusion, range analysis, dead-code removal) see straight through them. A backend with a
// type natively (8 / 16-bit storage, fp16 / bf16 arithmetic) can later lower the same calls directly.
//
// Element i of a buffer of `dtype` lives at bit offset i * bits (little-endian inside each 32-bit word), so a
// buffer of u8 holds 4 elements per word, f16 2, f32 1. Conversions match tinygrad's reference functions
// (dtype.py): round to nearest even; fp8 saturates finite overflows to the largest normal; e4m3 / fnuz NaNs per
// their specs; integer stores wrap (two's complement, like a C cast of an in-range value).
//
//   const Expr x = LoadAs(k, 0, Dtype::BF16, i);            // read one bf16 weight as f32
//   StoreAs(k, 1, Dtype::FP8_E4M3, i, x * scale);           // write one e4m3 value (atomics: any element order)
//   const Expr w = LoadQuant(k, 2, QuantFormat::Q4_0, i);   // element i of a Q4_0 tensor (GGUF)
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "macro/core/gfx/Kernel.hpp"

namespace macro::gfx {

enum class Dtype : std::uint8_t {
    Bool, U8, I8, U16, I16, U32, I32,
    F16, BF16, F32,
    FP8_E4M3, FP8_E5M2,          ///< OCP fp8 (e4m3: no inf, NaN = S.1111.111; e5m2: IEEE-like with inf)
    FP8_E4M3_FNUZ, FP8_E5M2_FNUZ, ///< AMD's variants: bias + 1, no negative zero, 0x80 = NaN, no inf
    Count
};
std::uint32_t DtypeBits(Dtype t);
std::string_view DtypeName(Dtype t);
bool DtypeIsFloat(Dtype t);

/// CPU reference conversions (the tests compare every backend with these). Encode returns the element's bits.
std::uint32_t EncodeDtype(Dtype t, float value);
float DecodeDtype(Dtype t, std::uint32_t bits);

/// Element `index` of `buffer` (the step's storage list) as an f32 value (integers converted exactly up to 2^24).
Expr LoadAs(KernelContext& k, int buffer, Dtype t, Expr index);
/// Elements index .. index + 3 (index a multiple of 4) as one float4, with the fewest word loads: one word for 8-bit
/// types, two for 16-bit, one 4-word load for 32-bit. The fast path for streaming typed data.
Expr LoadAs4(KernelContext& k, int buffer, Dtype t, Expr index);
/// The element's raw bits (zero-extended), for integer work without a float round trip.
Expr LoadBitsAs(KernelContext& k, int buffer, Dtype t, Expr index);
/// Writes `value.x` as element `index`. Sub-word types use two atomics (clear the field, then set it), so threads
/// may write neighbouring elements of one word in any order; whole-word types are plain stores.
Expr StoreAs(KernelContext& k, int buffer, Dtype t, Expr index, Expr value);
/// Elements index .. index + 3 (index a multiple of 4) from value.xyzw: whole words, no atomics (one store for 8-bit
/// types, two for 16-bit, one 4-word store for 32-bit). The fast path for writing typed data.
Expr StoreAs4(KernelContext& k, int buffer, Dtype t, Expr index, Expr value);
/// Graph-level conversions (the pieces LoadAs / StoreAs use): bits <-> f32 value.
Expr DecodeExpr(Dtype t, Expr bits);
Expr EncodeExpr(Dtype t, Expr value);

/// GGUF / ggml block formats (ggml-common.h). Elements are dequantised exactly as ggml's dequantize_row_*.
enum class QuantFormat : std::uint8_t { Q8_0, Q4_0, Q4_1, Q5_0, Q5_1, MXFP4, Q4_K, Q6_K, Count };
std::uint32_t QuantBlockElements(QuantFormat f); ///< 32, or 256 for the K-quants (super-blocks)
std::uint32_t QuantBlockBytes(QuantFormat f);
std::string_view QuantName(QuantFormat f);
/// Element `index` of a tensor stored as consecutive blocks from byte 0 of `buffer`.
Expr LoadQuant(KernelContext& k, int buffer, QuantFormat f, Expr index);
/// Elements index .. index + 3 (index a multiple of 4) as one float4: the block's scales and quant bytes read once.
Expr LoadQuant4(KernelContext& k, int buffer, QuantFormat f, Expr index);
/// CPU reference: dequantises `count` elements (whole blocks) from `bytes`.
std::vector<float> DequantizeReference(QuantFormat f, std::span<const std::uint8_t> bytes, std::size_t count);

} // namespace macro::gfx
