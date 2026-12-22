#pragma once
// A small ISO BMFF (MP4 / MOV) demuxer for the video decoders: the first video track's codec, its configuration box
// (avcC / hvcC / av1C / vpcC payload) and every sample's file range, times and sync flag. Not fragmented MP4 yet.
// The first AAC audio track the same way (for the soundtrack of <video>).
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace macro {

struct Mp4Sample {
    std::uint64_t offset = 0;
    std::uint32_t size = 0;
    std::int64_t dts = 0, pts = 0; ///< in the track's timescale
    bool sync = false;
};

struct Mp4Track {
    std::string codec;               ///< "h264", "hevc", "av1", "vp9" (empty: none found)
    std::vector<std::uint8_t> config; ///< the codec configuration record (avcC...), as FFmpeg's extradata
    int width = 0, height = 0;
    int channels = 0, sampleRate = 0; ///< audio tracks
    std::uint32_t timescale = 0;
    std::int64_t duration = 0;       ///< timescale units
    std::vector<Mp4Sample> samples;  ///< decode order
};

/// Parses the first video track; false + `error` when the file is not MP4 or has no supported video.
/// `audio`: the first audio track instead ("aac": mp4a with its AudioSpecificConfig as the config).
bool DemuxMp4(std::span<const std::byte> file, Mp4Track& out, std::string& error, bool audio = false);

} // namespace macro
