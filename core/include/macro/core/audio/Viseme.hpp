#pragma once
// Lip sync from a voice (report E item 6): mouth shapes from the audio itself, computed locally on every client from
// the voice stream it already receives (never synced as parameters). Per ~21 ms frame: loudness, a spectral
// envelope, the first two formants (F1 / F2) picked from it, and a soft match against the vowel shapes; hiss (much
// high-band energy) reads as "SS". Weights follow the speech with a fast attack and a slower release.
//
// The 15 viseme slots are the Oculus / VRChat set (sil PP FF TH DD kk CH SS nn RR aa E ih oh ou); this analyser
// drives sil, SS, aa, E, ih, oh and ou (the consonant closures need phoneme timing a frame of audio cannot give).
// VRM faces use aa / ih / ou / ee / oh: VrmWeight maps onto them.
//
//     VisemeAnalyzer lips(48000);
//     lips.Push(voiceSamples);                         // as decoded
//     face.SetWeight("aa", lips.VrmWeight("aa"));      // every frame

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace macro::simd { class Fft; }

namespace macro::audio {

enum class Viseme : std::uint8_t { Sil, PP, FF, TH, DD, kk, CH, SS, nn, RR, aa, E, ih, oh, ou, kCount };
const char* VisemeName(Viseme v);

class VisemeAnalyzer {
public:
    explicit VisemeAnalyzer(int sampleRate = 48000);
    ~VisemeAnalyzer();
    /// Mono samples (-1..1), any count; analyses every complete hop.
    void Push(std::span<const float> samples);
    float Weight(Viseme v) const { return m_weights[std::size_t(v)]; }
    const std::array<float, std::size_t(Viseme::kCount)>& Weights() const { return m_weights; }
    float Volume() const { return m_volume; }  ///< 0..1 (-60 dBFS .. -10 dBFS)
    float F1() const { return m_f1; }          ///< Hz of the last voiced frame (diagnostics)
    float F2() const { return m_f2; }
    /// "aa", "ih", "ou", "ee", "oh" (VRM expression names); 0 for anything else.
    float VrmWeight(std::string_view name) const;
    float attack = 0.5f, release = 0.15f;      ///< per frame, towards the new weights
    float gateDb = -50.0f;                     ///< quieter frames are silence

private:
    void Analyse();
    int m_rate, m_hop, m_size;
    std::unique_ptr<simd::Fft> m_fft;
    std::vector<float> m_buffer, m_window, m_re, m_im, m_mag, m_env;
    std::array<float, std::size_t(Viseme::kCount)> m_weights{};
    float m_volume = 0, m_f1 = 0, m_f2 = 0;
};

} // namespace macro::audio
