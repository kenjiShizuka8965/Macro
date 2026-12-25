// Storage dtypes and GGUF block formats, lowered to word loads + integer / float maths (lib/Dtypes.hpp).
#include "macro/gfx/lib/Dtypes.hpp"

#include <bit>
#include <cmath>
#include <cstring>
#include <limits>

#include "../HeapLayout.hpp" // FloatToHalf / HalfToFloat (the CPU references the backends match)

namespace macro::gfx {

namespace {

struct DtypeInfo { Dtype t; std::uint32_t bits; std::string_view name; bool isFloat; };
constexpr DtypeInfo kInfo[] = {
    {Dtype::Bool, 8, "bool", false}, {Dtype::U8, 8, "u8", false}, {Dtype::I8, 8, "i8", false},
    {Dtype::U16, 16, "u16", false}, {Dtype::I16, 16, "i16", false}, {Dtype::U32, 32, "u32", false}, {Dtype::I32, 32, "i32", false},
    {Dtype::F16, 16, "f16", true}, {Dtype::BF16, 16, "bf16", true}, {Dtype::F32, 32, "f32", true},
    {Dtype::FP8_E4M3, 8, "fp8e4m3", true}, {Dtype::FP8_E5M2, 8, "fp8e5m2", true},
    {Dtype::FP8_E4M3_FNUZ, 8, "fp8e4m3fnuz", true}, {Dtype::FP8_E5M2_FNUZ, 8, "fp8e5m2fnuz", true},
};
static_assert(sizeof(kInfo) / sizeof(kInfo[0]) == std::size_t(Dtype::Count));

/// fp8 layouts. `saturateAbove` (with `inclusive`): finite values from there encode as the largest normal
/// (tinygrad's ovf_threshold: the halfway point to the next code, ties going down).
struct Fp8 {
    int e, m, bias;
    std::uint32_t maxNormal;
    float saturateAbove;
    bool inclusive, fnuz, ieeeInf;
};
Fp8 Fp8Of(Dtype t) {
    switch (t) {
        case Dtype::FP8_E4M3: return {4, 3, 7, 0x7E, 464.0f, false, false, false};
        case Dtype::FP8_E5M2: return {5, 2, 15, 0x7B, 61440.0f, true, false, true};
        case Dtype::FP8_E4M3_FNUZ: return {4, 3, 8, 0x7F, 248.0f, true, true, false};
        default: return {5, 2, 16, 0x7F, 61440.0f, true, true, false}; // FP8_E5M2_FNUZ
    }
}
bool IsFp8(Dtype t) { return t == Dtype::FP8_E4M3 || t == Dtype::FP8_E5M2 || t == Dtype::FP8_E4M3_FNUZ || t == Dtype::FP8_E5M2_FNUZ; }

// ---- graph helpers: conditions are 1 / 0 floats (Select picks where positive)
Expr EqI(Expr bits, std::uint32_t c) { return Less(Abs(ToFloat(bits) - float(c)), Expr(0.5f)); } // small integers only
Expr Not(Expr c) { return 1.0f - c; }
Expr RoundHalfEven(Expr q) { // q >= 0, < 2^22
    const Expr f = Floor(q), d = q - f;
    const Expr up = Max(Less(Expr(0.5f), d), Less(Abs(d - 0.5f), Expr(1e-7f)) * Less(Expr(0.25f), Fract(f * 0.5f)));
    return f + up;
}

/// Inf / NaN tests on |x|'s bits (a = bits & 0x7FFFFFFF) by integer arithmetic alone: the sign bit of a constant
/// minus a, as 0 / 1. (Comparing ToFloat of the exponent and mantissa fields worked everywhere but in the AMD driver's
/// 4-wide encode, which read one NaN as infinity - CI, 7900 XTX.)
Expr NanFlag(Expr a) { return ToFloat(IShr(ISub(Bits(0x7F800000u), a), Bits(31))); }       // a > 0x7F800000
Expr NonFiniteFlag(Expr a) { return ToFloat(IShr(ISub(Bits(0x7F7FFFFFu), a), Bits(31))); } // a >= 0x7F800000

/// f32 -> f16 bits, round to nearest even, on the bits. Not PackHalf2: RADV lowers GLSL packHalf2x16 to a
/// round-towards-zero instruction (v_cvt_pkrtz), so 1e6 became 65504 instead of inf there (CI, 7900 XTX).
Expr EncodeHalfExact(Expr x) {
    const Expr a = IAnd(x, Bits(0x7FFFFFFFu));
    const Expr sign = IAnd(IShr(x, Bits(16)), Bits(0x8000u));
    const Expr af = Abs(x);
    const Expr r = IAdd(IAdd(a, Bits(0xFFFu)), IAnd(IShr(a, Bits(13)), Bits(1)));        // normal: round 13 bits away
    const Expr normal = IShr(ISub(r, Bits(0x38000000u)), Bits(13));                        // rebias 127 -> 15
    const Expr finite = Select(Less(af, Expr(6.103515625e-05f)), ToInt(RoundHalfEven(af * 16777216.0f)), // subnormal: units of 2^-24
                               Select(Less(ToFloat(normal), Expr(31743.5f)), normal, Bits(0x7C00u)));   // overflow -> inf
    const Expr special = Select(NanFlag(a), Bits(0x7E00u), Bits(0x7C00u));
    return IOr(sign, Select(NonFiniteFlag(a), special, finite));
}

Expr DecodeFp8(const Fp8& p, Expr bits) {
    const Expr s = IAnd(IShr(bits, Bits(7)), Bits(1));
    const Expr e = IAnd(IShr(bits, Bits(std::uint32_t(p.m))), Bits((1u << p.e) - 1));
    const Expr m = IAnd(bits, Bits((1u << p.m) - 1));
    const Expr normal = IOr(IShl(s, Bits(31)), IOr(IShl(IAdd(e, Bits(std::uint32_t(127 - p.bias))), Bits(23)), IShl(m, Bits(std::uint32_t(23 - p.m)))));
    const Expr sub = ToFloat(m) * std::ldexp(1.0f, 1 - p.bias - p.m) * (1.0f - 2.0f * ToFloat(s));
    Expr value = Select(EqI(e, 0), sub, normal);
    const Expr nan = Bits(0x7FC00000u);
    if (p.fnuz) {
        value = Select(EqI(bits, 0x80), nan, value);
    } else if (p.ieeeInf) { // e5m2: exponent all ones = inf (m = 0) or NaN
        const Expr top = EqI(e, (1u << p.e) - 1);
        value = Select(top, Select(EqI(m, 0), IOr(IShl(s, Bits(31)), Bits(0x7F800000u)), nan), value);
    } else { // e4m3: only S.1111.111 is NaN
        value = Select(EqI(e, 15) * EqI(m, 7), nan, value);
    }
    return value;
}

Expr EncodeFp8(const Fp8& p, Expr x) {
    const Expr ua = IAnd(x, Bits(0x7FFFFFFFu)), a = Abs(x);
    const Expr sign = ToFloat(IShr(x, Bits(31))); // 0 / 1
    const Expr nonFinite = NonFiniteFlag(ua);
    const Expr isNan = NanFlag(ua);
    // normal: round the f32 mantissa to m bits (nearest even, on the bits), rebias the exponent
    const std::uint32_t drop = std::uint32_t(23 - p.m);
    const Expr r = IAdd(IAdd(ua, Bits((1u << (drop - 1)) - 1)), IAnd(IShr(ua, Bits(drop)), Bits(1)));
    const Expr normal = (ToFloat(IShr(r, Bits(23))) - float(127 - p.bias)) * float(1u << p.m) + ToFloat(IAnd(IShr(r, Bits(drop)), Bits((1u << p.m) - 1)));
    // subnormal: a multiple of the smallest step, rounded to nearest even (2^m = the smallest normal: still right)
    const Expr sub = RoundHalfEven(a * std::ldexp(1.0f, p.bias - 1 + p.m));
    const Expr saturate = p.inclusive ? Not(Less(a, Expr(p.saturateAbove))) : Less(Expr(p.saturateAbove), a);
    Expr mag = Select(saturate, Expr(float(p.maxNormal)), Select(Less(a, Expr(std::ldexp(1.0f, 1 - p.bias))), sub, normal));
    Expr code = mag + 128.0f * sign;
    if (p.fnuz) {
        code = Select(Less(mag, Expr(0.5f)), Expr(0.0f), code); // no negative zero
        code = Select(nonFinite, Expr(128.0f), code);
    } else if (p.ieeeInf) {
        code = Select(nonFinite, Select(isNan, Expr(127.0f), Expr(124.0f)) + 128.0f * sign, code);
    } else {
        code = Select(nonFinite, 127.0f + 128.0f * sign, code);
    }
    return ToInt(code);
}

// ---- CPU references (tinygrad's float_to_fp8 / fp8_to_float, on doubles)
std::uint32_t EncodeFp8Reference(Dtype t, float xf) {
    const Fp8 p = Fp8Of(t);
    const double x = xf;
    if (!std::isfinite(x)) {
        if (p.fnuz) { return 0x80; }
        const std::uint32_t s = std::signbit(x) ? 0x80u : 0u;
        if (p.ieeeInf) { return s | (std::isinf(x) ? 0x7Cu : 0x7Fu); }
        return s | 0x7Fu;
    }
    const std::uint32_t s = std::signbit(x) ? 0x80u : 0u;
    const double a = std::fabs(x);
    if (p.inclusive ? a >= p.saturateAbove : a > p.saturateAbove) { return s | p.maxNormal; }
    std::uint32_t mag;
    if (a < std::ldexp(1.0, 1 - p.bias)) {
        const double q = a * std::ldexp(1.0, p.bias - 1 + p.m);
        double f = std::floor(q);
        const double d = q - f;
        if (d > 0.5 || (d == 0.5 && std::fmod(f, 2.0) == 1.0)) { f += 1; }
        mag = std::uint32_t(f);
    } else {
        int exp = 0;
        const double frac = std::frexp(a, &exp); // a = frac * 2^exp, frac in [0.5, 1)
        double mant = (frac * 2.0 - 1.0) * double(1u << p.m); // fraction bits of the m-bit mantissa
        double f = std::floor(mant);
        const double d = mant - f;
        if (d > 0.5 || (d == 0.5 && std::fmod(f, 2.0) == 1.0)) { f += 1; }
        int e = exp - 1 + p.bias;
        if (f >= double(1u << p.m)) { f = 0, ++e; }
        mag = (std::uint32_t(e) << p.m) | std::uint32_t(f);
    }
    if (p.fnuz && mag == 0) { return 0; }
    return s | mag;
}
float DecodeFp8Reference(Dtype t, std::uint32_t x) {
    const Fp8 p = Fp8Of(t);
    x &= 0xFF;
    if (p.fnuz && x == 0x80) { return std::numeric_limits<float>::quiet_NaN(); }
    const std::uint32_t s = x >> 7, e = (x >> p.m) & ((1u << p.e) - 1), m = x & ((1u << p.m) - 1);
    if (!p.fnuz && e == (1u << p.e) - 1) {
        if (p.ieeeInf) { return m ? std::numeric_limits<float>::quiet_NaN() : (s ? -INFINITY : INFINITY); }
        if (m == (1u << p.m) - 1) { return std::numeric_limits<float>::quiet_NaN(); }
    }
    const double v = e == 0 ? std::ldexp(double(m), 1 - p.bias - p.m) : std::ldexp(1.0 + double(m) / double(1u << p.m), int(e) - p.bias);
    return float(s ? -v : v);
}

/// The word and bit shift of element `index` for a `bits`-wide type.
void Locate(std::uint32_t bits, Expr index, Expr& word, Expr& shift) {
    if (bits >= 32) { word = index, shift = Bits(0); return; }
    const std::uint32_t perWord = 32 / bits, log2 = bits == 8 ? 2 : 1;
    word = IShr(index, Bits(log2));
    shift = IMul(IAnd(index, Bits(perWord - 1)), Bits(bits));
}

} // namespace

std::uint32_t DtypeBits(Dtype t) { return kInfo[std::size_t(t)].bits; }
std::string_view DtypeName(Dtype t) { return kInfo[std::size_t(t)].name; }
bool DtypeIsFloat(Dtype t) { return kInfo[std::size_t(t)].isFloat; }

std::uint32_t EncodeDtype(Dtype t, float v) {
    switch (t) {
        case Dtype::Bool: return v != 0.0f ? 1u : 0u;
        case Dtype::U8: case Dtype::I8: return std::uint32_t(std::int32_t(v)) & 0xFFu;   // (in-range values: a C cast)
        case Dtype::U16: case Dtype::I16: return std::uint32_t(std::int32_t(v)) & 0xFFFFu;
        case Dtype::U32: return v >= 2147483648.0f ? std::uint32_t(std::int32_t(v - 2147483648.0f)) + 0x80000000u : std::uint32_t(std::int32_t(v));
        case Dtype::I32: return std::uint32_t(std::int32_t(v));
        case Dtype::F16: return FloatToHalf(v);
        case Dtype::BF16: {
            const std::uint32_t u = std::bit_cast<std::uint32_t>(v);
            return ((u + 0x7FFFu + ((u >> 16) & 1u)) >> 16) & 0xFFFFu;
        }
        case Dtype::F32: return std::bit_cast<std::uint32_t>(v);
        default: return EncodeFp8Reference(t, v);
    }
}

float DecodeDtype(Dtype t, std::uint32_t b) {
    switch (t) {
        case Dtype::Bool: return (b & 0xFFu) ? 1.0f : 0.0f;
        case Dtype::U8: return float(b & 0xFFu);
        case Dtype::I8: return float(std::int8_t(std::uint8_t(b)));
        case Dtype::U16: return float(b & 0xFFFFu);
        case Dtype::I16: return float(std::int16_t(std::uint16_t(b)));
        case Dtype::U32: return float(b);
        case Dtype::I32: return float(std::int32_t(b));
        case Dtype::F16: return HalfToFloat(std::uint16_t(b));
        case Dtype::BF16: return std::bit_cast<float>((b & 0xFFFFu) << 16);
        case Dtype::F32: return std::bit_cast<float>(b);
        default: return DecodeFp8Reference(t, b);
    }
}

Expr DecodeExpr(Dtype t, Expr bits) {
    switch (t) {
        case Dtype::Bool: return Less(Expr(0.5f), ToFloat(bits));
        case Dtype::U8: case Dtype::U16: return ToFloat(bits);
        case Dtype::I8: return ToFloat(bits) - 256.0f * ToFloat(IShr(bits, Bits(7)));
        case Dtype::I16: return ToFloat(bits) - 65536.0f * ToFloat(IShr(bits, Bits(15)));
        case Dtype::U32: return ToFloat(IShr(bits, Bits(16))) * 65536.0f + ToFloat(IAnd(bits, Bits(0xFFFFu))); // (one rounding, as float(u32))
        case Dtype::I32: return ToFloat(bits);
        case Dtype::F16: return UnpackHalf2(bits).x();
        case Dtype::BF16: return IShl(bits, Bits(16));
        case Dtype::F32: return bits;
        default: return DecodeFp8(Fp8Of(t), bits);
    }
}

Expr EncodeExpr(Dtype t, Expr v) {
    switch (t) {
        case Dtype::Bool: return ToInt(Less(Expr(0.0f), Abs(v)));
        case Dtype::U8: case Dtype::I8: return IAnd(ToInt(v), Bits(0xFFu));
        case Dtype::U16: case Dtype::I16: return IAnd(ToInt(v), Bits(0xFFFFu));
        case Dtype::U32: return Select(Less(v, Expr(2147483648.0f)), ToInt(v), IAdd(ToInt(v - 2147483648.0f), Bits(0x80000000u)));
        case Dtype::I32: return ToInt(v);
        case Dtype::F16: return EncodeHalfExact(v);
        case Dtype::BF16: return IShr(IAdd(IAdd(v, Bits(0x7FFFu)), IAnd(IShr(v, Bits(16)), Bits(1))), Bits(16));
        case Dtype::F32: return v;
        default: return EncodeFp8(Fp8Of(t), v);
    }
}

Expr LoadBitsAs(KernelContext& k, int buffer, Dtype t, Expr index) {
    const std::uint32_t bits = DtypeBits(t);
    Expr word, shift;
    Locate(bits, index, word, shift);
    const Expr w = k.LoadWord(buffer, word);
    return bits >= 32 ? w : IAnd(IShr(w, shift), Bits((1u << bits) - 1));
}

Expr LoadAs(KernelContext& k, int buffer, Dtype t, Expr index) { return DecodeExpr(t, LoadBitsAs(k, buffer, t, index)); }

Expr LoadAs4(KernelContext& k, int buffer, Dtype t, Expr index) {
    const std::uint32_t bits = DtypeBits(t);
    if (bits == 32) { // one 4-word load; decode lane by lane
        const Expr w = k.Load(buffer, index);
        return Combine(DecodeExpr(t, w.x()), DecodeExpr(t, w.y()), DecodeExpr(t, w.z()), DecodeExpr(t, w.w()));
    }
    Expr lanes[4];
    if (bits == 8) {
        const Expr w = k.LoadWord(buffer, IShr(index, Bits(2)));
        for (std::uint32_t e = 0; e < 4; ++e) { lanes[e] = DecodeExpr(t, IAnd(IShr(w, Bits(8 * e)), Bits(0xFF))); }
    } else {
        const Expr word = IShr(index, Bits(1));
        const Expr w0 = k.LoadWord(buffer, word), w1 = k.LoadWord(buffer, IAdd(word, Bits(1)));
        for (std::uint32_t e = 0; e < 4; ++e) { lanes[e] = DecodeExpr(t, IAnd(IShr(e < 2 ? w0 : w1, Bits(16 * (e & 1))), Bits(0xFFFF))); }
    }
    return Combine(lanes[0].x(), lanes[1].x(), lanes[2].x(), lanes[3].x());
}

Expr StoreAs(KernelContext& k, int buffer, Dtype t, Expr index, Expr value) {
    const std::uint32_t bits = DtypeBits(t);
    const Expr code = EncodeExpr(t, value);
    if (bits >= 32) { return k.StoreWord(buffer, index, code); }
    Expr word, shift;
    Locate(bits, index, word, shift);
    const Expr mask = IShl(Bits((1u << bits) - 1), shift);
    k.Atomic(AtomicOp::And, buffer, word, IXor(mask, Bits(0xFFFFFFFFu)));
    return k.Atomic(AtomicOp::Or, buffer, word, IShl(code, shift));
}

Expr StoreAs4(KernelContext& k, int buffer, Dtype t, Expr index, Expr value) {
    const std::uint32_t bits = DtypeBits(t);
    const Expr c[4] = {EncodeExpr(t, value.x()), EncodeExpr(t, value.y()), EncodeExpr(t, value.z()), EncodeExpr(t, value.w())};
    if (bits == 32) { return k.Store(buffer, index, Combine(c[0].x(), c[1].x(), c[2].x(), c[3].x())); }
    if (bits == 8) { return k.StoreWord(buffer, IShr(index, Bits(2)), IOr(IOr(c[0], IShl(c[1], Bits(8))), IOr(IShl(c[2], Bits(16)), IShl(c[3], Bits(24))))); }
    const Expr word = IShr(index, Bits(1));
    k.StoreWord(buffer, word, IOr(c[0], IShl(c[1], Bits(16))));
    return k.StoreWord(buffer, IAdd(word, Bits(1)), IOr(c[2], IShl(c[3], Bits(16))));
}

// ---------------------------------------------------------------------------------------------- GGUF blocks

namespace {
struct QuantInfo { QuantFormat f; std::uint32_t bytes; std::string_view name; };
constexpr QuantInfo kQuant[] = {{QuantFormat::Q8_0, 34, "q8_0"}, {QuantFormat::Q4_0, 18, "q4_0"}, {QuantFormat::Q4_1, 20, "q4_1"},
                                {QuantFormat::Q5_0, 22, "q5_0"}, {QuantFormat::Q5_1, 24, "q5_1"}, {QuantFormat::MXFP4, 17, "mxfp4"},
                                {QuantFormat::Q4_K, 144, "q4_K"}, {QuantFormat::Q6_K, 210, "q6_K"}};
static_assert(sizeof(kQuant) / sizeof(kQuant[0]) == std::size_t(QuantFormat::Count));
constexpr int kFp4[16] = {0, 1, 2, 3, 4, 6, 8, 12, 0, -1, -2, -3, -4, -6, -8, -12}; // ggml kvalues_mxfp4 (2 x E2M1)

/// Byte `at` (a byte index) of the buffer, zero-extended.
Expr Byte(KernelContext& k, int buffer, Expr at) {
    return IAnd(IShr(k.LoadWord(buffer, IShr(at, Bits(2))), IMul(IAnd(at, Bits(3)), Bits(8))), Bits(0xFF));
}
/// A little-endian 16-bit value at an even byte index.
Expr Half16(KernelContext& k, int buffer, Expr at) {
    return IAnd(IShr(k.LoadWord(buffer, IShr(at, Bits(2))), IMul(IAnd(at, Bits(2)), Bits(8))), Bits(0xFFFF));
}
/// Byte at + e (e = 0..3) through the two words that hold bytes at .. at + 3 (any alignment): the four bytes of a
/// LoadQuant4 share both loads.
Expr ByteOf4(KernelContext& k, int buffer, Expr at, std::uint32_t e) {
    const Expr word = IShr(at, Bits(2)), shift = IMul(IAnd(at, Bits(3)), Bits(8));
    const Expr w0 = k.LoadWord(buffer, word), w1 = k.LoadWord(buffer, IAdd(word, Bits(1)));
    const Expr pos = IAdd(shift, Bits(8 * e));                                 // bit position in the 64-bit pair
    const Expr inFirst = Less(ToFloat(pos), Expr(31.5f));
    return IAnd(Select(inFirst, IShr(w0, pos), IShr(w1, ISub(pos, Bits(32)))), Bits(0xFF));
}
float E8m0Half(std::uint32_t e) { return e < 2 ? std::bit_cast<float>(0x00200000u << e) : std::bit_cast<float>((e - 1) << 23); }
} // namespace

std::uint32_t QuantBlockElements(QuantFormat f) { return f == QuantFormat::Q4_K || f == QuantFormat::Q6_K ? 256u : 32u; }
std::uint32_t QuantBlockBytes(QuantFormat f) { return kQuant[std::size_t(f)].bytes; }
std::string_view QuantName(QuantFormat f) { return kQuant[std::size_t(f)].name; }

namespace {
/// Element j + e of the block at byte `base` (e a constant 0..3; j a multiple of 4 when e > 0, so j + e stays in one
/// half of the block). Shared by LoadQuant and LoadQuant4: identical sub-expressions (scales, bytes) are one node.
Expr QuantElement(KernelContext& k, int buffer, QuantFormat f, Expr base, Expr j, std::uint32_t e) {
    const Expr low = Less(ToFloat(j), Expr(15.5f));              // first half of the block: low nibbles
    const Expr j16 = IAnd(j, Bits(15));
    const Expr je = IAdd(j, Bits(e));
    auto nibble = [&](std::uint32_t qsAt) {                       // element j+e's 4 bits (qs[(j+e) % 16], low or high)
        const Expr b = ByteOf4(k, buffer, IAdd(base, IAdd(Bits(qsAt), j16)), e);
        return Select(low, IAnd(b, Bits(15)), IShr(b, Bits(4)));
    };
    auto fp16 = [&](std::uint32_t at) { return UnpackHalf2(Half16(k, buffer, IAdd(base, Bits(at)))).x(); };
    auto fifthBit = [&](std::uint32_t qhAt) { // bit j+e of the block's 32-bit qh (unaligned: two 16-bit reads)
        const Expr lo = Half16(k, buffer, IAdd(base, Bits(qhAt))), hi = Half16(k, buffer, IAdd(base, Bits(qhAt + 2)));
        return IAnd(IShr(IOr(lo, IShl(hi, Bits(16))), je), Bits(1));
    };
    if (f == QuantFormat::Q4_K) { // d, dmin, 12 bytes of 6-bit scales / mins, 128 bytes of nibbles (ggml get_scale_min_k4)
        const Expr g = IShr(je, Bits(6)), hi = IAnd(IShr(je, Bits(5)), Bits(1)), l = IAnd(je, Bits(31));
        const Expr qb = ByteOf4(k, buffer, IAdd(base, IAdd(Bits(16), IAdd(IMul(g, Bits(32)), IAnd(j, Bits(31))))), e);
        const Expr q = Select(Less(ToFloat(hi), Expr(0.5f)), IAnd(qb, Bits(15)), IShr(qb, Bits(4)));
        (void)l;
        const Expr sj = IAdd(IMul(g, Bits(2)), hi); // sub-block 0..7
        auto sb = [&](Expr at) { return Byte(k, buffer, IAdd(base, IAdd(Bits(4), at))); };
        const Expr firstFour = Less(ToFloat(sj), Expr(3.5f));
        const Expr jLow = IAnd(sj, Bits(3));                       // j, or j - 4
        const Expr sc = Select(firstFour, IAnd(sb(jLow), Bits(63)), IOr(IAnd(sb(IAdd(jLow, Bits(8))), Bits(15)), IShl(IShr(sb(jLow), Bits(6)), Bits(4))));
        const Expr mn = Select(firstFour, IAnd(sb(IAdd(jLow, Bits(4))), Bits(63)), IOr(IShr(sb(IAdd(jLow, Bits(8))), Bits(4)), IShl(IShr(sb(IAdd(jLow, Bits(4))), Bits(6)), Bits(4))));
        return fp16(0) * ToFloat(sc) * ToFloat(q) - fp16(2) * ToFloat(mn);
    }
    if (f == QuantFormat::Q6_K) { // 128 bytes low nibbles, 64 bytes of 2-bit highs, 16 int8 scales, d
        const Expr half = IShr(je, Bits(7)), r = IAnd(je, Bits(127)), quarter = IShr(r, Bits(5));
        const Expr l0 = IAnd(j, Bits(31)); // (j's lane 0; e is added inside ByteOf4)
        const Expr qlAt = IAdd(base, IAdd(IMul(half, Bits(64)), IAdd(l0, IMul(IAnd(quarter, Bits(1)), Bits(32)))));
        const Expr qlb = ByteOf4(k, buffer, qlAt, e);
        const Expr low = Select(Less(ToFloat(quarter), Expr(1.5f)), IAnd(qlb, Bits(15)), IShr(qlb, Bits(4)));
        const Expr qhb = ByteOf4(k, buffer, IAdd(base, IAdd(Bits(128), IAdd(IMul(half, Bits(32)), l0))), e);
        const Expr high = IAnd(IShr(qhb, IMul(quarter, Bits(2))), Bits(3));
        const Expr q = ToFloat(IOr(low, IShl(high, Bits(4)))) - 32.0f;
        const Expr scAt = IAdd(base, IAdd(Bits(192), IAdd(IMul(half, Bits(8)), IAdd(IShr(IAnd(je, Bits(31)), Bits(4)), IMul(quarter, Bits(2))))));
        const Expr scb = Byte(k, buffer, scAt);
        const Expr sc = ToFloat(scb) - 256.0f * ToFloat(IShr(scb, Bits(7)));
        return fp16(208) * sc * q;
    }
    switch (f) {
        case QuantFormat::Q8_0: {
            const Expr q = ByteOf4(k, buffer, IAdd(base, IAdd(Bits(2), j)), e);
            return fp16(0) * (ToFloat(q) - 256.0f * ToFloat(IShr(q, Bits(7))));
        }
        case QuantFormat::Q4_0: return fp16(0) * (ToFloat(nibble(2)) - 8.0f);
        case QuantFormat::Q4_1: return fp16(0) * ToFloat(nibble(4)) + fp16(2);
        case QuantFormat::Q5_0: return fp16(0) * (ToFloat(IOr(nibble(6), IShl(fifthBit(2), Bits(4)))) - 16.0f);
        case QuantFormat::Q5_1: return fp16(0) * ToFloat(IOr(nibble(8), IShl(fifthBit(4), Bits(4)))) + fp16(2);
        default: { // MXFP4: E8M0 scale (halved) x the E2M1 table
            const Expr s = Byte(k, buffer, base);
            const Expr scale = Select(Less(ToFloat(s), Expr(1.5f)), IShl(Bits(0x00200000u), s), IShl(ISub(s, Bits(1)), Bits(23)));
            const Expr q = nibble(1);
            const Expr i = ToFloat(IAnd(q, Bits(7))); // magnitude index -> {0,1,2,3,4,6,8,12}, negative when q >= 8
            const Expr mag = Select(Less(i, Expr(4.5f)), i, Select(Less(i, Expr(5.5f)), Expr(6.0f), Select(Less(i, Expr(6.5f)), Expr(8.0f), Expr(12.0f))));
            return mag * (1.0f - 2.0f * ToFloat(IShr(q, Bits(3)))) * scale;
        }
    }
}
} // namespace

Expr LoadQuant(KernelContext& k, int buffer, QuantFormat f, Expr index) {
    const std::uint32_t shift = QuantBlockElements(f) == 256 ? 8 : 5;
    return QuantElement(k, buffer, f, IMul(IShr(index, Bits(shift)), Bits(QuantBlockBytes(f))), IAnd(index, Bits(QuantBlockElements(f) - 1)), 0);
}

Expr LoadQuant4(KernelContext& k, int buffer, QuantFormat f, Expr index) {
    const std::uint32_t shift = QuantBlockElements(f) == 256 ? 8 : 5;
    const Expr base = IMul(IShr(index, Bits(shift)), Bits(QuantBlockBytes(f))), j = IAnd(index, Bits(QuantBlockElements(f) - 1));
    return Combine(QuantElement(k, buffer, f, base, j, 0).x(), QuantElement(k, buffer, f, base, j, 1).x(), QuantElement(k, buffer, f, base, j, 2).x(),
                   QuantElement(k, buffer, f, base, j, 3).x());
}

std::vector<float> DequantizeReference(QuantFormat f, std::span<const std::uint8_t> b, std::size_t count) {
    std::vector<float> out(count, 0.0f);
    const std::uint32_t bytes = QuantBlockBytes(f);
    auto half = [&](std::size_t at) { return HalfToFloat(std::uint16_t(b[at] | (b[at + 1] << 8))); };
    if (f == QuantFormat::Q4_K || f == QuantFormat::Q6_K) { // ggml dequantize_row_q4_K / _q6_K
        for (std::size_t blk = 0; blk * 256 < count && (blk + 1) * bytes <= b.size(); ++blk) {
            const std::uint8_t* x = &b[blk * bytes];
            float* y = &out[blk * 256];
            if (f == QuantFormat::Q4_K) {
                const float d = HalfToFloat(std::uint16_t(x[0] | (x[1] << 8))), mn = HalfToFloat(std::uint16_t(x[2] | (x[3] << 8)));
                const std::uint8_t* sc = x + 4;
                const std::uint8_t* q = x + 16;
                auto scaleMin = [&](int j, std::uint8_t& s, std::uint8_t& m) {
                    if (j < 4) { s = sc[j] & 63, m = sc[j + 4] & 63; }
                    else { s = std::uint8_t((sc[j + 4] & 0xF) | ((sc[j - 4] >> 6) << 4)), m = std::uint8_t((sc[j + 4] >> 4) | ((sc[j] >> 6) << 4)); }
                };
                int is = 0;
                for (int j = 0; j < 256; j += 64) {
                    std::uint8_t s, m;
                    scaleMin(is, s, m);
                    const float d1 = d * float(s), m1 = mn * float(m);
                    scaleMin(is + 1, s, m);
                    const float d2 = d * float(s), m2 = mn * float(m);
                    for (int l = 0; l < 32; ++l) { y[j + l] = d1 * float(q[l] & 0xF) - m1; }
                    for (int l = 0; l < 32; ++l) { y[j + 32 + l] = d2 * float(q[l] >> 4) - m2; }
                    q += 32, is += 2;
                }
            } else {
                const float d = HalfToFloat(std::uint16_t(x[208] | (x[209] << 8)));
                const std::uint8_t* ql = x;
                const std::uint8_t* qh = x + 128;
                const std::int8_t* sc = reinterpret_cast<const std::int8_t*>(x + 192);
                for (int n = 0; n < 256; n += 128) {
                    for (int l = 0; l < 32; ++l) {
                        const int is = l / 16;
                        const int q1 = int((ql[l] & 0xF) | (((qh[l] >> 0) & 3) << 4)) - 32, q2 = int((ql[l + 32] & 0xF) | (((qh[l] >> 2) & 3) << 4)) - 32;
                        const int q3 = int((ql[l] >> 4) | (((qh[l] >> 4) & 3) << 4)) - 32, q4 = int((ql[l + 32] >> 4) | (((qh[l] >> 6) & 3) << 4)) - 32;
                        y[n + l] = d * float(sc[is]) * float(q1), y[n + l + 32] = d * float(sc[is + 2]) * float(q2);
                        y[n + l + 64] = d * float(sc[is + 4]) * float(q3), y[n + l + 96] = d * float(sc[is + 6]) * float(q4);
                    }
                    ql += 64, qh += 32, sc += 8;
                }
            }
        }
        return out;
    }
    for (std::size_t blk = 0; blk * 32 < count && (blk + 1) * bytes <= b.size(); ++blk) {
        const std::size_t o = blk * bytes;
        for (int j = 0; j < 16; ++j) {
            float x0 = 0, x1 = 0;
            switch (f) {
                case QuantFormat::Q8_0: x0 = half(o) * float(std::int8_t(b[o + 2 + std::size_t(j)])), x1 = half(o) * float(std::int8_t(b[o + 2 + 16 + std::size_t(j)])); break;
                case QuantFormat::Q4_0: x0 = float((b[o + 2 + std::size_t(j)] & 15) - 8) * half(o), x1 = float((b[o + 2 + std::size_t(j)] >> 4) - 8) * half(o); break;
                case QuantFormat::Q4_1: x0 = float(b[o + 4 + std::size_t(j)] & 15) * half(o) + half(o + 2), x1 = float(b[o + 4 + std::size_t(j)] >> 4) * half(o) + half(o + 2); break;
                case QuantFormat::Q5_0: case QuantFormat::Q5_1: {
                    const bool one = f == QuantFormat::Q5_1;
                    const std::size_t qh = o + (one ? 4 : 2), qs = o + (one ? 8 : 6);
                    std::uint32_t h = 0;
                    std::memcpy(&h, &b[qh], 4);
                    const int xh0 = int(((h >> (j + 0)) << 4) & 0x10), xh1 = int((h >> (j + 12)) & 0x10);
                    const int q0 = (b[qs + std::size_t(j)] & 15) | xh0, q1 = (b[qs + std::size_t(j)] >> 4) | xh1;
                    x0 = one ? float(q0) * half(o) + half(o + 2) : float(q0 - 16) * half(o);
                    x1 = one ? float(q1) * half(o) + half(o + 2) : float(q1 - 16) * half(o);
                    break;
                }
                default: {
                    const float d = E8m0Half(b[o]);
                    x0 = float(kFp4[b[o + 1 + std::size_t(j)] & 15]) * d, x1 = float(kFp4[b[o + 1 + std::size_t(j)] >> 4]) * d;
                    break;
                }
            }
            if (blk * 32 + std::size_t(j) < count) { out[blk * 32 + std::size_t(j)] = x0; }
            if (blk * 32 + 16 + std::size_t(j) < count) { out[blk * 32 + 16 + std::size_t(j)] = x1; }
        }
    }
    return out;
}

} // namespace macro::gfx
