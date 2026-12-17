#pragma once
// gfx standard library: colour spaces and tone mappers as kernel-graph builders (see Math.hpp). Sources, all
// permissive: three.js ColorManagement (sRGB, MIT), TheRealMJP/BakingLab's ACES fit (MIT) with Godot's tonemap.glsl
// (MIT) constants (exposure bias 1.8), three.js's AgX chunk (MIT, the Filament matrices), KhronosGroup/ToneMapping's
// PBR_Neutral/pbrNeutral.glsl (Apache-2.0), and OKLab (Bottosson, public domain / MIT). Branchless where the source
// branches (Select), so no divergence on the GPU.
#include <cstdint>

#include "macro/gfx/lib/Math.hpp"

namespace macro::gfx::lib {

/// A 3x3 matrix (three rows) times a float4 vector (w ignored): Combine(dot(r0, p), dot(r1, p), dot(r2, p), 0).
inline Expr MulRows3(Expr r0, Expr r1, Expr r2, Expr p) { return Combine(Dot3(r0, p), Dot3(r1, p), Dot3(r2, p), Expr(0.0f)); }

// ---- sRGB transfer functions (three.js ColorManagement / IEC 61966-2-1)
inline Expr SrgbEncode(Expr c) { // linear -> sRGB
    const Expr lo = c * 12.92f;
    const Expr hi = Pow(Max(c, Expr(0.0f)), 1.0f / 2.4f) * 1.055f - 0.055f;
    return Select(c - 0.0031308f, hi, lo); // c >= 0.0031308 ? hi : lo
}
inline Expr SrgbDecode(Expr c) { // sRGB -> linear
    const Expr lo = c / 12.92f;
    const Expr hi = Pow((c + 0.055f) / 1.055f, 2.4f);
    return Select(c - 0.04045f, hi, lo);
}

// ---- ACES filmic fit (BakingLab ACES.hlsl, MIT; input / output matrices + exposure bias 1.8 as in Godot)
inline Expr AcesFitted(Expr color) {
    // row-major rows of the GLSL mat3 listings (GLSL constructors take columns; these are their transposes)
    color = MulRows3(Combine(0.59719f, 0.07600f, 0.02840f, 0), Combine(0.35458f, 0.90834f, 0.13383f, 0),
                    Combine(0.04823f, 0.01566f, 0.83777f, 0), color);
    const Expr x = color * 1.8f; // exposure bias
    const Expr a = color * (x + 0.0245786f) - 0.000090537f;
    const Expr b = color * (0.983729f * x + 0.4329510f) + 0.238081f;
    color = a / b;
    color = MulRows3(Combine(1.60475f, -0.10208f, -0.00327f, 0), Combine(-0.53108f, 1.10813f, -0.07276f, 0),
                    Combine(-0.07367f, -0.00605f, 1.07602f, 0), color);
    return Saturate(color);
}

// ---- AgX (three.js AGXToneMapping, MIT; Filament's matrices, rec 2020 working space)
inline Expr AgxDefaultContrastApprox(Expr x) { // the sigmoid approx (iolite's minimal AgX, via three.js)
    const Expr x2 = x * x, x4 = x2 * x2;
    return 15.5f * x4 * x2 - 40.14f * x4 * x + 31.96f * x4 - 6.868f * x2 * x + 0.4298f * x2 + 0.1191f * x - 0.00232f;
}
inline Expr AgXToneMapping(Expr color, float exposure = 1.0f) {
    constexpr float kAgxMinEv = -12.47393f, kAgxMaxEv = 4.026069f; // log2(2^-10 * 0.18) / log2(2^6.5 * 0.18)
    color = color * exposure;
    color = MulRows3(Combine(0.6274f, 0.3293f, 0.0433f, 0), Combine(0.0691f, 0.9195f, 0.0113f, 0),
                    Combine(0.0164f, 0.0880f, 0.8956f, 0), color); // linear sRGB -> rec 2020
    color = MulRows3(Combine(0.856627153315983f, 0.0951212405381588f, 0.0482516061458583f, 0),
                    Combine(0.137318972929847f, 0.761241990602591f, 0.101439036467562f, 0),
                    Combine(0.11189821299995f, 0.0767994186031903f, 0.811302368396859f, 0), color); // AgX inset
    color = Max(color, Expr(1e-10f));
    color = Clamp(Log(color) * 1.4426950408889634f, Expr(kAgxMinEv), Expr(kAgxMaxEv)); // log2 (the IR has log e)
    color = (color - kAgxMinEv) / (kAgxMaxEv - kAgxMinEv);
    color = AgxDefaultContrastApprox(color);
    color = MulRows3(Combine(1.1271005818144368f, -0.11060664309660323f, -0.016493938717834573f, 0),
                    Combine(-0.1413297634984383f, 1.157823702216272f, -0.016493938717834257f, 0),
                    Combine(-0.14132976349843826f, -0.11060664309660294f, 1.2519364065950405f, 0), color); // outset
    color = Pow(Max(color, Expr(0.0f)), 2.2f);
    color = MulRows3(Combine(1.6605f, -0.5876f, -0.0728f, 0), Combine(-0.1246f, 1.1329f, -0.0083f, 0),
                    Combine(-0.0182f, -0.1006f, 1.1187f, 0), color); // rec 2020 -> linear sRGB
    return Saturate(color);
}

// ---- Khronos PBR Neutral (KhronosGroup/ToneMapping PBR_Neutral/pbrNeutral.glsl, Apache-2.0): only compresses
// bright values (a pre-tonemapper), branchless with Select.
inline Expr PbrNeutralToneMapping(Expr color) {
    constexpr float kStart = 0.8f - 0.04f, kDesaturation = 0.15f;
    const Expr x = Min(color.x(), Min(color.y(), color.z()));
    const Expr offset = Select(x - 0.08f, x - x * x * 6.25f, 0.04f); // x < 0.08 ? x - 6.25x^2 : 0.04
    color = color - offset;
    const Expr peak = Max(color.x(), Max(color.y(), color.z()));
    const Expr d = 1.0f - kStart;
    const Expr newPeak = 1.0f - d * d / Max(peak + d - kStart, Expr(1e-6f)); // (peak >= kStart: >= d, never 0)
    const Expr compressing = Step(kStart, peak);                             // peak >= kStart ? 1 : 0
    const Expr scale = Mix(1.0f, newPeak / Max(peak, Expr(1e-6f)), compressing);
    color = color * scale;
    const Expr g = compressing * (1.0f - 1.0f / (kDesaturation * (peak - newPeak) * compressing + 1.0f));
    return Mix(color, newPeak, g); // g = 0 below kStart: the colour passes through
}

// ---- OKLab (Bottosson, https://bottosson.github.io/posts/oklab/, public domain / MIT): linear sRGB <-> OKLab.
inline Expr OkLabFromLinearSrgb(Expr rgb) {
    const Expr l = 0.4122214708f * rgb.x() + 0.536338055f * rgb.y() + 0.0514459929f * rgb.z();
    const Expr m = 0.2119034982f * rgb.x() + 0.6806995451f * rgb.y() + 0.1073969566f * rgb.z();
    const Expr s = 0.0883024619f * rgb.x() + 0.2817188376f * rgb.y() + 0.6299787005f * rgb.z();
    const Expr cube = Pow(Max(Combine(l, m, s, 0), Expr(0.0f)), 1.0f / 3.0f); // cbrt (LMS is non-negative for valid colours)
    return Combine(0.2104542553f * cube.x() + 0.7936177850f * cube.y() - 0.0040720468f * cube.z(),
                   1.9779984951f * cube.x() - 2.4285922050f * cube.y() + 0.4505937099f * cube.z(),
                   0.0259040371f * cube.x() + 0.7827717662f * cube.y() - 0.8086757660f * cube.z(), 0);
}
inline Expr OkLabToLinearSrgb(Expr lab) {
    const Expr cube = Combine(lab.x() + 0.3963377774f * lab.y() + 0.2158037573f * lab.z(),
                              lab.x() - 0.1055613458f * lab.y() - 0.0638541728f * lab.z(),
                              lab.x() - 0.0894841775f * lab.y() - 1.2914855480f * lab.z(), 0);
    const Expr lms = cube * cube * cube;
    return Combine(4.0767416621f * lms.x() - 3.3077115913f * lms.y() + 0.2309699292f * lms.z(),
                   -1.2684380046f * lms.x() + 2.6097574011f * lms.y() - 0.3413193965f * lms.z(),
                   -0.0041960863f * lms.x() - 0.7034186147f * lms.y() + 1.7076147010f * lms.z(), 0);
}

} // namespace macro::gfx::lib
