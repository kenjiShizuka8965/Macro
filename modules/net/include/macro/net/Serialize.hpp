// Packing data for the wire: a bit writer / reader with the encodings games need.
//
//   BitWriter w;
//   w.Bits(flags, 3); w.VarUint(entity); w.Float(speed, 0, 40, 10);   // 10 bits for 0..40 m/s
//   w.Quat(rotation);                                                  // smallest-three: 29 bits
//   transport.Send(peer, channel, w.Bytes());
//   BitReader r(bytes); flags = r.Bits(3); ... if (!r.Ok()) reject;   // reading past the end sets !Ok(), never UB
//
// Encodings: Bits (1..64, little-endian bit order), VarUint / VarInt (7 bits per byte, zig-zag for signed), Float
// (uniform quantisation of [min, max] to n bits; exact at both ends), String (VarUint length + UTF-8 bytes), and
// Quat (the "smallest three": the largest component's index in 2 bits, the other three in [-1/sqrt2, +1/sqrt2] at
// 9 bits each, sign fixed by making the dropped component positive - see docs/research/reports/...-D-networking-
// characters.md). Position helpers are just Float per axis relative to an origin the two sides agree on.
#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace macro::net {

class BitWriter {
public:
    void Bits(std::uint64_t value, int count) {
        for (int i = 0; i < count; ++i) {
            if ((m_bits & 7) == 0) { m_bytes.push_back(std::byte{0}); }
            if ((value >> i) & 1) { m_bytes.back() |= std::byte(1u << (m_bits & 7)); }
            ++m_bits;
        }
    }
    void Bool(bool b) { Bits(b ? 1 : 0, 1); }
    /// Raw bytes (memcpy when byte-aligned).
    void Write(const void* data, std::size_t size) {
        const auto* p = static_cast<const std::byte*>(data);
        if ((m_bits & 7) == 0) { m_bytes.insert(m_bytes.end(), p, p + size), m_bits += size * 8; return; }
        for (std::size_t i = 0; i < size; ++i) { Bits(std::uint8_t(p[i]), 8); }
    }
    void VarUint(std::uint64_t v) {
        do { Bits((v & 0x7f) | (v > 0x7f ? 0x80 : 0), 8), v >>= 7; } while (v);
    }
    void VarInt(std::int64_t v) { VarUint((std::uint64_t(v) << 1) ^ std::uint64_t(v >> 63)); } // (zig-zag: small magnitudes stay small)
    /// [lo, hi] in `bits` bits (values outside are clamped); step = (hi - lo) / (2^bits - 1).
    void Float(float v, float lo, float hi, int bits) {
        const double steps = double((1ull << bits) - 1);
        const double t = std::isfinite(v) ? std::fmin(std::fmax((double(v) - lo) / (double(hi) - lo), 0.0), 1.0) : 0.0;
        Bits(std::uint64_t(std::llround(t * steps)), bits);
    }
    void F32(float v) { std::uint32_t u; std::memcpy(&u, &v, 4); Bits(u, 32); }
    void String(std::string_view s) { VarUint(s.size()); for (char c : s) { Bits(std::uint8_t(c), 8); } }
    /// x, y, z, w (unit quaternion): 2 + 3 x `bits` bits (default 29 bits, ~0.15 degree worst case).
    void Quat(const float q[4], int bits = 9) {
        int largest = 0;
        for (int i = 1; i < 4; ++i) { if (std::fabs(q[i]) > std::fabs(q[largest])) { largest = i; } }
        const float sign = q[largest] < 0 ? -1.0f : 1.0f; // (q and -q are the same rotation: make the dropped one positive)
        Bits(std::uint64_t(largest), 2);
        constexpr float k = 0.70710678f;
        for (int i = 0; i < 4; ++i) { if (i != largest) { Float(q[i] * sign, -k, k, bits); } }
    }
    std::span<const std::byte> Bytes() const { return m_bytes; }
    std::size_t BitCount() const { return m_bits; }
    void Clear() { m_bytes.clear(), m_bits = 0; }

private:
    std::vector<std::byte> m_bytes;
    std::size_t m_bits = 0;
};

class BitReader {
public:
    explicit BitReader(std::span<const std::byte> bytes) : m_bytes(bytes) {}
    std::uint64_t Bits(int count) {
        std::uint64_t v = 0;
        for (int i = 0; i < count; ++i) {
            if (m_bit >= m_bytes.size() * 8) { m_ok = false; return 0; }
            if ((std::uint8_t(m_bytes[m_bit >> 3]) >> (m_bit & 7)) & 1) { v |= 1ull << i; }
            ++m_bit;
        }
        return v;
    }
    bool Bool() { return Bits(1) != 0; }
    /// Raw bytes; false (and !Ok()) if there are not enough.
    bool Read(void* out, std::size_t size) {
        if (size * 8 > Remaining()) { m_ok = false; return false; }
        auto* p = static_cast<std::byte*>(out);
        if ((m_bit & 7) == 0) { std::memcpy(p, m_bytes.data() + (m_bit >> 3), size), m_bit += size * 8; return true; }
        for (std::size_t i = 0; i < size; ++i) { p[i] = std::byte(Bits(8)); }
        return true;
    }
    std::uint64_t VarUint() {
        std::uint64_t v = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            const std::uint64_t b = Bits(8);
            v |= (b & 0x7f) << shift;
            if (!(b & 0x80) || !m_ok) { return v; }
        }
        m_ok = false; // (more than 10 bytes: not ours)
        return 0;
    }
    std::int64_t VarInt() { const std::uint64_t u = VarUint(); return std::int64_t(u >> 1) ^ -std::int64_t(u & 1); }
    float Float(float lo, float hi, int bits) {
        const double steps = double((1ull << bits) - 1);
        return float(double(lo) + double(Bits(bits)) / steps * (double(hi) - lo));
    }
    float F32() { const std::uint32_t u = std::uint32_t(Bits(32)); float v; std::memcpy(&v, &u, 4); return v; }
    std::string String(std::size_t maxBytes = 1 << 16) {
        const std::uint64_t n = VarUint();
        if (n > maxBytes || n * 8 > Remaining()) { m_ok = false; return {}; }
        std::string s(std::size_t(n), '\0');
        for (char& c : s) { c = char(Bits(8)); }
        return s;
    }
    void Quat(float q[4], int bits = 9) {
        const int largest = int(Bits(2));
        constexpr float k = 0.70710678f;
        float sum = 0;
        for (int i = 0; i < 4; ++i) { if (i != largest) { q[i] = Float(-k, k, bits), sum += q[i] * q[i]; } }
        q[largest] = std::sqrt(std::fmax(0.0f, 1.0f - sum));
    }
    bool Ok() const { return m_ok; }
    std::size_t Remaining() const { return m_bytes.size() * 8 - std::min(m_bit, m_bytes.size() * 8); }

private:
    std::span<const std::byte> m_bytes;
    std::size_t m_bit = 0;
    bool m_ok = true;
};

} // namespace macro::net
