#pragma once
// A short message as sound, like a dial-up modem: an invite code read out over a phone call, a voice message or a
// speaker next to a microphone. 16-FSK in the telephone band (600-2850 Hz tones, 25 symbols a second = 100 bit/s),
// Reed-Solomon error correction (any 8 bad bytes of a frame are repaired) and a CRC, a preamble the receiver
// finds anywhere in a recording. About 6 s for a 40-byte invite.
//
//   std::vector<float> wav = audio::ModemEncode(AsBytes(invite), 48000);   // play it, or EncodeWav16 it
//   auto got = audio::ModemDecode(recorded, 48000);                          // std::nullopt if nothing was found
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace macro::audio {

struct ModemOptions {
    float amplitude = 0.5f;
};

/// Samples (mono, -1..1) for `payload` (at most 230 bytes).
std::vector<float> ModemEncode(std::span<const std::uint8_t> payload, std::uint32_t sampleRate, const ModemOptions& options = {});
/// The payload of the first frame found in `samples`, or nothing (no frame, or too damaged to repair).
std::optional<std::vector<std::uint8_t>> ModemDecode(std::span<const float> samples, std::uint32_t sampleRate);
/// Seconds of sound for a payload of `bytes`.
double ModemDurationSeconds(std::size_t bytes);

namespace detail {
/// Reed-Solomon over GF(256) (x^8+x^4+x^3+x^2+1, first root 1): `parity` bytes appended / errors repaired in place.
std::vector<std::uint8_t> RsEncode(std::span<const std::uint8_t> message, int parity);
bool RsDecode(std::vector<std::uint8_t>& codeword, int parity); ///< false: too many errors
} // namespace detail

} // namespace macro::audio
