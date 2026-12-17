// Range analysis for storage buffer accesses (docs/research/reports/A_kernel_ir_optimisation_passes.md 2.3):
// each node's components get a float interval and/or an unsigned-integer interval (the 32 bits read as a uint),
// seeded by what is fixed when the frame is compiled - the step's size (Pixel / ThreadId), loop counts, constants -
// and pushed through the arithmetic. A Load / Store / Atomic whose highest word provably fits its buffer is marked
// (KernelGraph::SetInRange) and the emitters drop its bounds check: measured on a 7900 XTX, the checks made a
// streaming kernel 2.7x and a cached one 1.4x slower (gfx_tests BenchBoundsChecks).
//
// Sound by construction: anything not understood is "unknown", and an access with an unknown index keeps its check.
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>
#include "Plan.hpp"

namespace macro::gfx {
namespace {

constexpr double kU32 = 4294967295.0;

struct Range {
    bool f = false, i = false; // known as a float value / as uint bits
    double flo = 0, fhi = 0, ilo = 0, ihi = 0;
};
using Ranges = std::array<Range, 4>;

Range Float(double lo, double hi) { return {true, false, lo, hi, 0, 0}; }
Range Uint(double lo, double hi) { return hi <= kU32 && lo >= 0 ? Range{false, true, 0, 0, lo, hi} : Range{}; }

// Float interval arithmetic (finite results only).
Range FBin(Op op, const Range& a, const Range& b) {
    if (!a.f || !b.f) { return {}; }
    double lo = 0, hi = 0;
    switch (op) {
        case Op::Add: lo = a.flo + b.flo, hi = a.fhi + b.fhi; break;
        case Op::Sub: lo = a.flo - b.fhi, hi = a.fhi - b.flo; break;
        case Op::Mul: {
            const double c[4] = {a.flo * b.flo, a.flo * b.fhi, a.fhi * b.flo, a.fhi * b.fhi};
            lo = std::min(std::min(c[0], c[1]), std::min(c[2], c[3])), hi = std::max(std::max(c[0], c[1]), std::max(c[2], c[3]));
            break;
        }
        case Op::Div: {
            if (b.flo <= 0 && b.fhi >= 0) { return {}; } // (could divide by zero)
            const double c[4] = {a.flo / b.flo, a.flo / b.fhi, a.fhi / b.flo, a.fhi / b.fhi};
            lo = std::min(std::min(c[0], c[1]), std::min(c[2], c[3])), hi = std::max(std::max(c[0], c[1]), std::max(c[2], c[3]));
            // float rounding: widen by a relative ulp-ish margin
            lo -= std::fabs(lo) * 1e-6 + 1e-30, hi += std::fabs(hi) * 1e-6 + 1e-30;
            break;
        }
        case Op::Min: lo = std::min(a.flo, b.flo), hi = std::min(a.fhi, b.fhi); break;
        case Op::Max: lo = std::max(a.flo, b.flo), hi = std::max(a.fhi, b.fhi); break;
        default: return {};
    }
    if (!std::isfinite(lo) || !std::isfinite(hi)) { return {}; }
    // results are float32: keep a small margin for rounding of large values
    return Float(lo - std::fabs(lo) * 1e-7, hi + std::fabs(hi) * 1e-7);
}

double NextPow2Minus1(double x) {
    std::uint64_t v = std::uint64_t(x), p = 1;
    while (p - 1 < v) { p <<= 1; }
    return double(p - 1);
}

Range IBin(Op op, const Range& a, const Range& b) {
    if (!a.i || !b.i) {
        if (op == Op::IAnd && (a.i || b.i)) { return Uint(0, a.i ? a.ihi : b.ihi); } // x & mask <= mask
        return {};
    }
    switch (op) {
        case Op::IAdd: return Uint(a.ilo + b.ilo, a.ihi + b.ihi); // (wrap: Uint drops ranges past 2^32)
        case Op::ISub: return a.ilo >= b.ihi ? Uint(a.ilo - b.ihi, a.ihi - b.ilo) : Range{};
        case Op::IMul: return Uint(a.ilo * b.ilo, a.ihi * b.ihi);
        case Op::IAnd: return Uint(0, std::min(a.ihi, b.ihi));
        case Op::IOr: case Op::IXor: return Uint(0, NextPow2Minus1(std::max(a.ihi, b.ihi)));
        case Op::IShl: return b.ilo == b.ihi && b.ilo < 32 ? Uint(a.ilo * std::ldexp(1.0, int(b.ilo)), a.ihi * std::ldexp(1.0, int(b.ilo))) : Range{};
        case Op::IShr: return b.ilo == b.ihi && b.ilo < 32 ? Uint(std::floor(a.ilo / std::ldexp(1.0, int(b.ilo))), std::floor(a.ihi / std::ldexp(1.0, int(b.ilo)))) : Range{};
        case Op::IDiv: return b.ilo > 0 ? Uint(std::floor(a.ilo / b.ihi), std::floor(a.ihi / b.ilo)) : Uint(0, a.ihi); // (b = 0: 0)
        case Op::IMod: return Uint(0, std::min(a.ihi, std::max(b.ihi - 1, 0.0)));
        default: return {};
    }
}

Range Unite(const Range& a, const Range& b) {
    Range r;
    if (a.f && b.f) { r.f = true, r.flo = std::min(a.flo, b.flo), r.fhi = std::max(a.fhi, b.fhi); }
    if (a.i && b.i) { r.i = true, r.ilo = std::min(a.ilo, b.ilo), r.ihi = std::max(a.ihi, b.ihi); }
    return r;
}

} // namespace

std::uint32_t ProveStorageAccesses(KernelGraph& graph, std::span<const std::uint32_t> words, std::uint32_t width, std::uint32_t height) {
    const std::vector<Node>& nodes = graph.Nodes();
    std::vector<Ranges> r(nodes.size());
    std::vector<std::pair<std::uint32_t, bool>> marks;
    std::uint32_t proven = 0;
    auto get = [&](std::uint32_t id, int c) -> Range { return id < r.size() ? r[id][std::size_t(c)] : Range{}; };
    for (std::size_t n = 0; n < nodes.size(); ++n) {
        const Node& nd = nodes[n];
        Ranges& out = r[n];
        switch (nd.op) {
            case Op::Const:
                for (int c = 0; c < 4; ++c) {
                    const float v = nd.value[std::size_t(c)];
                    out[std::size_t(c)] = std::isfinite(v) ? Float(v, v) : Range{};
                    const double bits = double(std::bit_cast<std::uint32_t>(v));
                    out[std::size_t(c)].i = true, out[std::size_t(c)].ilo = out[std::size_t(c)].ihi = bits;
                }
                break;
            case Op::Pixel:
                if (nd.base == kNone && width && height) { // (x + 0.5, y + 0.5, w, h): threads outside the size exit early
                    out = {Float(0.5, width - 0.5), Float(0.5, height - 0.5), Float(width, width), Float(height, height)};
                }
                break;
            case Op::LoopIndex:
                if (nd.a < nodes.size() && nodes[nd.a].dx > 0) { for (Range& x : out) { x = Float(0, nodes[nd.a].dx - 1); } }
                break;
            case Op::Add: case Op::Sub: case Op::Mul: case Op::Div: case Op::Min: case Op::Max:
                for (int c = 0; c < 4; ++c) { out[std::size_t(c)] = FBin(nd.op, get(nd.a, c), get(nd.b, c)); }
                break;
            case Op::Floor:
                for (int c = 0; c < 4; ++c) { const Range a = get(nd.a, c); if (a.f) { out[std::size_t(c)] = Float(std::floor(a.flo), std::floor(a.fhi)); } }
                break;
            case Op::Abs:
                for (int c = 0; c < 4; ++c) {
                    const Range a = get(nd.a, c);
                    if (a.f) { out[std::size_t(c)] = a.flo >= 0 ? a : a.fhi <= 0 ? Float(-a.fhi, -a.flo) : Float(0, std::max(-a.flo, a.fhi)); }
                }
                break;
            case Op::Neg:
                for (int c = 0; c < 4; ++c) { const Range a = get(nd.a, c); if (a.f) { out[std::size_t(c)] = Float(-a.fhi, -a.flo); } }
                break;
            case Op::Select: // either branch
                for (int c = 0; c < 4; ++c) { out[std::size_t(c)] = Unite(get(nd.b, c), get(nd.c, c)); }
                break;
            case Op::Swizzle:
                for (int c = 0; c < 4; ++c) { out[std::size_t(c)] = get(nd.a, nd.swz[std::size_t(c)]); }
                break;
            case Op::Combine:
                out = {get(nd.a, 0), get(nd.b, 0), get(nd.c, 0), get(nd.d, 0)};
                break;
            case Op::ToInt: // truncation of a known non-negative float (negatives wrap: unknown)
                for (int c = 0; c < 4; ++c) {
                    const Range a = get(nd.a, c);
                    if (a.f && a.flo > -1.0 && a.fhi < 2147483647.0) { out[std::size_t(c)] = Uint(std::trunc(std::max(a.flo, 0.0)), std::trunc(a.fhi)); }
                }
                break;
            case Op::ToFloat:
                for (int c = 0; c < 4; ++c) { const Range a = get(nd.a, c); if (a.i && a.ihi < 2147483647.0) { out[std::size_t(c)] = Float(a.ilo, a.ihi); } }
                break;
            case Op::IAdd: case Op::ISub: case Op::IMul: case Op::IAnd: case Op::IOr: case Op::IXor: case Op::IShl: case Op::IShr: case Op::IDiv: case Op::IMod:
                for (int c = 0; c < 4; ++c) { out[std::size_t(c)] = IBin(nd.op, get(nd.a, c), get(nd.b, c)); }
                break;
            case Op::Then:
                out = r[nd.a < r.size() ? nd.a : n];
                break;
            case Op::BufLoad: case Op::BufStore: case Op::BufAtomic: {
                const Range idx = get(nd.a, 0);
                const double last = nd.op == Op::BufAtomic ? 0.0 : double(nd.dx == 4 ? 3 : std::max<int>(nd.dx, 1) - 1);
                const double size = nd.input == std::uint8_t(KernelContext::kShared) ? double(graph.sharedWords) : nd.input < words.size() ? double(words[nd.input]) : 0.0;
                const bool ok = idx.i && idx.ihi + last < size;
                if (ok != (nd.base != kNone)) { marks.push_back({std::uint32_t(n), ok}); }
                proven += ok ? 1u : 0u;
                break; // (the loaded value: unknown)
            }
            default: break; // unknown
        }
    }
    for (const auto& [node, ok] : marks) { graph.SetInRange(node, ok); }
    return proven;
}

} // namespace macro::gfx
