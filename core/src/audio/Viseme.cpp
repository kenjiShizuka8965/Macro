#include "macro/core/audio/Viseme.hpp"

#include <algorithm>
#include <cmath>

#include "macro/core/simd/Fft.hpp"

namespace macro::audio {

const char* VisemeName(Viseme v) {
    static const char* names[] = {"sil", "PP", "FF", "TH", "DD", "kk", "CH", "SS", "nn", "RR", "aa", "E", "ih", "oh", "ou"};
    return std::size_t(v) < std::size(names) ? names[std::size_t(v)] : "?";
}

VisemeAnalyzer::VisemeAnalyzer(int sampleRate) : m_rate(std::max(sampleRate, 8000)) {
    m_size = 1;
    while (m_size < m_rate / 47) { m_size <<= 1; } // ~21 ms
    m_hop = m_size / 2;
    m_fft = std::make_unique<simd::Fft>(std::size_t(m_size));
    m_window.resize(std::size_t(m_size));
    for (int i = 0; i < m_size; ++i) { m_window[std::size_t(i)] = 0.5f - 0.5f * std::cos(6.2831853f * float(i) / float(m_size)); }
    m_re.resize(std::size_t(m_size)), m_im.resize(std::size_t(m_size)), m_mag.resize(std::size_t(m_size / 2)), m_env.resize(std::size_t(m_size / 2));
    m_weights[std::size_t(Viseme::Sil)] = 1;
}
VisemeAnalyzer::~VisemeAnalyzer() = default;

void VisemeAnalyzer::Push(std::span<const float> samples) {
    m_buffer.insert(m_buffer.end(), samples.begin(), samples.end());
    while (m_buffer.size() >= std::size_t(m_size)) {
        Analyse();
        m_buffer.erase(m_buffer.begin(), m_buffer.begin() + m_hop);
    }
}

void VisemeAnalyzer::Analyse() {
    const std::size_t n = std::size_t(m_size), half = n / 2;
    double energy = 0;
    for (std::size_t i = 0; i < n; ++i) { energy += double(m_buffer[i]) * m_buffer[i]; m_re[i] = m_buffer[i] * m_window[i], m_im[i] = 0; }
    const float db = 10.0f * std::log10(float(energy / double(n)) + 1e-12f);
    m_volume = std::clamp((db + 60.0f) / 50.0f, 0.0f, 1.0f);
    std::array<float, std::size_t(Viseme::kCount)> target{};
    if (db < gateDb) {
        target[std::size_t(Viseme::Sil)] = 1;
    } else {
        m_fft->Forward(m_re.data(), m_im.data());
        const float binHz = float(m_rate) / float(n);
        double low = 0, high = 0;
        for (std::size_t k = 0; k < half; ++k) {
            const float p = m_re[k] * m_re[k] + m_im[k] * m_im[k];
            m_mag[k] = std::sqrt(p);
            const float hz = float(k) * binHz;
            if (hz >= 100 && hz < 3000) { low += p; } else if (hz >= 4000 && hz < 10000) { high += p; }
        }
        // spectral envelope: magnitude smoothed over ~250 Hz (wider than the harmonic spacing of a voice)
        const int w = std::max(1, int(125.0f / binHz));
        for (std::size_t k = 0; k < half; ++k) {
            const std::size_t a = k > std::size_t(w) ? k - std::size_t(w) : 0, b = std::min(half - 1, k + std::size_t(w));
            float sum = 0;
            for (std::size_t j = a; j <= b; ++j) { sum += m_mag[j]; }
            m_env[k] = sum / float(b - a + 1);
        }
        auto peak = [&](float lo, float hi, float after) {
            std::size_t best = 0;
            float bestV = 0;
            for (std::size_t k = std::size_t(std::max(lo, after) / binHz); k < half && float(k) * binHz < hi; ++k) {
                if (k > 0 && k + 1 < half && m_env[k] >= m_env[k - 1] && m_env[k] >= m_env[k + 1] && m_env[k] > bestV) { best = k, bestV = m_env[k]; }
            }
            return best ? float(best) * binHz : 0.0f;
        };
        const float hiss = float(high / (low + high + 1e-12));
        if (hiss > 0.6f) {
            target[std::size_t(Viseme::SS)] = 1;
        } else {
            const float f1 = peak(200, 1000, 0);
            const float f2 = f1 > 0 ? peak(600, 3000, f1 + 250) : 0;
            m_f1 = f1, m_f2 = f2;
            if (f1 <= 0 || f2 <= 0) {
                target[std::size_t(Viseme::aa)] = 0.5f; // voiced but unclear: a neutral open mouth
            } else {
                // soft match in log-formant space (vowel targets after Peterson & Barney, averaged)
                struct V { Viseme v; float f1, f2; };
                static constexpr V vowels[] = {{Viseme::aa, 750, 1200}, {Viseme::E, 550, 1850}, {Viseme::ih, 330, 2200}, {Viseme::oh, 520, 900}, {Viseme::ou, 330, 850}};
                float sum = 0;
                std::array<float, 5> score{};
                for (std::size_t i = 0; i < 5; ++i) {
                    const float d1 = std::log(f1 / vowels[i].f1) / 0.25f, d2 = std::log(f2 / vowels[i].f2) / 0.2f;
                    score[i] = std::exp(-(d1 * d1 + d2 * d2)), sum += score[i];
                }
                for (std::size_t i = 0; i < 5; ++i) { target[std::size_t(vowels[i].v)] = sum > 1e-6f ? score[i] / sum : 0.2f; }
            }
            const float loud = std::clamp((db - gateDb) / 20.0f, 0.0f, 1.0f); // (quiet speech: a smaller mouth)
            for (Viseme v : {Viseme::aa, Viseme::E, Viseme::ih, Viseme::oh, Viseme::ou}) { target[std::size_t(v)] *= loud; }
            target[std::size_t(Viseme::Sil)] = 1.0f - loud;
        }
    }
    for (std::size_t i = 0; i < m_weights.size(); ++i) {
        const float rate = target[i] > m_weights[i] ? attack : release;
        m_weights[i] += (target[i] - m_weights[i]) * rate;
    }
}

float VisemeAnalyzer::VrmWeight(std::string_view name) const {
    if (name == "aa") { return Weight(Viseme::aa); }
    if (name == "ih") { return Weight(Viseme::ih); }
    if (name == "ou") { return Weight(Viseme::ou); }
    if (name == "ee") { return Weight(Viseme::E); }
    if (name == "oh") { return Weight(Viseme::oh); }
    return 0;
}

} // namespace macro::audio
