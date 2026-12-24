#pragma once
// Ogg Opus decoding (OggOpus.cpp) with an Opus decoder supplied by the caller.
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include "macro/core/media/IMediaCodecs.hpp"

namespace macro {

struct OpusFunctions { // libopus' opus_decoder_create / opus_decoder_destroy / opus_decode_float
    void* (*create)(std::int32_t rate, int channels, int* error) = nullptr;
    void (*destroy)(void* decoder) = nullptr;
    int (*decode)(void* decoder, const std::uint8_t* data, std::int32_t size, float* pcm, int frames, int fec) = nullptr;
};
std::optional<AudioPcm> DecodeOggOpus(std::span<const std::byte> file, std::string* error, double maxSeconds, const OpusFunctions& fns);

} // namespace macro
