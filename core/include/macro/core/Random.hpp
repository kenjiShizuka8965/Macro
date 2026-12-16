#pragma once
// The single random number source for the engine and games.
// PCG32 (O'Neill 2014): tiny state, fast, statistically strong and - crucially for replays and RL -
// fully deterministic for a given (seed, stream). Independent streams let systems draw numbers
// without disturbing each other (e.g. track generation vs. AI noise).
#include <cstdint>
#include "macro/core/Math.hpp"

namespace macro {

class Random {
public:
    constexpr explicit Random(std::uint64_t seed = 0x853c49e6748fea9bull, std::uint64_t stream = 0xda3e39cb94b95bdbull) noexcept {
        Seed(seed, stream);
    }

    constexpr void Seed(std::uint64_t seed, std::uint64_t stream = 0xda3e39cb94b95bdbull) noexcept {
        m_state = 0u;
        m_increment = (stream << 1u) | 1u;
        NextU32();
        m_state += seed;
        NextU32();
    }

    /// Creates an independent generator (different stream) derived from this one's next output.
    constexpr Random Fork(std::uint64_t streamId) noexcept {
        const std::uint64_t high = NextU32(); // (two statements: the same seed on every compiler)
        const std::uint64_t seed = (high << 32u) | NextU32();
        return Random{seed, streamId};
    }

    constexpr std::uint32_t NextU32() noexcept {
        const std::uint64_t old = m_state;
        m_state = old * 6364136223846793005ull + m_increment;
        const auto xorShifted = static_cast<std::uint32_t>(((old >> 18u) ^ old) >> 27u);
        const auto rot = static_cast<std::uint32_t>(old >> 59u);
        return (xorShifted >> rot) | (xorShifted << ((~rot + 1u) & 31u));
    }

    /// Uniform integer in [0, bound) without modulo bias.
    constexpr std::uint32_t NextBounded(std::uint32_t bound) noexcept {
        if (bound == 0) { return 0; }
        const std::uint32_t threshold = (~bound + 1u) % bound;
        for (;;) {
            const std::uint32_t r = NextU32();
            if (r >= threshold) { return r % bound; }
        }
    }
    /// Uniform integer in [minInclusive, maxInclusive].
    constexpr int Range(int minInclusive, int maxInclusive) noexcept {
        if (maxInclusive <= minInclusive) { return minInclusive; }
        const auto span = static_cast<std::uint32_t>(static_cast<std::int64_t>(maxInclusive) - minInclusive + 1); // (0 = the full range)
        if (span == 0u) { return static_cast<int>(NextU32()); }
        return static_cast<int>(static_cast<std::int64_t>(minInclusive) + static_cast<std::int64_t>(NextBounded(span)));
    }
    /// Uniform float in [0, 1).
    constexpr float NextFloat() noexcept { return static_cast<float>(NextU32() >> 8) * (1.0f / 16777216.0f); }
    /// Uniform float in [min, max).
    constexpr float Range(float min, float max) noexcept { return min + (max - min) * NextFloat(); }
    constexpr bool Chance(float probability) noexcept { return NextFloat() < probability; }
    /// Standard normal sample (Box-Muller).
    float Gaussian(float mean = 0.0f, float stdDev = 1.0f) noexcept {
        const float u1 = std::max(NextFloat(), 1e-7f);
        const float u2 = NextFloat();
        return mean + stdDev * std::sqrt(-2.0f * std::log(u1)) * std::cos(kTau * u2);
    }
    Vec2 UnitVector() noexcept { return Vec2::FromAngle(Range(0.0f, kTau)); }
    Vec2 InRect(const Rect& r) noexcept { return {Range(r.min.x, r.max.x), Range(r.min.y, r.max.y)}; }

    constexpr std::uint64_t State() const noexcept { return m_state; }

private:
    std::uint64_t m_state = 0;
    std::uint64_t m_increment = 1;
};

} // namespace macro
