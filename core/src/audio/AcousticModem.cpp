// Acoustic modem: 16-FSK in the telephone band with Reed-Solomon. See AcousticModem.hpp.
//
// Sound:  0.1 s quiet | preamble: tones 0 / 15 alternating x12 | sync 2 13 6 9 | header | body | 0.1 s quiet
// Header: Reed-Solomon (2 data + 4 parity bytes) of [length, ~length]  -> repairs any 2 bytes
// Body:   Reed-Solomon (data + 16 parity) of [payload, CRC-32]         -> repairs any 8 bytes
// A byte is two symbols (high nibble first), each nibble Gray-coded to a tone so a tone mistaken for its neighbour
// costs one bit. The receiver works at 8 kHz (any input rate is resampled), finds the preamble by correlation,
// refines the timing, and reads each symbol with Goertzel filters on the 16 tones.
#include "macro/core/audio/AcousticModem.hpp"
#include <algorithm>
#include <array>
#include <cmath>

namespace macro::audio {
namespace detail {
namespace {
struct Gf {
    std::array<std::uint8_t, 512> exp{};
    std::array<int, 256> log{};
    Gf() {
        int x = 1;
        for (int i = 0; i < 255; ++i) { exp[std::size_t(i)] = std::uint8_t(x), log[std::size_t(x)] = i; x <<= 1; if (x & 0x100) { x ^= 0x11D; } }
        for (int i = 255; i < 512; ++i) { exp[std::size_t(i)] = exp[std::size_t(i - 255)]; }
    }
    std::uint8_t Mul(std::uint8_t a, std::uint8_t b) const { return a && b ? exp[std::size_t(log[a] + log[b])] : 0; }
    std::uint8_t Div(std::uint8_t a, std::uint8_t b) const { return a ? exp[std::size_t(log[a] + 255 - log[b])] : 0; }
    std::uint8_t Pow2(int e) const { return exp[std::size_t(((e % 255) + 255) % 255)]; } ///< alpha^e
};
const Gf& Field() { static const Gf f; return f; }

/// Evaluates a polynomial stored highest power first (codeword order).
std::uint8_t EvalHigh(std::span<const std::uint8_t> p, std::uint8_t x) {
    const Gf& g = Field();
    std::uint8_t y = 0;
    for (std::uint8_t c : p) { y = g.Mul(y, x) ^ c; }
    return y;
}
/// Evaluates a polynomial stored lowest power first.
std::uint8_t EvalLow(const std::vector<std::uint8_t>& p, std::uint8_t x) {
    const Gf& g = Field();
    std::uint8_t y = 0;
    for (std::size_t i = p.size(); i-- > 0;) { y = g.Mul(y, x) ^ p[i]; }
    return y;
}
} // namespace

std::vector<std::uint8_t> RsEncode(std::span<const std::uint8_t> message, int parity) {
    const Gf& g = Field();
    std::vector<std::uint8_t> gen{1}; // prod (x - alpha^i), i < parity; highest power first
    for (int i = 0; i < parity; ++i) {
        std::vector<std::uint8_t> next(gen.size() + 1, 0);
        for (std::size_t j = 0; j < gen.size(); ++j) { next[j] ^= gen[j], next[j + 1] ^= g.Mul(gen[j], g.Pow2(i)); }
        gen = std::move(next);
    }
    std::vector<std::uint8_t> out(message.begin(), message.end());
    out.resize(message.size() + std::size_t(parity), 0);
    std::vector<std::uint8_t> work = out;
    for (std::size_t i = 0; i < message.size(); ++i) { // long division by the generator
        const std::uint8_t c = work[i];
        if (c == 0) { continue; }
        for (std::size_t j = 1; j < gen.size(); ++j) { work[i + j] ^= g.Mul(gen[j], c); }
    }
    std::copy(work.begin() + std::ptrdiff_t(message.size()), work.end(), out.begin() + std::ptrdiff_t(message.size()));
    return out;
}

bool RsDecode(std::vector<std::uint8_t>& cw, int parity) {
    const Gf& g = Field();
    const int n = int(cw.size());
    std::vector<std::uint8_t> s(static_cast<std::size_t>(parity));
    bool clean = true;
    for (int j = 0; j < parity; ++j) { s[std::size_t(j)] = EvalHigh(cw, g.Pow2(j)), clean &= s[std::size_t(j)] == 0; }
    if (clean) { return true; }
    // Berlekamp-Massey: the error locator Lambda(x) = prod (1 - X_l x), lowest power first
    std::vector<std::uint8_t> c{1}, b{1};
    int l = 0, m = 1;
    std::uint8_t bd = 1;
    for (int k = 0; k < parity; ++k) {
        std::uint8_t d = s[std::size_t(k)];
        for (int i = 1; i <= l && i < int(c.size()); ++i) { d ^= g.Mul(c[std::size_t(i)], s[std::size_t(k - i)]); }
        if (d == 0) { ++m; continue; }
        std::vector<std::uint8_t> t = c;
        const std::uint8_t coef = g.Div(d, bd);
        if (c.size() < b.size() + std::size_t(m)) { c.resize(b.size() + std::size_t(m), 0); }
        for (std::size_t i = 0; i < b.size(); ++i) { c[i + std::size_t(m)] ^= g.Mul(coef, b[i]); }
        if (2 * l <= k) { l = k + 1 - l, b = std::move(t), bd = d, m = 1; }
        else { ++m; }
    }
    c.resize(std::size_t(l + 1));
    if (2 * l > parity) { return false; }
    // Chien search: error at power p where Lambda(alpha^-p) = 0
    std::vector<int> powers;
    for (int p = 0; p < n; ++p) { if (EvalLow(c, g.Pow2(-p)) == 0) { powers.push_back(p); } }
    if (int(powers.size()) != l) { return false; }
    // Forney (first root alpha^0): Y = X * Omega(X^-1) / Lambda'(X^-1), Omega = S(x) Lambda(x) mod x^parity
    std::vector<std::uint8_t> omega(static_cast<std::size_t>(parity), 0);
    for (int i = 0; i < parity; ++i) {
        for (int j = 0; j <= i && j < int(c.size()); ++j) { omega[std::size_t(i)] ^= g.Mul(c[std::size_t(j)], s[std::size_t(i - j)]); }
    }
    std::vector<std::uint8_t> deriv(c.size() > 1 ? c.size() - 1 : 1, 0);
    for (std::size_t i = 1; i < c.size(); i += 2) { deriv[i - 1] = c[i]; } // (char 2: only odd terms survive)
    for (int p : powers) {
        const std::uint8_t xinv = g.Pow2(-p), x = g.Pow2(p);
        const std::uint8_t den = EvalLow(deriv, xinv);
        if (den == 0) { return false; }
        cw[std::size_t(n - 1 - p)] ^= g.Mul(x, g.Div(EvalLow(omega, xinv), den));
    }
    for (int j = 0; j < parity; ++j) { if (EvalHigh(cw, g.Pow2(j)) != 0) { return false; } }
    return true;
}
} // namespace detail

namespace {
constexpr int kTones = 16, kPreamble = 12, kHeaderParity = 4, kBodyParity = 16;
constexpr double kSymbolSeconds = 0.04, kQuietSeconds = 0.1;
constexpr int kSync[4] = {2, 13, 6, 9};
constexpr std::uint32_t kRxRate = 8000;
double ToneHz(int k) { return 600.0 + 150.0 * k; }
int Gray(int v) { return v ^ (v >> 1); }
int Ungray(int g) { int v = g; for (int s = g >> 1; s; s >>= 1) { v ^= s; } return v; }

std::uint32_t Crc32(std::span<const std::uint8_t> d) {
    std::uint32_t c = 0xFFFFFFFFu;
    for (std::uint8_t b : d) { c ^= b; for (int k = 0; k < 8; ++k) { c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u))); } }
    return ~c;
}

