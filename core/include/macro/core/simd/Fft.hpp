#pragma once
// Fast Fourier transform for audio (HRTF / reverb convolution, analysis). Radix-2, iterative, in place, on split
// arrays (real parts, imaginary parts) so each butterfly stage runs four at a time on F32x4. Sizes: powers of two
// from 4 to 2^20. Plan once (twiddles + bit reversal), transform many times; transforms allocate nothing.
#include <cstddef>
#include <cstdint>
#include <vector>

namespace macro::simd {

class Fft {
public:
    /// n must be a power of two (2 .. 2^24); otherwise Size() is 0 and the transforms do nothing.
    explicit Fft(std::size_t n);
    std::size_t Size() const { return m_n; }
    /// X[k] = sum x[j] e^(-2 pi i jk / n), in place.
    void Forward(float* re, float* im) const;
    /// The inverse, scaled by 1/n (Inverse(Forward(x)) == x).
    void Inverse(float* re, float* im) const;

private:
    std::size_t m_n;
    std::vector<std::uint32_t> m_swap; ///< bit-reversal pairs (i, j) with i < j
    std::vector<float> m_cos, m_sin;   ///< twiddles of every stage, concatenated (stage with half-size h at offset h - 1)
};

/// Complex multiply-accumulate over split arrays: acc += a * b (n values; the frequency-domain convolution step).
void ComplexMulAdd(const float* aRe, const float* aIm, const float* bRe, const float* bIm, float* accRe, float* accIm, std::size_t n);

} // namespace macro::simd
