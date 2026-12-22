#include "Mp4Demux.hpp"

#include <algorithm>
#include <cstring>
#include <functional>

namespace macro {

namespace {

struct Reader {
    const std::uint8_t* b;
    std::size_t size;
    std::uint32_t U32(std::size_t at) const { return at + 4 <= size ? std::uint32_t(b[at]) << 24 | std::uint32_t(b[at + 1]) << 16 | std::uint32_t(b[at + 2]) << 8 | b[at + 3] : 0; }
    std::uint64_t U64(std::size_t at) const { return std::uint64_t(U32(at)) << 32 | U32(at + 4); }
    std::uint16_t U16(std::size_t at) const { return at + 2 <= size ? std::uint16_t(b[at] << 8 | b[at + 1]) : 0; }
};

/// Calls fn(type, payload start, payload end) for each box in [begin, end).
template <typename Fn> void Boxes(const Reader& r, std::size_t begin, std::size_t end, Fn&& fn) {
    for (std::size_t at = begin; at + 8 <= end;) {
        std::uint64_t size = r.U32(at);
        std::size_t header = 8;
        if (size == 1) { size = r.U64(at + 8), header = 16; }
        else if (size == 0) { size = end - at; }
        if (size < header || size > end - at) { return; }
        char type[5] = {};
        std::memcpy(type, r.b + at + 4, 4);
        fn(std::string(type), at + header, at + std::size_t(size));
        at += std::size_t(size);
    }
}

} // namespace

bool DemuxMp4(std::span<const std::byte> file, Mp4Track& out, std::string& error, bool audio) {
    const Reader r{reinterpret_cast<const std::uint8_t*>(file.data()), file.size()};
    if (file.size() < 16 || std::memcmp(file.data() + 4, "ftyp", 4) != 0) { error = "not an MP4 / MOV file"; return false; }
    bool found = false;
    Boxes(r, 0, r.size, [&](const std::string& t, std::size_t a, std::size_t e) {
        if (t != "moov" || found) { return; }
        Boxes(r, a, e, [&](const std::string& t2, std::size_t a2, std::size_t e2) {
            if (t2 != "trak" || found) { return; }
            Mp4Track track;
            bool video = false;
            std::vector<std::uint32_t> sizes, chunkOffsetsLo, syncs;
            std::vector<std::uint64_t> chunkOffsets;
            std::vector<std::pair<std::uint32_t, std::uint32_t>> stts, stsc3; // (count, delta) / unused
            std::vector<std::pair<std::uint32_t, std::int32_t>> ctts;
            struct Stsc { std::uint32_t firstChunk, perChunk; };
            std::vector<Stsc> stsc;
            std::uint32_t fixedSize = 0, sampleCount = 0;
            bool haveStss = false;
            std::function<void(std::size_t, std::size_t)> walk = [&](std::size_t a3, std::size_t e3) {
                Boxes(r, a3, e3, [&](const std::string& b, std::size_t p, std::size_t q) {
                    if (b == "mdia" || b == "minf" || b == "stbl") { walk(p, q); }
                    else if (b == "mdhd") {
                        const bool v1 = r.b[p] == 1;
                        track.timescale = r.U32(p + (v1 ? 20 : 12));
                        track.duration = v1 ? std::int64_t(r.U64(p + 24)) : r.U32(p + 16);
                    } else if (b == "hdlr") { video = q - p >= 12 && std::memcmp(r.b + p + 8, audio ? "soun" : "vide", 4) == 0; }
                    else if (b == "stsd" && audio && q - p >= 16) { // AudioSampleEntry: channels, rate, then esds
                        const std::size_t entry = p + 8;
                        const std::uint32_t entrySize = r.U32(entry);
                        if (entrySize < 36 || entry + entrySize > q || std::memcmp(r.b + entry + 4, "mp4a", 4) != 0) { return; }
                        const std::uint16_t version = r.U16(entry + 16); // (QuickTime sound entries v1 / v2 are longer)
                        track.channels = r.U16(entry + 24), track.sampleRate = int(r.U32(entry + 32) >> 16);
                        const std::size_t kids = entry + 36 + (version == 1 ? 16 : version == 2 ? 36 : 0);
                        Boxes(r, kids, entry + entrySize, [&](const std::string& c, std::size_t cp, std::size_t cq) {
                            if (c != "esds") { return; }
                            // descriptors: 0x03 ES (ES_ID, flags [+ dependsOn / url / OCR]) > 0x04 DecoderConfig (objectType,
                            // streamType, buffer, bitrates) > 0x05 DecoderSpecificInfo = the AudioSpecificConfig
                            std::size_t at = cp + 4;
                            auto descriptor = [&](std::uint8_t& tag, std::size_t& len) {
                                if (at >= cq) { return false; }
                                tag = r.b[at++], len = 0;
                                for (int k = 0; k < 4 && at < cq; ++k) { const std::uint8_t v = r.b[at++]; len = (len << 7) | (v & 0x7f); if (!(v & 0x80)) { break; } }
                                return true;
                            };
                            std::uint8_t tag = 0;
                            std::size_t len = 0;
                            while (descriptor(tag, len)) {
                                if (tag == 0x03) {
                                    if (at + 3 > cq) { return; }
                                    const std::uint8_t flags = r.b[at + 2];
                                    at += 3 + ((flags & 0x80) ? 2 : 0);
                                    if ((flags & 0x40) && at < cq) { at += 1 + r.b[at]; }
                                    if (flags & 0x20) { at += 2; }
                                } else if (tag == 0x04) {
                                    if (at + 13 > cq) { return; }
                                    if (r.b[at] == 0x40 || r.b[at] == 0x67 || r.b[at] == 0x66 || r.b[at] == 0x68) { track.codec = "aac"; } // (MPEG-4 / MPEG-2 AAC)
                                    at += 13;
                                } else if (tag == 0x05) {
                                    if (at + len <= cq) { track.config.assign(r.b + at, r.b + at + len); }
                                    return;
                                } else { at += len; }
                            }
                        });
                    }
                    else if (b == "stsd" && !audio && q - p >= 16) {
                        const std::size_t entry = p + 8; // version/flags + count, then the first entry box
                        const std::uint32_t entrySize = r.U32(entry);
                        char fmt[5] = {};
                        std::memcpy(fmt, r.b + entry + 4, 4);
                        const std::string f = fmt;
                        track.codec = f == "avc1" || f == "avc3" ? "h264" : f == "hvc1" || f == "hev1" ? "hevc" : f == "av01" ? "av1" : f == "vp09" ? "vp9" : "";
                        if (entrySize < 86 || entry + entrySize > q) { return; }
                        track.width = r.U16(entry + 32), track.height = r.U16(entry + 34);
                        Boxes(r, entry + 86, entry + entrySize, [&](const std::string& c, std::size_t cp, std::size_t cq) {
                            if (c == "avcC" || c == "hvcC" || c == "av1C") { track.config.assign(r.b + cp, r.b + cq); }
                            else if (c == "vpcC" && cq - cp > 4) { track.config.assign(r.b + cp + 4, r.b + cq); } // (FullBox header off)
                        });
                    } else if (b == "stts") {
                        const std::uint32_t n = std::min<std::uint32_t>(r.U32(p + 4), std::uint32_t((q - p) / 8));
                        for (std::uint32_t i = 0; i < n; ++i) { stts.push_back({r.U32(p + 8 + i * 8), r.U32(p + 12 + i * 8)}); }
                    } else if (b == "ctts") {
                        const std::uint32_t n = std::min<std::uint32_t>(r.U32(p + 4), std::uint32_t((q - p) / 8));
                        for (std::uint32_t i = 0; i < n; ++i) { ctts.push_back({r.U32(p + 8 + i * 8), std::int32_t(r.U32(p + 12 + i * 8))}); }
                    } else if (b == "stsc") {
                        const std::uint32_t n = std::min<std::uint32_t>(r.U32(p + 4), std::uint32_t((q - p) / 12));
                        for (std::uint32_t i = 0; i < n; ++i) { stsc.push_back({r.U32(p + 8 + i * 12), r.U32(p + 12 + i * 12)}); }
                    } else if (b == "stsz") {
                        fixedSize = r.U32(p + 4), sampleCount = r.U32(p + 8);
                        if (!fixedSize) {
                            sampleCount = std::min<std::uint32_t>(sampleCount, std::uint32_t((q - p - 12) / 4));
                            for (std::uint32_t i = 0; i < sampleCount; ++i) { sizes.push_back(r.U32(p + 12 + i * 4)); }
                        }
                    } else if (b == "stco" || b == "co64") {
                        const bool wide = b == "co64";
                        const std::uint32_t n = std::min<std::uint32_t>(r.U32(p + 4), std::uint32_t((q - p) / (wide ? 8 : 4)));
                        for (std::uint32_t i = 0; i < n; ++i) { chunkOffsets.push_back(wide ? r.U64(p + 8 + i * 8) : r.U32(p + 8 + i * 4)); }
                    } else if (b == "stss") {
                        haveStss = true;
                        const std::uint32_t n = std::min<std::uint32_t>(r.U32(p + 4), std::uint32_t((q - p) / 4));
                        for (std::uint32_t i = 0; i < n; ++i) { syncs.push_back(r.U32(p + 8 + i * 4)); }
                    }
                });
            };
            walk(a2, e2);
            if (!video || track.codec.empty() || sampleCount == 0 || sampleCount > (1u << 24) || chunkOffsets.empty() || stsc.empty()) { return; }
            // Samples: sizes, file offsets (chunks x samples per chunk), decode times, composition offsets, sync.
            track.samples.resize(sampleCount);
            std::size_t s = 0;
            for (std::size_t c = 0; c < chunkOffsets.size() && s < sampleCount; ++c) {
                std::uint32_t per = 0;
                for (const Stsc& e : stsc) { if (e.firstChunk <= c + 1) { per = e.perChunk; } }
                std::uint64_t at = chunkOffsets[c];
                for (std::uint32_t k = 0; k < per && s < sampleCount; ++k, ++s) {
                    const std::uint32_t size = fixedSize ? fixedSize : sizes[s];
                    track.samples[s].offset = at, track.samples[s].size = size, at += size;
                }
            }
            std::int64_t t = 0;
            std::size_t i = 0;
            for (auto [count, delta] : stts) {
                for (std::uint32_t k = 0; k < count && i < sampleCount; ++k, ++i) { track.samples[i].dts = t, t += delta; }
            }
            i = 0;
            for (auto [count, offset] : ctts) {
                for (std::uint32_t k = 0; k < count && i < sampleCount; ++k, ++i) { track.samples[i].pts = track.samples[i].dts + offset; }
            }
            for (; i < sampleCount; ++i) { track.samples[i].pts = track.samples[i].dts; }
            if (!haveStss) { for (auto& smp : track.samples) { smp.sync = true; } }
            for (std::uint32_t n : syncs) { if (n >= 1 && n <= sampleCount) { track.samples[n - 1].sync = true; } }
            track.samples.resize(s); // (chunks may list fewer)
            for (const auto& smp : track.samples) {
                if (smp.offset > file.size() || smp.size > file.size() - smp.offset) { error = "MP4 sample outside the file"; return; }
            }
            out = std::move(track), found = true;
        });
    });
    if (!found && error.empty()) { error = audio ? "no AAC audio track" : "no H.264 / HEVC / AV1 / VP9 video track"; }
    return found;
}

} // namespace macro