struct Writer {
    std::vector<float>& out;
    std::uint32_t rate;
    float amp;
    void Quiet(double seconds) { out.insert(out.end(), std::size_t(seconds * rate), 0.0f); }
    void Tone(int k) {
        const std::size_t n = std::size_t(kSymbolSeconds * rate), ramp = std::size_t(0.004 * rate);
        const double w = 2.0 * 3.14159265358979323846 * ToneHz(k) / rate;
        for (std::size_t i = 0; i < n; ++i) {
            double e = 1.0;
            if (i < ramp) { e = 0.5 - 0.5 * std::cos(3.14159265358979323846 * double(i) / double(ramp)); }
            else if (i >= n - ramp) { e = 0.5 - 0.5 * std::cos(3.14159265358979323846 * double(n - 1 - i) / double(ramp)); }
            out.push_back(float(amp * e * std::sin(w * double(i))));
        }
    }
    void Byte(std::uint8_t b) { Tone(Gray(b >> 4)), Tone(Gray(b & 15)); }
};

/// Goertzel power of `hz` over x[from, from + n).
double Power(std::span<const float> x, std::size_t from, std::size_t n, double hz) {
    const double w = 2.0 * 3.14159265358979323846 * hz / kRxRate, coef = 2.0 * std::cos(w);
    double s1 = 0, s2 = 0;
    for (std::size_t i = from; i < from + n && i < x.size(); ++i) { const double s0 = x[i] + coef * s1 - s2; s2 = s1, s1 = s0; }
    return s1 * s1 + s2 * s2 - coef * s1 * s2;
}

