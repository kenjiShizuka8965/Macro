// media_info: runs media files through the engine's own decoders and says what each one is, or why it is not
// supported. CI's media coverage (tools/ci/ci_runner.py) generates files in many formats and reads this output.
//
//   media_info file.png song.flac clip.mp4 ...
//   file.png: image 320x240
//   song.flac: audio 2 ch, 48000 Hz, 1.00 s
//   clip.mp4: UNSUPPORTED: no video decoder yet
//   bad.webp: FAILED: <the decoder's reason>
//
// Images: IMediaCodecs (the media module: stb_image). Audio: miniaudio's decoder (WAV, FLAC, MP3; what the audio
// module plays). Video: none yet (TODO: hardware decode). Exit code 0 unless a file cannot be read.
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include "macro/media/MediaModule.hpp"
#include "miniaudio.h"

namespace {

std::string Lower(std::string s) {
    for (char& c : s) { c = char(std::tolower(static_cast<unsigned char>(c))); }
    return s;
}

bool OneOf(const std::string& ext, std::initializer_list<const char*> list) {
    return std::any_of(list.begin(), list.end(), [&](const char* e) { return ext == e; });
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: media_info file [more ...]\n");
        return 2;
    }
    const auto codecs = macro::CreateDefaultMediaCodecs();
    int unreadable = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string path = argv[i];
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            std::printf("%s: FAILED: cannot read\n", path.c_str());
            ++unreadable;
            continue;
        }
        const std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const std::size_t dot = path.find_last_of('.');
        const std::string ext = dot == std::string::npos ? "" : Lower(path.substr(dot + 1));
        if (OneOf(ext, {"mp4", "webm", "mkv", "mov", "avi", "ivf", "m4v", "ts"})) {
            std::printf("%s: UNSUPPORTED: no video decoder yet\n", path.c_str());
            continue;
        }
        if (OneOf(ext, {"wav", "flac", "mp3", "ogg", "opus", "m4a", "aac", "aiff", "aif", "wma"})) {
            ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 0, 0);
            ma_decoder d;
            if (ma_decoder_init_memory(bytes.data(), bytes.size(), &cfg, &d) != MA_SUCCESS) {
                std::printf("%s: UNSUPPORTED: the audio decoder does not read this format\n", path.c_str());
                continue;
            }
            ma_uint64 frames = 0;
            ma_decoder_get_length_in_pcm_frames(&d, &frames);
            std::vector<float> chunk(4096 * std::max<ma_uint32>(d.outputChannels, 1));
            ma_uint64 read = 0, total = 0;
            while (ma_decoder_read_pcm_frames(&d, chunk.data(), 4096, &read) == MA_SUCCESS && read > 0) { total += read; } // decode it all
            std::printf("%s: audio %u ch, %u Hz, %.2f s (%llu frames decoded)\n", path.c_str(), d.outputChannels, d.outputSampleRate,
                        d.outputSampleRate ? double(total) / d.outputSampleRate : 0.0, static_cast<unsigned long long>(total));
            ma_decoder_uninit(&d);
            continue;
        }
        const std::vector<std::string> formats = codecs->ImageFormats();
        std::string error;
        const auto image = codecs->DecodeImage(std::as_bytes(std::span(bytes)), &error);
        if (image) {
            std::printf("%s: image %dx%d\n", path.c_str(), image->width, image->height);
        } else if (std::find(formats.begin(), formats.end(), ext) == formats.end()) {
            std::printf("%s: UNSUPPORTED: no image decoder for .%s (%s)\n", path.c_str(), ext.c_str(), error.c_str());
        } else {
            std::printf("%s: FAILED: %s\n", path.c_str(), error.c_str());
        }
    }
    return unreadable ? 1 : 0;
}
