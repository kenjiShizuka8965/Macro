// The memory checker: what a compiled step does to memory that other threads of the same step can see.
//
// Steps are ordered by a barrier between them (every backend), so the hazards live inside one step:
//   1. Workgroup memory inside a LoopWhile (an error: its threads leave at different times, so the barriers the
//      backends insert would deadlock or be skipped - Kernel.hpp's documented rule, now enforced).
//   2. A plain (non-atomic) store to a storage buffer that more than one thread may hit - unless each thread's
//      words are provably its own: the word index is affine in the thread's coordinates with a stride at least the
//      span one thread touches (ThreadIndex * 4 + 0..3, x + y * width, ...).
//   3. A load of a buffer this step also stores to, that may read another thread's words (no order between threads:
//      it may see the old or the new value).
//   4. Raster programs: fragments of overlapping triangles run in no order, so a plain store from one is a race
//      unless the backend orders fragments per pixel (interlock / raster order groups: not used yet).
// Sound in what it proves (thread-private), conservative otherwise: a finding means "not proven safe" - atomics,
// per-thread words or a separate step fix it; the plan text (MACRO_RENDER_DEBUG=1) lists each one.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>
#include "Plan.hpp"

namespace macro::gfx {
namespace {

/// A value as c[0] * l + c[1] * g + c[2] * j + r, r in [lo, hi]: the thread's x = 64 g + l (compute steps run in
/// groups of 64 along x; other steps: g = 0, l = x), j its row.
constexpr int kVars = 3 + 8; ///< l, g, j, then the iteration of up to 8 loops (LoopInfo::number)
struct Affine {
    bool known = false;
    std::array<double, kVars> c{};
    double lo = 0, hi = 0;
    double sentinel = -1; ///< or this word (a Select's "drop it" index past the buffer: the store is dropped), -1 none
};
using Affines = std::array<Affine, 4>;

Affine Constant(double v) { return {true, {}, v, v}; }
Affine Interval(double lo, double hi) { return {true, {}, lo, hi}; }
Affine Var(int v, double lo = 0) { Affine a{true, {}, lo, lo}; a.c[std::size_t(v)] = 1; return a; }
bool IsConstNoSentinel(const Affine& a);
Affine AddA(const Affine& a, const Affine& b) {
    if (!a.known || !b.known) { return {}; }
    Affine r{true, {}, a.lo + b.lo, a.hi + b.hi};
    for (int i = 0; i < kVars; ++i) { r.c[std::size_t(i)] = a.c[std::size_t(i)] + b.c[std::size_t(i)]; }
    if (a.sentinel >= 0 && b.sentinel < 0 && IsConstNoSentinel(b)) { r.sentinel = a.sentinel + b.lo; }       // (sentinel + constant)
    else if (b.sentinel >= 0 && a.sentinel < 0 && IsConstNoSentinel(a)) { r.sentinel = b.sentinel + a.lo; }
    else if (a.sentinel >= 0 || b.sentinel >= 0) { return {}; }
    return r;
}
Affine Scale(const Affine& a, double k) {
    if (!a.known || a.sentinel >= 0) { return {}; }
    Affine r{true, {}, k >= 0 ? a.lo * k : a.hi * k, k >= 0 ? a.hi * k : a.lo * k};
    for (int i = 0; i < kVars; ++i) { r.c[std::size_t(i)] = a.c[std::size_t(i)] * k; }
    return r;
}
Affine SubA(const Affine& a, const Affine& b) { return AddA(a, Scale(b, -1.0)); }
bool NoVars(const Affine& a) { for (double c : a.c) { if (c != 0) { return false; } } return true; }
bool IsConst(const Affine& a) { return a.known && NoVars(a) && a.lo == a.hi && a.sentinel < 0; }
bool IsConstNoSentinel(const Affine& a) { return IsConst(a); }
bool Integral(double v) { return std::floor(v) == v; }
bool AllIntegralNonNegative(const Affine& a, double d = 1.0) { for (double c : a.c) { if (c < 0 || !Integral(c / d)) { return false; } } return true; }
bool IsLaneX(const Affine& a) { // (x itself: l + 64 g)
    if (!a.known || a.lo != 0 || a.hi != 0) { return false; }
    for (int i = 0; i < kVars; ++i) { if (a.c[std::size_t(i)] != (i == 0 ? 1.0 : i == 1 ? 64.0 : 0.0)) { return false; } }
    return true;
}

/// Known low bits of a word index even when the rest is not known: value mod m in [lo, hi] (m a power of two; m = 1:
/// nothing known). Index = 8 * particle + 4 never meets 8 * other + 0..3, whatever the particles.
struct Residue {
    double m = 1, lo = 0, hi = 0;
};
Residue ResidueOf(const Affine& a) { // from a known affine value: the gcd of its (power-of-two parts of) coefficients
    if (!a.known || a.lo < 0) { return {}; }
    double m = 65536;
    for (double c : a.c) {
        if (c == 0) { continue; }
        if (!Integral(c) || c < 0) { return {}; }
        double p = 1;
        while (p < m && std::fmod(c, p * 2) == 0) { p *= 2; }
        m = std::min(m, p);
    }
    if (a.hi - a.lo >= m) { return {}; }
    const double lo = std::fmod(a.lo, m), hi = lo + (a.hi - a.lo);
    return hi < m ? Residue{m, lo, hi} : Residue{};
}

/// Exact fallback for indices the affine form cannot follow (div / mod by any constant, Select with a dropped
/// out-of-range sentinel, lane splits): when an index depends only on the thread's coordinates, loop iterations and
/// constants, run it for every thread (and iteration) on the CPU and look for two threads on one word. Bounded work:
/// only at plan compile time, and only up to kMaxEvaluations.
constexpr double kMaxEvaluations = 1 << 20;

struct Evaluator {
    const std::vector<Node>& nodes;
    std::vector<std::array<std::uint32_t, 4>> value; // bits per component
    std::vector<std::uint32_t> order;                // the nodes the index needs, in graph order
    std::vector<std::uint32_t> loopsUsed;            // LoopStart nodes it depends on
    bool ok = true;

