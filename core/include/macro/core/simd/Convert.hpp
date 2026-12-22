#pragma once
// Bulk CPU data conversions and integer dot products, compiled per instruction set and picked at start-up
// (core/Cpu.hpp): F16C / AVX2 / AVX-512 on x86, fp16 / dotprod on ARM. The building blocks of CPU-side ML (GGUF
// weights), audio and asset processing. Results are bit-identical on every path (round to nearest even).
#include <cstddef>
#include <cstdint>

namespace macro {

void F32ToF16(const float* in, std::uint16_t* out, std::size_t n);   ///< round to nearest even, IEEE inf / NaN
void F16ToF32(const std::uint16_t* in, float* out, std::size_t n);
void F32ToBF16(const float* in, std::uint16_t* out, std::size_t n);  ///< round to nearest even (NaN stays NaN)
void BF16ToF32(const std::uint16_t* in, float* out, std::size_t n);
/// sum of a[i] * b[i] over signed bytes, exact in 32 bits for n < 2^17.
std::int32_t DotI8(const std::int8_t* a, const std::int8_t* b, std::size_t n);
/// Which code paths the functions above use here ("f16c, avx2 dot" / "neon fp16, dotprod" / "scalar").
const char* ConvertKernelNames();

} // namespace macro
