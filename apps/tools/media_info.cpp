// media_info: runs media files through the engine's own decoders and says what each one is, or why it is not
// supported. CI's media coverage (tools/ci/ci_runner.py) generates files in many formats and reads this output.
//
//   media_info file.png song.flac clip.mp4 ...
//   file.png: image 320x240
//   song.flac: audio 2 ch, 48000 Hz, 1.00 s
//   clip.mp4: video h264 320x240, 30 frames, 1.00 s, ffmpeg (system, software)
//   bad.webp: FAILED: <the decoder's reason>
//
// Everything through IMediaCodecs, the engine's one media service: images (the system's decoders, then stb_image),
// audio (miniaudio's decoders: WAV, FLAC, MP3 - what the audio module plays). Video: none yet (TODO: hardware decode). Exit code 0 unless a file cannot be read.
#include <cmath>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include "macro/core/Utf8Path.hpp"
#include <memory>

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
            // Decodes every frame: checks the decoder end to end and that presentation times only go forward.
            std::string error;
            auto file = std::make_shared<macro::ByteBuffer>(reinterpret_cast<const std::byte*>(bytes.data()), reinterpret_cast<const std::byte*>(bytes.data()) + bytes.size());
            auto video = codecs->OpenVideo(file, &error);
            if (!video) {
                std::printf("%s: UNSUPPORTED: %s\n", path.c_str(), error.c_str());
                continue;
            }
            macro::VideoFrame frame;
            int frames = 0;
            bool ordered = true;
            std::int64_t last = -1;
            double luma = 0;
            while (frames < 100000 && video->Next(frame)) {
                ordered = ordered && frame.ptsUs > last, last = frame.ptsUs;
                if (frames == 0) { // (green of RGBA, or the luma plane of NV12)
                    if (frame.format == macro::PixelFormat::NV12) { const std::size_t n = std::size_t(frame.width) * frame.height; for (std::size_t i = 0; i < n; ++i) { luma += frame.pixels[i]; } luma /= double(n); }
                    else { for (std::size_t i = 0; i < frame.pixels.size(); i += 4) { luma += frame.pixels[i + 1]; } luma /= double(frame.pixels.size() / 4); }
                }
                ++frames;
            }
            if (frames == 0) {
                std::printf("%s: FAILED: %s video, no frame decoded (%s)\n", path.c_str(), video->Codec().c_str(), video->Error().c_str());
                continue;
            }
            std::printf("%s: video %s %dx%d, %d frames, %.2f s, %s%s, %s, first frame mean %s %.0f\n", path.c_str(), video->Codec().c_str(), frame.width, frame.height, frames,
                        double(video->DurationUs()) / 1e6, video->Decoder().c_str(), ordered ? "" : ", TIMESTAMPS OUT OF ORDER",
                        frame.format == macro::PixelFormat::NV12 ? "NV12 out" : "RGBA out", frame.format == macro::PixelFormat::NV12 ? "luma" : "green", luma);
            if (auto sound = codecs->OpenAudio(file, &error)) { // the soundtrack (what <video> plays through <audio>)
                std::vector<float> block(4096 * std::size_t(std::max(1, sound->Channels())));
                std::uint64_t got = 0;
                double peak = 0;
                while (std::size_t n = sound->Read(block.data(), 4096)) {
                    for (std::size_t i = 0; i < n * std::size_t(sound->Channels()); ++i) { peak = std::max(peak, double(std::fabs(block[i]))); }
                    got += n;
                }
                std::printf("%s: soundtrack %d Hz x %d, %.2f s decoded (header %.2f s), peak %.2f\n", path.c_str(), sound->SampleRate(), sound->Channels(),
                            double(got) / sound->SampleRate(), double(sound->Frames()) / sound->SampleRate(), peak);
            } else {
                std::printf("%s: no playable soundtrack (%s)\n", path.c_str(), error.c_str());
            }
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
