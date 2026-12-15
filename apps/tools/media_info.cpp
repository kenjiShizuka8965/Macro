// media_info: runs media files through the engine's own decoders and says what each one is, or why it is not
// supported. CI's media coverage (tools/ci/ci_runner.py) generates files in many formats and reads this output.
//
//   media_info file.png song.flac clip.mp4 ...
//   file.png: image 320x240
//   song.flac: audio 2 ch, 48000 Hz, 1.00 s
//   clip.mp4: UNSUPPORTED: no video decoder yet
//   bad.webp: FAILED: <the decoder's reason>
//
// Everything through IMediaCodecs, the engine's one media service: images (the system's decoders, then stb_image),
// audio (miniaudio's decoders: WAV, FLAC, MP3 - what the audio module plays). Video: none yet (TODO: hardware decode). Exit code 0 unless a file cannot be read.
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include "macro/core/Utf8Path.hpp"
#include "macro/media/MediaModule.hpp"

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
    macro::Utf8Args utf8Args(argc, argv); // argv as UTF-8 (Windows: from the wide command line)
    argc = utf8Args.Count(), argv = utf8Args.Argv();
    if (argc < 2) {
        std::fprintf(stderr, "usage: media_info file [more ...]\n");
        return 2;
    }
    const auto codecs = macro::CreateDefaultMediaCodecs();
    int unreadable = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string path = argv[i];
        std::string raw;
        if (!macro::ReadFileUtf8(path, raw)) {
            std::printf("%s: FAILED: cannot read\n", path.c_str());
            ++unreadable;
            continue;
        }
        const std::vector<char> bytes(raw.begin(), raw.end());
        const std::size_t dot = path.find_last_of('.');
        const std::string ext = dot == std::string::npos ? "" : Lower(path.substr(dot + 1));
        if (OneOf(ext, {"mp4", "webm", "mkv", "mov", "avi", "ivf", "m4v", "ts"})) {
            std::printf("%s: UNSUPPORTED: no video decoder yet\n", path.c_str());
            continue;
        }
        if (OneOf(ext, {"wav", "flac", "mp3", "ogg", "opus", "m4a", "aac", "aiff", "aif", "wma"})) {
            std::string error;
            const auto pcm = codecs->DecodeAudio(std::as_bytes(std::span(bytes)), &error, 3600.0);
            if (!pcm) {
                std::printf("%s: UNSUPPORTED: %s\n", path.c_str(), error.c_str());
                continue;
            }
            std::printf("%s: audio %d ch, %d Hz, %.2f s (%zu frames decoded)\n", path.c_str(), pcm->channels, pcm->sampleRate,
                        double(pcm->Frames()) / pcm->sampleRate, pcm->Frames());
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
