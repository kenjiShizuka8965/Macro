#pragma once
// CRT emulation built from layer-1 ops only (Upload/Kernel/History), so it runs on every backend and the frame
// compiler fuses what it can. Techniques and credits (docs/research/CrtShaders.md):
//   - beam (scanline) profile, horizontal gaussian, exposure curve, masks: Timothy Lottes, crt-lottes / CRTS
//     (public domain)
//   - intensity-dependent beam width: Andrew Duffey, crt-beans (MIT)
//   - phosphor persistence max(new, old * decay), convergence offsets: Mattias Gustavsson, crtemu (MIT / PD)
//   - rolling-scan beam simulator for high-refresh displays: Mark Rejhon (Blur Busters) & Timothy Lottes, CRT Beam
//     Simulator (MIT) - "please credit Blur Busters & Timothy Lottes"
//
//   Image signal = ...;                                  // the game at its native low resolution, linear light
//   Image tube = Crt(f, signal, {960, 720, Format::RGBA16F}, CrtSettings{}, seconds);
//   f.Present(tube);                                     // linear; PNG/swapchain encode to sRGB
#include <cstdint>
#include <string>
#include "macro/gfx/Frame.hpp"

namespace macro::gfx {

enum class CrtMask : std::uint8_t {
    None,
    ApertureGrille, ///< vertical RGB stripes (Trinitron): crisp, brightest
    SlotMask,       ///< RGB stripes broken every other line (most consumer TVs)
    ShadowMask,     ///< staggered triads "RRGGBB / GBBRRG" (Lottes' stretched VGA mask, PC monitors)
};

struct CrtSettings {
    std::string name = "crt";          ///< prefix for this instance's history images
    // beam
    float thinDark = 1.0f;             ///< beam thickness for dark lines (0.5 = touching lines, 1 = thin)
    float thinBright = 0.7f;           ///< bright lines get fatter (crt-beans): smooth highlights, visible gaps in the dark
    float sharpness = -3.0f;           ///< horizontal gaussian exp2(sharpness * d^2), in source pixels (Lottes' hardPix)
    float convergence[3] = {-0.3f, 0.0f, 0.3f}; ///< horizontal offset per gun (R, G, B), source pixels
    // tube
    float warpX = 1.0f / 32.0f, warpY = 1.0f / 24.0f; ///< screen curvature (Lottes' defaults)
    CrtMask mask = CrtMask::ApertureGrille;
    float maskDark = 0.5f;             ///< brightness of the masked-out subpixels
    float persistence[3] = {0.45f, 0.70f, 0.35f}; ///< per-frame phosphor decay (P1 green-ish lingers); 0 = off
    float glow = 0.12f;                ///< halation: light scattered in the glass, added after the mask
    float glowRadius = 2.0f;           ///< source pixels
    float humDepth = 0.035f;           ///< rolling hum bar (mains interference), 0 = off
    float humSpeed = 0.35f;            ///< screens per second
    float vignette = 0.25f;
    bool exposure = true;              ///< compensate scanline + mask darkening with Lottes' CRTS tone curve
};

/// The video signal before the tube: how the picture reached the set. RGB (arcade / SCART: clean), S-Video (luma and
/// chroma apart: soft colour edges), composite (one wire: dot crawl, rainbow fringes on fine luma detail, colour
/// bleed) and RF (composite through an aerial modulator: plus snow and a faint ghost). An NTSC-style encode to YIQ,
/// chroma on a subcarrier whose phase flips every line and every frame, then the set's decode filters.
enum class CrtSignal : std::uint8_t { Rgb, SVideo, Composite, Rf };
struct SignalSettings {
    std::string name = "signal";
    CrtSignal signal = CrtSignal::Composite;
    float cyclesPerLine = 189.0f;  ///< subcarrier cycles across the visible line (NTSC ~189): sets the fringe pitch
    float lumaSharpness = 0.6f;    ///< 1 = sharp luma (chroma subtracted); 0 = a plain notch filter (soft)
    float chromaBandwidth = 0.35f; ///< chroma's share of the luma bandwidth (NTSC I ~1.3 of 4.2 MHz)
    float noise = 0.04f;           ///< RF snow (Rf only)
    float ghost = 0.08f, ghostOffset = 6.0f; ///< RF multipath echo: strength and delay in source pixels
};
/// Applies the signal path to a linear-RGB image at its own (source) resolution; the result feeds Crt().
Image CrtSignalPath(FrameBuilder& f, Image source, const SignalSettings& settings, std::uint64_t frame);

/// The full tube: persistence -> beam (scanlines, horizontal filter, convergence) -> warp -> mask -> glow ->
/// hum -> exposure -> vignette. `signal` and the result are linear RGB. Uses history images named settings.name.*.
Image Crt(FrameBuilder& f, Image signal, ImageDesc screen, const CrtSettings& settings, float seconds);

/// Rolling-scan CRT simulation (Blur Busters / Lottes) for displays faster than the emulated tube, e.g.
/// framesPerHz = 4 shows a 60 Hz CRT on a 240 Hz monitor: each refresh lights only the band the beam passes,
/// and bright pixels spill into following refreshes like overexcited phosphor. Run it on the low-resolution
/// signal *before* Crt() (scaling and masks come after; set CrtSettings::persistence to 0, the simulator already
/// fades the phosphor). `refresh` counts display refreshes. Useless (and
/// flickery) below 2 refreshes per CRT frame. `gain` trades brightness for less motion blur (0.5 at 120 Hz,
/// 0.7 at 240 Hz+).
struct BeamSimulatorSettings {
    std::string name = "beam";
    float framesPerHz = 4.0f;
    float gain = 0.7f;
};
Image CrtBeamSimulator(FrameBuilder& f, Image signal, const BeamSimulatorSettings& settings, std::uint64_t refresh);

} // namespace macro::gfx
