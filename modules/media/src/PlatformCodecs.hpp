#pragma once
// The operating system's image decoders as an IMediaCodecs layer (PlatformImageCodecs.cpp), and format sniffing.
#include <memory>
#include <span>
#include <string>

#include "macro/core/media/IMediaCodecs.hpp"

namespace macro {

/// Apple ImageIO or Windows WIC; nullptr where the system has none to offer (Linux, the Web: the built-in decoders).
std::unique_ptr<IMediaCodecs> CreatePlatformCodecs();
/// Codec libraries the system may have (libwebp, libavif, libjxl, libopus), loaded with dlopen; null if none.
std::unique_ptr<IMediaCodecs> CreateLibraryCodecs();
/// Video streams opened later try the GPU's decoders first (NVDEC, Quick Sync, V4L2) unless this is off
/// (dev.video.hardwareDecode).
void SetVideoHardwareDecode(bool on);
bool VideoHardwareDecode();
/// Opus voice codec (vendor/opus; build option -Dopus): IMediaCodecs voice encoders / decoders only. (OpusCodec.cpp)
std::unique_ptr<IMediaCodecs> CreateOpusCodecs();
/// Music from a fully decoded file (decoders without a streaming path).
std::unique_ptr<IAudioStream> MakePcmStream(AudioPcm pcm);

/// The image format from the file's first bytes: "png", "jpg", "webp", "avif", "heic", "jxl", "tiff", ... or "" when
/// unknown (TGA has no signature).
std::string SniffImageFormat(std::span<const std::byte> file);
/// The same for audio: "wav", "flac", "mp3", "ogg", "m4a", "caf", "aiff", "aac" or "".
std::string SniffAudioFormat(std::span<const std::byte> file);

} // namespace macro
