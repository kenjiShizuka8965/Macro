// Ogg Opus files (RFC 7845): the Ogg pages' packets - OpusHead, OpusTags, then audio - decoded at 48 kHz, with the
// header's pre-skip removed and the last page's granule position trimming the encoder's padding. The Opus decoder comes
// from the caller (the vendored library, or the system's loaded at run time).
#include "OggOpus.hpp"
#include <algorithm>
#include <cstring>

namespace macro {

std::optional<AudioPcm> DecodeOggOpus(std::span<const std::byte> file, std::string* error, double maxSeconds, const OpusFunctions& fns) {
    auto fail = [&](const char* why) -> std::optional<AudioPcm> {
        if (error) { *error = why; }
        return std::nullopt;
    };
    const auto* b = reinterpret_cast<const std::uint8_t*>(file.data());
    std::vector<std::vector<std::uint8_t>> packets;
    std::vector<std::uint8_t> packet;
    std::uint64_t granule = 0; // the last page's: samples (48 kHz) to the end, pre-skip included
    for (std::size_t at = 0; at + 27 <= file.size();) {
        if (std::memcmp(b + at, "OggS", 4) != 0) { return fail("not an Ogg stream"); }
        std::uint64_t g = 0;
        for (int k = 7; k >= 0; --k) { g = g << 8 | b[at + 6 + std::size_t(k)]; }
        if (g != ~0ull) { granule = g; }
        const std::size_t segments = b[at + 26];
        if (at + 27 + segments > file.size()) { break; }
        std::size_t body = at + 27 + segments;
        for (std::size_t s = 0; s < segments; ++s) {
            const std::size_t len = b[at + 27 + s];
            if (body + len > file.size()) { return fail("truncated Ogg page"); }
            packet.insert(packet.end(), b + body, b + body + len);
            body += len;
            if (len < 255) { packets.push_back(std::move(packet)), packet.clear(); }
        }
        at = body;
        if (packets.size() > 1000000) { return fail("too many Ogg packets"); }
    }
    if (packets.size() < 2 || packets[0].size() < 19 || std::memcmp(packets[0].data(), "OpusHead", 8) != 0) { return fail("not an Ogg Opus stream"); }
    const int channels = packets[0][9], family = packets[0][18];
    const int preSkip = packets[0][10] | packets[0][11] << 8;
    if (channels < 1 || channels > 2 || family > 1) { return fail("Opus: only mono / stereo streams"); }
    int err = 0;
    void* dec = fns.create(48000, channels, &err);
    if (!dec || err != 0) { return fail("libopus failed to start"); }
    AudioPcm pcm;
    pcm.sampleRate = 48000, pcm.channels = channels;
    std::vector<float> frame(5760 * std::size_t(channels));
    const std::size_t maxFrames = std::size_t(std::max(maxSeconds, 0.0) * 48000.0);
    for (std::size_t p = 2; p < packets.size() && pcm.Frames() < maxFrames + std::size_t(preSkip); ++p) {
        const int n = fns.decode(dec, packets[p].data(), std::int32_t(packets[p].size()), frame.data(), 5760, 0);
        if (n < 0) { fns.destroy(dec); return fail("libopus: corrupt packet"); }
        pcm.samples.insert(pcm.samples.end(), frame.begin(), frame.begin() + std::ptrdiff_t(n) * channels);
    }
    fns.destroy(dec);
    const std::size_t skip = std::min<std::size_t>(std::size_t(preSkip) * std::size_t(channels), pcm.samples.size());
    pcm.samples.erase(pcm.samples.begin(), pcm.samples.begin() + std::ptrdiff_t(skip));
    if (granule > std::uint64_t(preSkip)) { // end trim: the encoder's padding after the last real sample
        const std::size_t frames = std::size_t(granule - std::uint64_t(preSkip));
        if (frames < pcm.Frames()) { pcm.samples.resize(frames * std::size_t(channels)); }
    }
    return pcm;
}

} // namespace macro
