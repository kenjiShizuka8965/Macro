#pragma once
// A 16-bit PCM WAV file in memory, from float samples: for sounds a program makes itself (tests, labs, tools) and
// hands to the audio loaders like any asset file.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace macro::audio {

/// `samples` interleaved by channel, -1..1 (clamped).
inline std::vector<std::byte> EncodeWav16(std::span<const float> samples, std::uint32_t sampleRate, std::uint16_t channels = 1) {
    std::vector<std::byte> out(44 + samples.size() * 2);
    auto put = [&](std::size_t at, const void* p, std::size_t n) { std::memcpy(out.data() + at, p, n); };
    const std::uint32_t dataBytes = std::uint32_t(samples.size() * 2), riff = 36 + dataBytes, fmtSize = 16;
    const std::uint32_t byteRate = sampleRate * channels * 2;
    const std::uint16_t pcm = 1, align = std::uint16_t(channels * 2), bits = 16;
    put(0, "RIFF", 4), put(4, &riff, 4), put(8, "WAVEfmt ", 8), put(16, &fmtSize, 4), put(20, &pcm, 2), put(22, &channels, 2);
    put(24, &sampleRate, 4), put(28, &byteRate, 4), put(32, &align, 2), put(34, &bits, 2), put(36, "data", 4), put(40, &dataBytes, 4);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto s = std::int16_t(std::clamp(samples[i], -1.0f, 1.0f) * 32767.0f);
        put(44 + i * 2, &s, 2);
    }
    return out;
}

} // namespace macro::audio
