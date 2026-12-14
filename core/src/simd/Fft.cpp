#include "macro/core/simd/Fft.hpp"

#include <cmath>
#include <utility>

#include "macro/core/simd/F32x4.hpp"

namespace macro::simd {

Fft::Fft(std::size_t n) : m_n(n) {
    if (n < 2 || (n & (n - 1)) != 0 || n > (std::size_t(1) << 24)) { m_n = 0; return; } // radix-2 only: Forward/Inverse do nothing
    std::size_t bits = 0;
    while ((std::size_t(1) << bits) < n) { ++bits; }
    for (std::uint32_t i = 0; i < n; ++i) {
        std::uint32_t r = 0;
        for (std::size_t b = 0; b < bits; ++b) { r |= ((i >> b) & 1u) << (bits - 1 - b); }
        if (i < r) { m_swap.push_back(i), m_swap.push_back(r); }
    }
    m_cos.resize(n), m_sin.resize(n); // stages h = 1, 2, 4 ... n/2: h twiddles each, at offset h - 1 (n - 1 total)
    for (std::size_t h = 1; h < n; h <<= 1) {
        for (std::size_t j = 0; j < h; ++j) {
            const double a = -3.14159265358979323846 * double(j) / double(h);
            m_cos[h - 1 + j] = float(std::cos(a)), m_sin[h - 1 + j] = float(std::sin(a));
        }
    }
}

void Fft::Forward(float* re, float* im) const {
    if (m_n == 0) { return; }
    for (std::size_t s = 0; s < m_swap.size(); s += 2) {
        std::swap(re[m_swap[s]], re[m_swap[s + 1]]);
        std::swap(im[m_swap[s]], im[m_swap[s + 1]]);
    }
    for (std::size_t h = 1; h < m_n; h <<= 1) {
        const float* wc = &m_cos[h - 1];
        const float* ws = &m_sin[h - 1];
        for (std::size_t k = 0; k < m_n; k += 2 * h) {
            float *ar = re + k, *ai = im + k, *br = re + k + h, *bi = im + k + h;
            std::size_t j = 0;
            for (; j + 4 <= h; j += 4) { // four butterflies at a time (stages with h >= 4)
                const F32x4 c = F32x4::Load(wc + j), sn = F32x4::Load(ws + j);
                const F32x4 xr = F32x4::Load(br + j), xi = F32x4::Load(bi + j);
                const F32x4 tr = xr * c - xi * sn, ti = xr * sn + xi * c;
                const F32x4 ur = F32x4::Load(ar + j), ui = F32x4::Load(ai + j);
                (ur + tr).Store(ar + j), (ui + ti).Store(ai + j);
                (ur - tr).Store(br + j), (ui - ti).Store(bi + j);
            }
            for (; j < h; ++j) {
                const float tr = br[j] * wc[j] - bi[j] * ws[j], ti = br[j] * ws[j] + bi[j] * wc[j];
                const float ur = ar[j], ui = ai[j];
                ar[j] = ur + tr, ai[j] = ui + ti, br[j] = ur - tr, bi[j] = ui - ti;
            }
        }
    }
}

void Fft::Inverse(float* re, float* im) const {
    if (m_n == 0) { return; }
    Forward(im, re); // swapping real and imaginary parts conjugates in and out: the inverse transform, unscaled
    const F32x4 scale(1.0f / float(m_n));
    std::size_t i = 0;
    for (; i + 4 <= m_n; i += 4) { (F32x4::Load(re + i) * scale).Store(re + i), (F32x4::Load(im + i) * scale).Store(im + i); }
    for (; i < m_n; ++i) { re[i] /= float(m_n), im[i] /= float(m_n); }
}

void ComplexMulAdd(const float* aRe, const float* aIm, const float* bRe, const float* bIm, float* accRe, float* accIm, std::size_t n) {
    std::size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        const F32x4 ar = F32x4::Load(aRe + i), ai = F32x4::Load(aIm + i), br = F32x4::Load(bRe + i), bi = F32x4::Load(bIm + i);
        (F32x4::Load(accRe + i) + ar * br - ai * bi).Store(accRe + i);
        (F32x4::Load(accIm + i) + ar * bi + ai * br).Store(accIm + i);
    }
    for (; i < n; ++i) {
        accRe[i] += aRe[i] * bRe[i] - aIm[i] * bIm[i];
        accIm[i] += aRe[i] * bIm[i] + aIm[i] * bRe[i];
    }
}

} // namespace macro::simd
