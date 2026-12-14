#pragma once
// Convolution audio: a uniformly partitioned FFT convolver (overlap-save, frequency-domain delay line; Wefers,
// "Partitioned convolution algorithms for real-time auralization", 2015) and HRTF binaural rendering on it.
// HRIRs come from SOFA files (AES69) converted offline by tools/sofa2hrir.py into the small .hrir format below,
// so the engine needs no HDF5 reader. Real-time safe: Process() never allocates; Prepare()/SetFilter() do.
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "macro/core/simd/Fft.hpp"

namespace macro::dsp {

/// Convolves one input with `outputs` impulse responses (e.g. 2 for left/right ears) sharing the input's
/// spectra. Latency: one block. Cost per block: one forward FFT + `outputs` * (partitions multiply-adds + 1 inverse).
class PartitionedConvolver {
public:
    /// blockSize: power of two (64..1024 typical); maxIrLength: longest IR SetFilter will be given.
    PartitionedConvolver(std::size_t blockSize, std::size_t maxIrLength, std::size_t outputs);
    /// Replaces the IRs (irs[o], each up to maxIrLength). Not real-time safe if called on another thread while
    /// Process runs: use Stage()/Swap() for glitch-free changes from the audio thread (see HrtfBinaural).
    void SetFilter(std::span<const std::span<const float>> irs);
    /// Mono in, `outputs`-channel interleaved out (out.size() == in.size() * outputs); any length.
    void Process(std::span<const float> in, std::span<float> out);
    std::size_t BlockSize() const { return m_block; }
    std::size_t Outputs() const { return m_outputs; }
    std::size_t Partitions() const { return m_parts; }
    void Reset();

    /// Two filter slots, crossfaded over one block when switching: Stage() fills the idle slot (allocation-free),
    /// Process() fades to it at the next block boundary.
    void Stage(std::span<const std::span<const float>> irs);

private:
    void RunBlock();
    void Transform(std::span<const std::span<const float>> irs, int slot);
    std::size_t m_block, m_fftSize, m_parts, m_outputs;
    simd::Fft m_fft;
    std::vector<float> m_fdlRe, m_fdlIm;        ///< partitions spectra of past input (ring)
    std::vector<float> m_filtRe[2], m_filtIm[2]; ///< [slot] outputs * partitions spectra
    std::vector<float> m_inBuf, m_outBuf;       ///< last 2 blocks of input; one block of output, interleaved
    std::vector<float> m_accRe, m_accIm, m_tmpRe, m_tmpIm, m_old;
    std::size_t m_fdlPos = 0, m_fill = 0;
    int m_slot = 0;
    bool m_staged = false;
};

/// A set of head-related impulse responses on measured directions.
struct HrirSet {
    float sampleRate = 48000.0f;
    std::size_t length = 0;            ///< samples per IR
    std::vector<float> azimuth, elevation; ///< radians: azimuth 0 = ahead, + = right; elevation + = up
    std::vector<float> left, right;    ///< count * length each
    std::size_t Count() const { return azimuth.size(); }
    /// Index of the measured direction nearest (great circle) to the given one.
    std::size_t Nearest(float azimuth, float elevation) const;
    std::span<const float> Left(std::size_t i) const { return {left.data() + i * length, length}; }
    std::span<const float> Right(std::size_t i) const { return {right.data() + i * length, length}; }

    /// .hrir: "MHRIR1\0\0", u32 sampleRate, u32 count, u32 length, then per entry f32 azimuth, f32 elevation,
    /// length f32 left, length f32 right (little endian). Returns false (with `error`) on malformed data.
    bool Parse(std::span<const std::byte> bytes, std::string* error = nullptr);
    std::vector<std::byte> Serialise() const;
    /// A synthetic set from the spherical head model (ITD + Brown-Duda shadow), for tests and as a fallback when
    /// no measured set is installed. `stepDeg` spacing in azimuth and elevation.
    static HrirSet SphericalHead(float sampleRate, float stepDeg = 15.0f, std::size_t length = 128);
};

/// Mono source to binaural stereo by HRIR convolution with the nearest measured direction; direction changes
/// crossfade over one block (no clicks). Same interface as SphericalHeadBinaural.
class HrtfBinaural {
public:
    void Prepare(const HrirSet* set, std::size_t blockSize = 128);
    void SetDirection(float azimuth, float elevation = 0.0f);
    void Process(std::span<const float> in, std::span<float> out);
    std::size_t CurrentIndex() const { return m_index; }

private:
    const HrirSet* m_set = nullptr;
    std::vector<PartitionedConvolver> m_conv; // 0 or 1
    std::size_t m_index = ~std::size_t(0);
};

} // namespace macro::dsp