struct Receiver {
    std::span<const float> x;
    std::size_t sym = std::size_t(kSymbolSeconds * kRxRate), guard = std::size_t(0.006 * kRxRate);
    /// The strongest tone of the symbol starting at `at`, and how much stronger it is than the runner-up.
    int Symbol(std::size_t at, double* margin = nullptr) const {
        double best = -1, second = -1;
        int tone = 0;
        for (int k = 0; k < kTones; ++k) {
            const double p = Power(x, at + guard, sym - 2 * guard, ToneHz(k));
            if (p > best) { second = best, best = p, tone = k; } else if (p > second) { second = p; }
        }
        if (margin) { *margin = best / std::max(second, 1e-12); }
        return tone;
    }
    /// How well the preamble fits at `at`: the expected tone's share of the 0/15 pair, summed.
    double PreambleScore(std::size_t at) const {
        double score = 0;
        for (int k = 0; k < kPreamble; ++k) {
            const std::size_t s = at + std::size_t(k) * sym + guard;
            const double a = Power(x, s, sym - 2 * guard, ToneHz(0)), b = Power(x, s, sym - 2 * guard, ToneHz(15));
            const double want = k % 2 == 0 ? a : b, other = k % 2 == 0 ? b : a;
            score += want / (want + other + 1e-9);
        }
        return score / kPreamble;
    }
    std::uint8_t Byte(std::size_t at) const { return std::uint8_t(Ungray(Symbol(at)) << 4 | Ungray(Symbol(at + sym))); }
};

std::vector<float> To8k(std::span<const float> in, std::uint32_t rate) {
    if (rate == kRxRate) { return {in.begin(), in.end()}; }
    std::vector<float> out;
    const double step = double(rate) / kRxRate;
    const int box = std::max(1, int(step + 0.5)); // (a box filter first: keeps what is above 4 kHz from folding down)
    out.reserve(std::size_t(double(in.size()) / step) + 1);
    for (double t = 0; t + box < double(in.size()); t += step) {
        const std::size_t i = std::size_t(t);
        double sum = 0;
        for (int k = 0; k < box; ++k) { sum += in[i + std::size_t(k)]; }
        out.push_back(float(sum / box));
    }
    return out;
}
} // namespace

double ModemDurationSeconds(std::size_t bytes) {
    const std::size_t symbols = kPreamble + 4 + 2 * (2 + kHeaderParity) + 2 * (bytes + 4 + kBodyParity);
    return double(symbols) * kSymbolSeconds + 2 * kQuietSeconds;
}