    explicit Evaluator(const std::vector<Node>& n) : nodes(n), value(n.size()) {}
    static float F(std::uint32_t b) { return std::bit_cast<float>(b); }
    static std::uint32_t B(float f) { return std::bit_cast<std::uint32_t>(f); }

    void Collect(std::uint32_t root) {
        std::vector<char> seen(nodes.size(), 0);
        std::vector<std::uint32_t> stack{root};
        while (!stack.empty() && ok) {
            const std::uint32_t id = stack.back();
            stack.pop_back();
            if (id >= nodes.size() || seen[id]) { continue; }
            seen[id] = 1;
            const Node& nd = nodes[id];
            switch (nd.op) {
                case Op::Const: case Op::Pixel: break;
                case Op::LoopIndex: loopsUsed.push_back(nd.a); break;
                case Op::Add: case Op::Sub: case Op::Mul: case Op::Div: case Op::Min: case Op::Max: case Op::Floor: case Op::Less:
                case Op::Select: case Op::Swizzle: case Op::Combine: case Op::ToInt: case Op::ToFloat: case Op::Then:
                case Op::IAdd: case Op::ISub: case Op::IMul: case Op::IAnd: case Op::IOr: case Op::IXor: case Op::IShl: case Op::IShr:
                case Op::IDiv: case Op::IMod: case Op::Neg: case Op::Abs:
                    for (std::uint32_t x : {nd.a, nd.b, nd.c, nd.d}) { if (x != kNone && !(nd.op == Op::Then && x == nd.c)) { stack.push_back(x); } }
                    break;
                default: ok = false; break; // (uniforms, loads, ...: not fixed by the thread alone)
            }
        }
        for (std::uint32_t i = 0; i < nodes.size(); ++i) { if (seen[i]) { order.push_back(i); } }
        std::sort(loopsUsed.begin(), loopsUsed.end());
        loopsUsed.erase(std::unique(loopsUsed.begin(), loopsUsed.end()), loopsUsed.end());
    }
    std::uint32_t Run(std::uint32_t root, double x, double y, double w, double h, const std::vector<std::pair<std::uint32_t, std::uint32_t>>& iters) {
        for (std::uint32_t id : order) {
            const Node& nd = nodes[id];
            auto& out = value[id];
            auto in = [&](std::uint32_t a, int c) { return a < value.size() ? value[a][std::size_t(c)] : 0u; };
            for (int c = 0; c < 4; ++c) {
                const std::uint32_t A = in(nd.a, c), Bv = in(nd.b, c), C = in(nd.c, c);
                std::uint32_t r = 0;
                switch (nd.op) {
                    case Op::Const: r = B(nd.value[std::size_t(c)]); break;
                    case Op::Pixel: { const float v[4] = {float(x + 0.5), float(y + 0.5), float(w), float(h)}; r = B(v[c]); break; }
                    case Op::LoopIndex: for (const auto& [loop, i] : iters) { if (loop == nd.a) { r = B(float(i)); } } break;
                    case Op::Add: r = B(F(A) + F(Bv)); break;
                    case Op::Sub: r = B(F(A) - F(Bv)); break;
                    case Op::Mul: r = B(F(A) * F(Bv)); break;
                    case Op::Div: r = B(F(A) / F(Bv)); break;
                    case Op::Min: r = B(std::min(F(A), F(Bv))); break;
                    case Op::Max: r = B(std::max(F(A), F(Bv))); break;
                    case Op::Floor: r = B(std::floor(F(A))); break;
                    case Op::Neg: r = B(-F(A)); break;
                    case Op::Abs: r = B(std::fabs(F(A))); break;
                    case Op::Less: r = B(F(A) < F(Bv) ? 1.0f : 0.0f); break;
                    case Op::Select: r = F(A) > 0 ? Bv : C; break;
                    case Op::Swizzle: r = in(nd.a, nd.swz[std::size_t(c)]); break;
                    case Op::Combine: r = in(c == 0 ? nd.a : c == 1 ? nd.b : c == 2 ? nd.c : nd.d, 0); break;
                    case Op::ToInt: r = std::uint32_t(std::int32_t(F(A))); break;
                    case Op::ToFloat: r = B(float(std::int32_t(A))); break;
                    case Op::Then: r = A; break;
                    case Op::IAdd: r = A + Bv; break;
                    case Op::ISub: r = A - Bv; break;
                    case Op::IMul: r = A * Bv; break;
                    case Op::IAnd: r = A & Bv; break;
                    case Op::IOr: r = A | Bv; break;
                    case Op::IXor: r = A ^ Bv; break;
                    case Op::IShl: r = A << (Bv & 31u); break;
                    case Op::IShr: r = A >> (Bv & 31u); break;
                    case Op::IDiv: r = Bv ? A / Bv : 0u; break;
                    case Op::IMod: r = Bv ? A % Bv : 0u; break;
                    default: break;
                }
                out[std::size_t(c)] = r;
            }
        }
        return value[root][0];
    }
};

struct Finding {
    std::string text;
    bool error = false;
    int buffer = -1; ///< storage buffer of a race finding (-1: other)
};

} // namespace

std::uint32_t CheckStepMemory(const Step& step, std::span<const std::uint32_t> words, std::string& report, std::uint32_t& errors) {
    const KernelGraph& graph = step.kernel;
    const std::vector<Node>& nodes = graph.Nodes();
    if (nodes.empty()) { return 0; }
    const bool raster = step.kind == StepKind::Raster;
    const double W = std::max<double>(step.desc.width, 1), H = std::max<double>(step.desc.height, 1);
    const bool groups = step.kind == StepKind::Compute && step.desc.width % 64 == 0;
    const double laneCount = groups ? 64.0 : W, groupCount = groups ? W / 64.0 : 1.0;
    Affine xVar = Var(0);
    if (groups) { xVar.c[1] = 64; }
    const LoopInfo loops = AnalyseLoops(graph);
    std::array<double, kVars> counts{};
    counts[0] = laneCount, counts[1] = groupCount, counts[2] = H;
    std::vector<Affines> a(nodes.size());
    std::vector<std::array<Residue, 4>> res(nodes.size());
    auto get = [&](std::uint32_t id, int c) -> Affine { return id < a.size() ? a[id][std::size_t(c)] : Affine{}; };
    // integer ops read a constant's bits (Bits(8) is the word 8, not the float with those bits)
    auto getI = [&](std::uint32_t id, int c) -> Affine {
        if (id < nodes.size() && nodes[id].op == Op::Const) { return Constant(double(std::bit_cast<std::uint32_t>(nodes[id].value[std::size_t(c)]))); }
        return get(id, c);
    };
    auto pow2 = [](const Affine& y) { return IsConst(y) && y.lo > 0 && Integral(std::log2(y.lo)) ? int(std::log2(y.lo)) : -1; };
    for (std::size_t n = 0; n < nodes.size(); ++n) {
        const Node& nd = nodes[n];
        Affines& out = a[n];
        switch (nd.op) {
            case Op::Const:
                for (int c = 0; c < 4; ++c) {
                    const float v = nd.value[std::size_t(c)];
                    if (std::isfinite(v)) { out[std::size_t(c)] = Constant(v); }
                }
                break;
            case Op::Pixel:
                if (nd.base == kNone && !raster) {
                    Affine x = xVar, y = Var(2);
                    x.lo = x.hi = 0.5, y.lo = y.hi = 0.5;
                    out = {x, y, Constant(W), Constant(H)};
                }
                break;
            case Op::LoopIndex: // the iteration: a variable of its own (0 .. count - 1)
                if (nd.a < nodes.size() && nodes[nd.a].dx > 0) {
                    const std::uint32_t number = nd.a < loops.number.size() ? loops.number[nd.a] : kNone;
                    if (number != kNone && number < 8) {
                        counts[3 + number] = nodes[nd.a].dx;
                        for (Affine& x : out) { x = Var(int(3 + number)); }
                    } else {
                        for (Affine& x : out) { x = Interval(0, nodes[nd.a].dx - 1); }
                    }
                }
                break;
            case Op::Add: case Op::IAdd:
                for (int c = 0; c < 4; ++c) {
                    const Affine x = nd.op == Op::IAdd ? getI(nd.a, c) : get(nd.a, c), y = nd.op == Op::IAdd ? getI(nd.b, c) : get(nd.b, c);
                    if (nd.op == Op::Add && (x.sentinel >= 0 || y.sentinel >= 0)) { continue; } // (sentinels are integer indices only)
                    out[std::size_t(c)] = AddA(x, y);
                }
                break;
            case Op::Sub: case Op::ISub:
                for (int c = 0; c < 4; ++c) { out[std::size_t(c)] = nd.op == Op::ISub ? SubA(getI(nd.a, c), getI(nd.b, c)) : SubA(get(nd.a, c), get(nd.b, c)); }
                break;
            case Op::Mul: case Op::IMul:
                for (int c = 0; c < 4; ++c) {
                    const Affine x = nd.op == Op::IMul ? getI(nd.a, c) : get(nd.a, c), y = nd.op == Op::IMul ? getI(nd.b, c) : get(nd.b, c);
                    out[std::size_t(c)] = IsConst(y) ? Scale(x, y.lo) : IsConst(x) ? Scale(y, x.lo) : Affine{};
                }
                break;
            case Op::IShl:
                for (int c = 0; c < 4; ++c) {
                    const Affine x = getI(nd.a, c), y = getI(nd.b, c);
                    if (IsConst(y) && y.lo >= 0 && y.lo < 32 && Integral(y.lo)) { out[std::size_t(c)] = Scale(x, std::ldexp(1.0, int(y.lo))); }
                }
                break;
            case Op::IAnd: case Op::IMod: // x & 63, x % 64: the lane; else a bounded value
                for (int c = 0; c < 4; ++c) {
                    const Affine x = getI(nd.a, c), y = getI(nd.b, c);
                    const double m = nd.op == Op::IAnd ? (IsConst(y) ? y.lo + 1 : 0) : (IsConst(y) ? y.lo : 0);
                    if (groups && IsLaneX(x) && m == 64) { out[std::size_t(c)] = Var(0); }
                    else if (m > 0 && Integral(std::log2(m))) { out[std::size_t(c)] = Interval(0, m - 1); }
                }
                break;
            case Op::IShr: case Op::IDiv: // x >> 6, x / 64: the group
                for (int c = 0; c < 4; ++c) {
                    const Affine x = getI(nd.a, c), y = getI(nd.b, c);
                    const int sh = nd.op == Op::IShr ? (IsConst(y) && Integral(y.lo) ? int(y.lo) : -1) : pow2(y);
                    if (groups && IsLaneX(x) && sh == 6) { out[std::size_t(c)] = Var(1); }
                    else if (sh >= 0 && x.known && x.lo >= 0 && AllIntegralNonNegative(x, std::ldexp(1.0, sh))) {
                        const double d = std::ldexp(1.0, sh);
                        Affine r = Scale(x, 1.0 / d);
                        r.lo = std::floor(x.lo / d), r.hi = std::floor(x.hi / d);
                        out[std::size_t(c)] = r;
                    }
                }
                break;
            case Op::Floor: case Op::ToInt: // integer coefficients: the thread part stays whole, the rest is floored
                for (int c = 0; c < 4; ++c) {
                    const Affine x = get(nd.a, c);
                    if (x.known && x.sentinel < 0 && AllIntegralNonNegative(x) && x.lo >= 0) { Affine r = x; r.lo = std::floor(x.lo), r.hi = std::floor(x.hi); out[std::size_t(c)] = r; }
                }
                break;
            case Op::ToFloat: case Op::Then:
                out = a[nd.a < a.size() ? nd.a : n];
                if (nd.op == Op::ToFloat) { for (Affine& x : out) { if (x.sentinel >= 0) { x = {}; } } }
                break;
            case Op::Select: // an index or a "drop it" constant past the buffer (checked at the store)
                for (int c = 0; c < 4; ++c) {
                    const Affine x = getI(nd.b, c), y = getI(nd.c, c);
                    if (IsConst(y) && x.known && x.sentinel < 0 && y.lo >= 65536) { Affine r = x; r.sentinel = y.lo; out[std::size_t(c)] = r; }
                    else if (IsConst(x) && y.known && y.sentinel < 0 && x.lo >= 65536) { Affine r = y; r.sentinel = x.lo; out[std::size_t(c)] = r; }
                }
                break;
            case Op::Swizzle:
                for (int c = 0; c < 4; ++c) { out[std::size_t(c)] = get(nd.a, nd.swz[std::size_t(c)]); }
                break;
            case Op::Combine:
                out = {get(nd.a, 0), get(nd.b, 0), get(nd.c, 0), get(nd.d, 0)};
                break;
            default: break; // (Uniform, loads ...: not a function of the thread alone - unknown)
        }
        for (int c = 0; c < 4; ++c) { // low bits that survive unknown values: x * 8, x << 3, + constants
            Residue r = ResidueOf(out[std::size_t(c)]);
            auto ra = [&](std::uint32_t id) -> Residue {
                if (id < nodes.size() && nodes[id].op == Op::Const) { return ResidueOf(Constant(double(std::bit_cast<std::uint32_t>(nodes[id].value[std::size_t(c)])))); }
                return id < res.size() ? res[id][std::size_t(c)] : Residue{};
            };
            if (r.m <= 1) {
                if (nd.op == Op::IMul || nd.op == Op::IShl) {
                    const Affine k = getI(nd.b, c), k2 = getI(nd.a, c);
                    const Affine kk = IsConst(k) ? k : k2;
                    if (IsConst(kk) && kk.lo > 0) {
                        double p = 1;
                        const double f = nd.op == Op::IShl ? std::ldexp(1.0, int(std::min(kk.lo, 16.0))) : kk.lo;
                        while (p < 65536 && std::fmod(f, p * 2) == 0) { p *= 2; }
                        r = {p, 0, 0};
                    }
                } else if (nd.op == Op::IAdd) {
                    const Residue x = ra(nd.a), y = ra(nd.b);
                    const double m = std::min(x.m, y.m);
                    if (m > 1) {
                        const double lo = std::fmod(x.lo, m) + std::fmod(y.lo, m), hi = lo + (x.hi - x.lo) + (y.hi - y.lo);
                        if (hi - lo < m) { r = lo >= m ? Residue{m, lo - m, hi - m} : hi < m ? Residue{m, lo, hi} : Residue{}; }
                    }
                } else if (nd.op == Op::Then || nd.op == Op::Swizzle) {
                    r = nd.op == Op::Then ? ra(nd.a) : (nd.a < res.size() ? res[nd.a][nd.swz[std::size_t(c)]] : Residue{});
                } else if (nd.op == Op::Combine) {
                    const std::uint32_t src = c == 0 ? nd.a : c == 1 ? nd.b : c == 2 ? nd.c : nd.d;
                    r = src < res.size() ? res[src][0] : Residue{};
                }
            }
            res[n][std::size_t(c)] = r;
        }
    }
    // Two accesses whose words differ in their low bits never meet (whoever makes them).
    auto apart = [&](std::uint32_t x, std::uint32_t y) {
        const Residue p = res[nodes[x].a][0], q = res[nodes[y].a][0];
        const double m = std::min(p.m, q.m);
        if (m <= 1) { return false; }
        const double sx = nodes[x].dx == 4 ? 4 : 1, sy = nodes[y].dx == 4 ? 4 : 1;
        const double plo = std::fmod(p.lo, m), phi = plo + (p.hi - p.lo) + sx - 1, qlo = std::fmod(q.lo, m), qhi = qlo + (q.hi - q.lo) + sy - 1;
        if (phi >= m || qhi >= m) { return false; }
        return phi < qlo || qhi < plo;
    };
    // Each thread's words [lo, hi + span - 1] around its c . (l, g, j) are its own when the strides, smallest first,
    // each clear the span below them (a mixed-radix number: distinct threads, disjoint ranges).
    auto threadPrivate = [&](const Affine& idx, double span, int buffer = -1) {
        if (!idx.known) { return false; }
        if (idx.sentinel >= 0 && (buffer < 0 || buffer >= int(words.size()) || idx.sentinel < double(words[std::size_t(buffer)]))) { return false; }
        std::vector<std::pair<double, double>> vars;
        for (int i = 0; i < kVars; ++i) { if (counts[std::size_t(i)] > 1 && (i < 3 || idx.c[std::size_t(i)] != 0)) { vars.push_back({idx.c[std::size_t(i)], counts[std::size_t(i)]}); } }
        std::sort(vars.begin(), vars.end());
        // (a loop variable the index does not use: the same words every iteration - only this thread's, fine)
        double need = idx.hi - idx.lo + span; // what the next stride must clear
        for (const auto& [c, count] : vars) {
            if (count <= 1) { continue; } // (a variable with one value: no other thread)
            if (c < need) { return false; } // (includes c <= 0: threads that share or reverse)
            need = c * (count - 1) + need;
        }
        return true;
    };
    // The exact check: every thread's words of these accesses (buffer b), owner per word; true = no word is touched by
    // two threads where one of them writes. `writes[i]`: access i stores. False also when it cannot tell.
    auto exactlyApart = [&](int b, const std::vector<std::uint32_t>& accesses, const std::vector<bool>& writes) {
        if (raster || b >= int(words.size())) { return false; }
        const double size = words[std::size_t(b)];
        double total = 0;
        std::vector<Evaluator> evals;
        for (std::uint32_t n : accesses) {
            Evaluator e(nodes);
            e.Collect(nodes[n].a);
            if (!e.ok) { return false; }
            double runs = W * H;
            for (std::uint32_t l : e.loopsUsed) { runs *= std::max<double>(nodes[l].dx, 1); }
            total += runs;
            if (total > kMaxEvaluations) { return false; }
            evals.push_back(std::move(e));
        }
        std::unordered_map<std::uint32_t, std::uint32_t> owner, reader; // word -> the thread writing / reading it (~1: several readers)
        auto at = [](std::unordered_map<std::uint32_t, std::uint32_t>& m, std::uint32_t w) -> std::uint32_t& { return m.try_emplace(w, 0xFFFFFFFFu).first->second; };
        for (std::size_t ai = 0; ai < accesses.size(); ++ai) {
            Evaluator& e = evals[ai];
            const std::uint32_t n = accesses[ai];
            const std::uint32_t span = nodes[n].dx == 4 ? 4u : 1u;
            std::vector<std::pair<std::uint32_t, std::uint32_t>> iters;
            for (std::uint32_t l : e.loopsUsed) { iters.push_back({l, 0}); }
            for (double y = 0; y < H; ++y) {
                for (double x = 0; x < W; ++x) {
                    const std::uint32_t thread = std::uint32_t(y * W + x);
                    for (;;) {
                        const std::uint32_t idx = e.Run(nodes[n].a, x, y, W, H, iters);
                        for (std::uint32_t k = 0; k < span; ++k) {
                            const std::uint64_t wd = std::uint64_t(idx) + k;
                            if (wd >= size) { continue; } // (out of range: dropped / reads 0)
                            const std::uint32_t word = std::uint32_t(wd);
                            std::uint32_t& o = at(owner, word);
                            if (o != 0xFFFFFFFFu && o != thread) { return false; } // (another thread writes it)
                            if (writes[ai]) {
                                const auto r = reader.find(word);
                                if (r != reader.end() && r->second != thread) { return false; } // (another thread reads it)
                                o = thread;
                            } else {
                                if (o == 0xFFFFFFFFu) { owner.erase(word); }
                                std::uint32_t& rd = at(reader, word);
                                rd = rd == 0xFFFFFFFFu || rd == thread ? thread : 0xFFFFFFFEu; // (several readers: fine until a writer)
                            }
                        }
                        std::size_t li = 0; // next iteration (odometer over the loops used)
                        while (li < iters.size() && ++iters[li].second >= nodes[iters[li].first].dx) { iters[li].second = 0, ++li; }
                        if (li == iters.size()) { break; }
                    }
                }
            }
        }
        return true;
    };
    std::vector<Finding> found;
    std::vector<bool> storedShared(256, false), storedPlain(256, false);
    std::vector<std::uint32_t> loadsOf[256], plainStoresOf[256], allStoresOf[256];
    for (std::size_t n = 0; n < nodes.size(); ++n) {
        const Node& nd = nodes[n];
        if (nd.op != Op::BufLoad && nd.op != Op::BufStore && nd.op != Op::BufAtomic && nd.op != Op::MatMulAcc && nd.op != Op::MatMulTile) { continue; }
        const bool shared = nd.input == std::uint8_t(KernelContext::kShared) || nd.op == Op::MatMulAcc || nd.op == Op::MatMulTile;
        if (shared) { // 1. workgroup memory inside a LoopWhile
            for (std::uint32_t l = n < loops.inner.size() ? loops.inner[n] : kNone; l != kNone && l < nodes.size(); l = nodes[l].b) {
                const std::uint32_t end = l < loops.end.size() ? loops.end[l] : kNone;
                if (end != kNone && nodes[end].d != kNone) {
                    found.push_back({"workgroup memory used inside a LoopWhile (node " + std::to_string(n) + "): threads leave it at different times - use a fixed Loop", true});
                    break;
                }
            }
            continue;
        }
        if (nd.input < 64 && (graph.disjointBuffers >> nd.input) & 1u) { continue; } // (declared disjoint by its author)
        if (nd.op == Op::BufLoad) { loadsOf[nd.input].push_back(std::uint32_t(n)); continue; }
        if (nd.op == Op::BufAtomic) { continue; } // (atomics: defined whatever the order)
        const double span = nd.dx == 4 ? 4.0 : 1.0;
        if (raster) {
            storedPlain[nd.input] = true;
            found.push_back({"plain store to buffer " + std::to_string(nd.input) + " from a raster program (node " + std::to_string(n) + "): overlapping fragments run in no order - use an atomic", false, -1});
            continue;
        }
        if (!threadPrivate(getI(nd.a, 0), span, nd.input)) {
            storedPlain[nd.input] = true;
            plainStoresOf[nd.input].push_back(std::uint32_t(n)); // (all stores are listed below too)
            found.push_back({"plain store to buffer " + std::to_string(nd.input) + " (node " + std::to_string(n) + ") not proven private to its thread: two threads may write the same word", false, int(nd.input)});
        } else {
            storedShared[nd.input] = true; // (stored, privately: loads must stay private too)
        }
        allStoresOf[nd.input].push_back(std::uint32_t(n));
    }
    for (int b = 0; b < 255; ++b) { // 3. loads of a buffer stored in the same step that may read another thread's words
        if (!storedPlain[std::size_t(b)] && !storedShared[std::size_t(b)]) { continue; }
        for (std::uint32_t n : loadsOf[b]) {
            const double span = nodes[n].dx == 4 ? 4.0 : 1.0;
            // a load meets a store when their words can be the same for two different threads: not when their low
            // bits differ, nor when both index by the same per-thread block (one thread's own words)
            bool racy = raster;
            for (std::uint32_t st : allStoresOf[b]) {
                if (racy) { break; }
                if (apart(n, st)) { continue; }
                const Affine l = get(nodes[n].a, 0), w = get(nodes[st].a, 0);
                if (l.known && w.known && l.c == w.c) {
                    Affine both = l;
                    both.lo = std::min(l.lo, w.lo), both.hi = std::max(l.hi + span, w.hi + (nodes[st].dx == 4 ? 4.0 : 1.0)) - 1;
                    if (threadPrivate(both, 1.0)) { continue; }
                }
                racy = true;
            }
            if (racy) {
                found.push_back({"load from buffer " + std::to_string(b) + " (node " + std::to_string(n) + ") that this step also stores to may read another thread's words: no order between threads", false, b});
            }
        }
    }
    // Buffers the affine form could not clear: the exact check over every thread, once per buffer.
    std::vector<int> cleared;
    for (const Finding& f : found) {
        if (f.buffer < 0 || std::find(cleared.begin(), cleared.end(), f.buffer) != cleared.end() || std::find(cleared.begin(), cleared.end(), -2 - f.buffer) != cleared.end()) { continue; }
        std::vector<std::uint32_t> acc;
        std::vector<bool> wr;
        for (std::uint32_t n : allStoresOf[f.buffer]) { acc.push_back(n), wr.push_back(true); }
        for (std::uint32_t n : loadsOf[f.buffer]) { acc.push_back(n), wr.push_back(false); }
        cleared.push_back(exactlyApart(f.buffer, acc, wr) ? f.buffer : -2 - f.buffer);
    }
    std::erase_if(found, [&](const Finding& f) { return f.buffer >= 0 && std::find(cleared.begin(), cleared.end(), f.buffer) != cleared.end(); });
    for (const Finding& f : found) {
        report += "  memory: " + step.name + ": " + (f.error ? "ERROR " : "") + f.text + "\n";
        errors += f.error ? 1u : 0u;
    }
    return std::uint32_t(found.size());
}

} // namespace macro::gfx
