#pragma once
// Vector base amplitude panning (Pulkki 1997, "Virtual sound source positioning using vector base amplitude
// panning"), horizontal (2D) form: a source between two neighbouring speakers is played by that pair with gains
// g = L^-1 p (L = the pair's unit vectors), normalised to constant power. Above/below the ring: elevation folds the
// source towards an even spread over all speakers (no height speakers). LFE channels get nothing (bass management
// is the device's job). Azimuth: radians, 0 = ahead, + = right (the engine's convention).
#include <array>
#include <cstddef>
#include <span>

namespace macro::dsp {

struct SpeakerLayout {
    static constexpr std::size_t kMax = 8;
    static constexpr float kLfe = 1e9f; ///< azimuth marker for the LFE channel
    std::size_t channels = 2;
    std::array<float, kMax> azimuth{}; ///< per channel, in the device's channel order
    /// Stereo L R (+-30 deg); 5.1 FL FR FC LFE SL SR (+-30, 0, +-110, ITU-R BS.775); 7.1 FL FR FC LFE BL BR SL SR
    /// (+-30, 0, +-150, +-90) - the WAVE / miniaudio channel orders.
    static SpeakerLayout Stereo();
    static SpeakerLayout Surround51();
    static SpeakerLayout Surround71();
};

/// Gains per channel (layout.channels of them) for a source at (azimuth, elevation); sum of squares = 1.
void VbapGains(const SpeakerLayout& layout, float azimuth, float elevation, std::span<float> gains);

/// out[frame * channels + c] += in[frame] * gains[c]: the per-voice mix step, F32x4 over frames for stereo
/// and 4+ channels.
void MixMono(std::span<const float> in, std::span<const float> gains, std::span<float> out);

} // namespace macro::dsp