std::vector<float> ModemEncode(std::span<const std::uint8_t> payload, std::uint32_t sampleRate, const ModemOptions& options) {
    std::vector<float> out;
    if (payload.size() > 230 || sampleRate < 8000) { return out; }
    Writer w{out, sampleRate, options.amplitude};
    w.Quiet(kQuietSeconds);
    for (int k = 0; k < kPreamble; ++k) { w.Tone(k % 2 == 0 ? 0 : 15); }
    for (int t : kSync) { w.Tone(t); }
    const std::uint8_t header[2] = {std::uint8_t(payload.size()), std::uint8_t(~payload.size())};
    for (std::uint8_t b : detail::RsEncode(header, kHeaderParity)) { w.Byte(b); }
    std::vector<std::uint8_t> body(payload.begin(), payload.end());
    const std::uint32_t crc = Crc32(payload);
    for (int i = 0; i < 4; ++i) { body.push_back(std::uint8_t(crc >> (8 * i))); }
    for (std::uint8_t b : detail::RsEncode(body, kBodyParity)) { w.Byte(b); }
    w.Quiet(kQuietSeconds);
    return out;
}

std::optional<std::vector<std::uint8_t>> ModemDecode(std::span<const float> samples, std::uint32_t sampleRate) {
    const std::vector<float> x = To8k(samples, sampleRate);
    Receiver rx{x};
    const std::size_t sym = rx.sym, coarse = sym / 8, preambleLen = kPreamble * sym;
    if (x.size() < preambleLen + 4 * sym) { return std::nullopt; }
    // candidate starts: the preamble's correlation peaks, best first
    std::vector<std::pair<double, std::size_t>> peaks;
    for (std::size_t at = 0; at + preambleLen + 4 * sym < x.size(); at += coarse) {
        const double s = rx.PreambleScore(at);
        if (s > 0.8) { peaks.push_back({s, at}); }
    }
    std::sort(peaks.begin(), peaks.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<std::size_t> tried;
    for (const auto& [score, start] : peaks) {
        if (std::any_of(tried.begin(), tried.end(), [&](std::size_t t) { return (t > start ? t - start : start - t) < sym; })) { continue; }
        tried.push_back(start);
        if (tried.size() > 8) { break; }
        std::size_t at = start; // fine timing: the best offset within a coarse step either way
        double best = score;
        for (std::size_t o = start > coarse ? start - coarse : 0; o <= start + coarse; o += 2) {
            const double s = rx.PreambleScore(o);
            if (s > best) { best = s, at = o; }
        }
        std::size_t p = at + preambleLen;
        bool sync = true;
        for (int t : kSync) { sync &= rx.Symbol(p) == t, p += sym; }
        if (!sync) { continue; }
        std::vector<std::uint8_t> header;
        for (int i = 0; i < 2 + kHeaderParity; ++i) { header.push_back(rx.Byte(p)), p += 2 * sym; }
        if (!detail::RsDecode(header, kHeaderParity) || std::uint8_t(~header[0]) != header[1]) { continue; }
        const std::size_t bytes = std::size_t(header[0]) + 4 + kBodyParity;
        if (p + bytes * 2 * sym > x.size() + sym) { continue; }
        std::vector<std::uint8_t> body;
        for (std::size_t i = 0; i < bytes; ++i) { body.push_back(rx.Byte(p)), p += 2 * sym; }
        if (!detail::RsDecode(body, kBodyParity)) { continue; }
        std::vector<std::uint8_t> payload(body.begin(), body.begin() + header[0]);
        std::uint32_t crc = 0;
        for (int i = 0; i < 4; ++i) { crc |= std::uint32_t(body[std::size_t(header[0]) + std::size_t(i)]) << (8 * i); }
        if (crc != Crc32(payload)) { continue; }
        return payload;
    }
    return std::nullopt;
}

} // namespace macro::audio
