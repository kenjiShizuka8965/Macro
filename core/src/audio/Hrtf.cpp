#include "macro/core/audio/Hrtf.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "macro/core/audio/Dsp.hpp"
#include "macro/core/simd/F32x4.hpp"

namespace macro::dsp {

namespace {
std::size_t PowerOfTwo(std::size_t n) { // the FFT is radix-2: blocks are rounded up (192 -> 256)
    std::size_t p = 16;
    while (p < n && p < 8192) { p <<= 1; }
    return p;
}
} // namespace

PartitionedConvolver::PartitionedConvolver(std::size_t blockSize, std::size_t maxIrLength, std::size_t outputs)
    : m_block(PowerOfTwo(blockSize)), m_fftSize(PowerOfTwo(blockSize) * 2), m_parts(std::max<std::size_t>(1, (maxIrLength + PowerOfTwo(blockSize) - 1) / PowerOfTwo(blockSize))),
      m_outputs(std::max<std::size_t>(outputs, 1)), m_fft(PowerOfTwo(blockSize) * 2) {
    const std::size_t spectra = m_parts * m_fftSize;
    m_fdlRe.assign(spectra, 0), m_fdlIm.assign(spectra, 0);
    for (int s = 0; s < 2; ++s) { m_filtRe[s].assign(spectra * outputs, 0), m_filtIm[s].assign(spectra * outputs, 0); }
    m_inBuf.assign(m_fftSize, 0), m_outBuf.assign(m_block * outputs, 0), m_old.assign(m_block * outputs, 0);
    m_accRe.assign(m_fftSize, 0), m_accIm.assign(m_fftSize, 0), m_tmpRe.assign(m_fftSize, 0), m_tmpIm.assign(m_fftSize, 0);
}

void PartitionedConvolver::Reset() {
    std::fill(m_fdlRe.begin(), m_fdlRe.end(), 0.0f), std::fill(m_fdlIm.begin(), m_fdlIm.end(), 0.0f);
    std::fill(m_inBuf.begin(), m_inBuf.end(), 0.0f), std::fill(m_outBuf.begin(), m_outBuf.end(), 0.0f);
    m_fill = 0, m_fdlPos = 0;
}

void PartitionedConvolver::Transform(std::span<const std::span<const float>> irs, int slot) {
    for (std::size_t o = 0; o < m_outputs; ++o) {
        const std::span<const float> ir = o < irs.size() ? irs[o] : std::span<const float>{};
        for (std::size_t p = 0; p < m_parts; ++p) {
            float* re = &m_filtRe[slot][(o * m_parts + p) * m_fftSize];
            float* im = &m_filtIm[slot][(o * m_parts + p) * m_fftSize];
            std::fill(re, re + m_fftSize, 0.0f), std::fill(im, im + m_fftSize, 0.0f);
            for (std::size_t i = 0; i < m_block && p * m_block + i < ir.size(); ++i) { re[i] = ir[p * m_block + i]; }
            m_fft.Forward(re, im);
        }
    }
}

void PartitionedConvolver::SetFilter(std::span<const std::span<const float>> irs) { Transform(irs, m_slot), m_staged = false; }

void PartitionedConvolver::Stage(std::span<const std::span<const float>> irs) { Transform(irs, 1 - m_slot), m_staged = true; }

void PartitionedConvolver::RunBlock() {
    float* xr = &m_fdlRe[m_fdlPos * m_fftSize];
    float* xi = &m_fdlIm[m_fdlPos * m_fftSize];
    std::memcpy(xr, m_inBuf.data(), m_fftSize * sizeof(float));
    std::fill(xi, xi + m_fftSize, 0.0f);
    m_fft.Forward(xr, xi);

    const bool fade = m_staged;
    if (fade) { m_slot = 1 - m_slot, m_staged = false; }
    for (int pass = fade ? 2 : 1; pass-- > 0;) { // pass 1 (fade only): the old filter into m_old; pass 0: the current
        const int slot = pass == 1 ? 1 - m_slot : m_slot;
        float* dest = pass == 1 ? m_old.data() : m_outBuf.data();
        for (std::size_t o = 0; o < m_outputs; ++o) {
            std::fill(m_accRe.begin(), m_accRe.end(), 0.0f), std::fill(m_accIm.begin(), m_accIm.end(), 0.0f);
            for (std::size_t p = 0; p < m_parts; ++p) {
                const std::size_t x = (m_fdlPos + m_parts - p) % m_parts;
                simd::ComplexMulAdd(&m_fdlRe[x * m_fftSize], &m_fdlIm[x * m_fftSize], &m_filtRe[slot][(o * m_parts + p) * m_fftSize],
                                    &m_filtIm[slot][(o * m_parts + p) * m_fftSize], m_accRe.data(), m_accIm.data(), m_fftSize);
            }
            m_fft.Inverse(m_accRe.data(), m_accIm.data());
            for (std::size_t i = 0; i < m_block; ++i) { dest[i * m_outputs + o] = m_accRe[m_block + i]; } // overlap-save: keep the 2nd half
        }
    }
    if (fade) {
        for (std::size_t i = 0; i < m_block; ++i) {
            const float t = (float(i) + 0.5f) / float(m_block);
            for (std::size_t o = 0; o < m_outputs; ++o) {
                float& v = m_outBuf[i * m_outputs + o];
                v = m_old[i * m_outputs + o] + (v - m_old[i * m_outputs + o]) * t;
            }
        }
    }
    m_fdlPos = (m_fdlPos + 1) % m_parts;
    std::memmove(m_inBuf.data(), m_inBuf.data() + m_block, m_block * sizeof(float)); // this block becomes "previous"
}

void PartitionedConvolver::Process(std::span<const float> in, std::span<float> out) {
    const std::size_t n = std::min(in.size(), out.size() / m_outputs);
    std::size_t i = 0;
    while (i < n) {
        const std::size_t chunk = std::min(n - i, m_block - m_fill);
        std::memcpy(&m_inBuf[m_block + m_fill], &in[i], chunk * sizeof(float));
        std::memcpy(&out[i * m_outputs], &m_outBuf[m_fill * m_outputs], chunk * m_outputs * sizeof(float));
        m_fill += chunk, i += chunk;
        if (m_fill == m_block) { RunBlock(), m_fill = 0; }
    }
}

// ---- HRIR sets -----------------------------------------------------------------------------------------

std::size_t HrirSet::Nearest(float az, float el) const {
    const float x = std::cos(el) * std::sin(az), y = std::sin(el), z = std::cos(el) * std::cos(az);
    std::size_t best = 0;
    float bestDot = -2.0f;
    for (std::size_t i = 0; i < Count(); ++i) {
        const float ce = std::cos(elevation[i]);
        const float d = x * ce * std::sin(azimuth[i]) + y * std::sin(elevation[i]) + z * ce * std::cos(azimuth[i]);
        if (d > bestDot) { bestDot = d, best = i; }
    }
    return best;
}

namespace {
constexpr char kMagic[8] = {'M', 'H', 'R', 'I', 'R', '1', 0, 0};
template <class T> bool Read(std::span<const std::byte> b, std::size_t& at, T& v) {
    if (at + sizeof(T) > b.size()) { return false; }
    std::memcpy(&v, b.data() + at, sizeof(T)), at += sizeof(T);
    return true;
}
template <class T> void Write(std::vector<std::byte>& b, const T& v) {
    const auto* p = reinterpret_cast<const std::byte*>(&v);
    b.insert(b.end(), p, p + sizeof(T));
}
} // namespace

bool HrirSet::Parse(std::span<const std::byte> b, std::string* error) {
    auto fail = [&](const char* why) { if (error) { *error = why; } return false; };
    if (b.size() < 20 || std::memcmp(b.data(), kMagic, 8) != 0) { return fail("not an .hrir file (bad magic)"); }
    std::size_t at = 8;
    std::uint32_t rate = 0, count = 0, len = 0;
    Read(b, at, rate), Read(b, at, count), Read(b, at, len);
    // 64-bit maths and a total cap: a hostile header must not wrap size_t (wasm32) into a small, "matching" size.
    if (rate == 0 || rate > 384000 || count == 0 || len == 0 || len > 65536 || count > 100000) { return fail("bad .hrir header"); }
    if (std::uint64_t(count) * len > (std::uint64_t(1) << 24)) { return fail(".hrir too large (count x length > 16 M samples)"); }
    if (std::uint64_t(b.size() - at) != std::uint64_t(count) * (2 + 2 * std::uint64_t(len)) * 4) { return fail(".hrir size does not match its header"); }
    sampleRate = float(rate), length = len;
    azimuth.resize(count), elevation.resize(count), left.resize(std::size_t(count) * len), right.resize(std::size_t(count) * len);
    for (std::size_t i = 0; i < count; ++i) {
        if (!Read(b, at, azimuth[i]) || !Read(b, at, elevation[i]) || at + std::size_t(len) * 8 > b.size()) { return fail(".hrir truncated"); }
        std::memcpy(&left[i * len], b.data() + at, len * 4), at += len * 4;
        std::memcpy(&right[i * len], b.data() + at, len * 4), at += len * 4;
    }
    return true;
}

std::vector<std::byte> HrirSet::Serialise() const {
    std::vector<std::byte> b(reinterpret_cast<const std::byte*>(kMagic), reinterpret_cast<const std::byte*>(kMagic) + 8);
    Write(b, std::uint32_t(sampleRate)), Write(b, std::uint32_t(Count())), Write(b, std::uint32_t(length));
    for (std::size_t i = 0; i < Count(); ++i) {
        Write(b, azimuth[i]), Write(b, elevation[i]);
        for (float v : Left(i)) { Write(b, v); }
        for (float v : Right(i)) { Write(b, v); }
    }
    return b;
}

HrirSet HrirSet::SphericalHead(float sampleRate, float stepDeg, std::size_t length) {
    HrirSet set;
    set.sampleRate = sampleRate, set.length = length;
    const float step = stepDeg * kPi / 180.0f;
    std::vector<float> impulse(length, 0.0f), stereo(length * 2), settle(4096, 0.0f), settleOut(8192);
    impulse[0] = 1.0f;
    for (float el = -kPi / 2 + step; el < kPi / 2 - 1e-4f; el += step) {
        for (float az = -kPi; az < kPi - 1e-4f; az += step) {
            SphericalHeadBinaural head;
            head.Prepare(sampleRate);
            head.SetDirection(az, el);
            head.Process(settle, settleOut); // let the delay smoothers reach the direction
            head.Process(impulse, stereo);
            set.azimuth.push_back(az), set.elevation.push_back(el);
            for (std::size_t i = 0; i < length; ++i) { set.left.push_back(stereo[i * 2]); }
            for (std::size_t i = 0; i < length; ++i) { set.right.push_back(stereo[i * 2 + 1]); }
        }
    }
    return set;
}

// ---- HRTF panner ---------------------------------------------------------------------------------------

void HrtfBinaural::Prepare(const HrirSet* set, std::size_t blockSize) {
    m_set = set, m_conv.clear(), m_index = ~std::size_t(0);
    if (set && set->Count() > 0) { m_conv.emplace_back(blockSize, set->length, 2); }
}

void HrtfBinaural::SetDirection(float azimuth, float elevation) {
    if (m_conv.empty()) { return; }
    const std::size_t i = m_set->Nearest(azimuth, elevation);
    if (i == m_index) { return; }
    const std::span<const float> irs[2] = {m_set->Left(i), m_set->Right(i)};
    if (m_index == ~std::size_t(0)) { m_conv[0].SetFilter(irs); } else { m_conv[0].Stage(irs); }
    m_index = i;
}

void HrtfBinaural::Process(std::span<const float> in, std::span<float> out) {
    if (m_conv.empty()) { std::fill(out.begin(), out.end(), 0.0f); return; }
    m_conv[0].Process(in, out);
}

} // namespace macro::dsp
