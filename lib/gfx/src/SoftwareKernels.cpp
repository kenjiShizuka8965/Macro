// Software backend, part 1: kernel graphs.
//
// A fused kernel graph is turned into a tiny register program once per plan (CompileKernel), then run every frame
// over row segments of kLanes pixels (RunKernel). Each register holds 4 components x kLanes floats in
// structure-of-arrays order, so every op is a simple loop the C++ compiler turns into SIMD. Before running,
// three cheap analyses, the same ones a GPU shader compiler does:
//   1. Invariant hoisting - nodes that do not depend on the pixel (constants, uniforms and maths on them) run once
//      per job instead of once per segment.
//   2. Live components - each node computes only the components somebody reads: `.x()` maths is 4x cheaper.
//   3. Register allocation - a value's slot is reused after its last reader, so the working set stays in L1
//      (fused graphs have hundreds of nodes; one slot is 1 KiB).
// Transcendentals use FastMath.hpp (vectorisable); everything else is plain arithmetic.
#include <span>
#include <atomic>
#include <cstring>
#include <array>
#include <bit>
#include <algorithm>
#include <cmath>
#include "FastMath.hpp"
#include "HeapLayout.hpp"
#include "Software.hpp"
#include "macro/core/JobSystem.hpp"
#include "macro/core/Cpu.hpp"
#include "macro/core/Simd.hpp"

namespace macro::gfx {

namespace {

constexpr std::uint32_t kLanes = 64;
constexpr std::uint32_t kN = 4 * kLanes;

bool IsPerPixelSource(Op op) {
    return op == Op::Pixel || op == Op::Sample || op == Op::SampleUV || op == Op::ClampCoord || op == Op::Varying || op == Op::SampleNearest || op == Op::Fwidth ||
           op == Op::Clip || // per pixel always: it accumulates into the kill register, reset per tile
           op == Op::LoopStart || op == Op::LoopIndex || op == Op::LoopEnd || // loops run in the per-pixel code (jumps)
           op == Op::LoopCarry || op == Op::LoopCarryNext || op == Op::LoopCarryResult ||
           op == Op::MatMulTile || // per lane (its place in the tile) and reads workgroup memory
           op == Op::BufStore || op == Op::BufAtomic; // side effects: once per invocation
}

/// Which components of each operand an op reads, given the components of its result that are needed.
void OperandNeeds(const Node& n, std::uint8_t need, std::uint8_t& a, std::uint8_t& b, std::uint8_t& c, std::uint8_t& d, std::uint8_t& base) {
    a = b = c = d = base = 0;
    if (need == 0) { return; }
    switch (n.op) {
        case Op::Const: case Op::Uniform: case Op::Varying: case Op::Instance: case Op::Corner: case Op::Attribute: case Op::Count: break;
        case Op::Pixel: case Op::Sample: base = 3; break;          // reads base.xy
        case Op::ClampCoord: case Op::SampleUV: case Op::SampleNearest: a = 3; break; // reads a.xy
        case Op::Dot3: a = b = 7; break;
        case Op::Dot4: a = b = 15; break;
        case Op::Swizzle:
            for (int k = 0; k < 4; ++k) { if (need & (1 << k)) { a |= std::uint8_t(1 << n.swz[k]); } }
            break;
        case Op::Clip: a = 1, b = need; break; // test.x; the value passes through
        case Op::LoopStart: a = 0xf, c = 1; break; // init (whole: the acc register is copied); b is the enclosing loop, not data; c orders memory
        case Op::LoopIndex: break;              // reads the loop's counter, not a register
        case Op::LoopEnd: a = b = 0xf, c = 1, d = 1; break;
        case Op::LoopCarry: b = 0xf; break;                 // init (whole: the state register is copied); a is the loop, not data
        case Op::LoopCarryNext: a = b = 0xf, c = 1; break;  // the carry (its state is set up there), its next value; c orders memory
        case Op::LoopCarryResult: a = 0xf, b = 1; break;    // the carry's state; b: the loop (it must run)
        case Op::BufLoad: a = 1, c = 1; break;  // the index; c: an earlier store (runs first)
        case Op::BufStore: a = 1, b = n.dx == 1 ? 1 : 0xf, c = 1; break;
        case Op::BufAtomic: a = b = d = 1, c = 1; break;
        case Op::Then: a = need, c = 1; break;
        case Op::PackHalf2: a = 3; break;   // a.xy
        case Op::MatMulAcc: c = 1; break;   // memory order only
        case Op::Interlock: c = 1; break;   // memory order only (the rasteriser runs a pixel's fragments in order)
        case Op::MatMulTile: a = 0xf, c = 1; break;
        case Op::UnpackHalf2: a = 1; break; // a.x
        case Op::Combine: // component k of the result is component x of operand k
            a = (need & 1) ? 1 : 0, b = (need & 2) ? 1 : 0, c = (need & 4) ? 1 : 0, d = (need & 8) ? 1 : 0;
            break;
        default: a = b = c = need; break; // element-wise
    }
}

} // namespace

KernelProgram CompileKernel(const KernelGraph& graph) {
    const auto& nodes = graph.Nodes();
    const std::uint32_t count = static_cast<std::uint32_t>(nodes.size());
    KernelProgram p;
    p.graphNodes = count;
    p.sharedWords = graph.sharedWords;

    // 1. live components, backwards from the root (which writes all four)
    std::vector<std::uint8_t> need(count, 0);
    need[graph.root] = 0xf;
    for (std::uint32_t i = count; i-- > 0;) {
        std::uint8_t na, nb, nc, nd, nbase;
        OperandNeeds(nodes[i], need[i], na, nb, nc, nd, nbase);
        const Node& n = nodes[i];
        if (n.a != kNone) { need[n.a] |= na; }
        if (n.b != kNone) { need[n.b] |= nb; }
        if (n.c != kNone) { need[n.c] |= nc; }
        if (n.d != kNone) { need[n.d] |= nd; }
        if (n.base != kNone) { need[n.base] |= nbase; }
    }

    // 2. invariance (operands always come before their users)
    std::vector<bool> invariant(count, false);
    for (std::uint32_t i = 0; i < count; ++i) {
        const Node& n = nodes[i];
        bool inv = !IsPerPixelSource(n.op);
        for (std::uint32_t o : {n.a, n.b, n.c, n.d, n.base}) { inv = inv && (o == kNone || invariant[o]); }
        invariant[i] = inv;
    }

    // 2b. row invariance: values that only depend on invariant values and on the pixel's y / the image size. A swizzle
    //     reading only .y/.z/.w of the pixel qualifies even when other nodes need .x: it reads a private row copy of
    //     the pixel (rowPixel below).
    auto isPixel = [&](std::uint32_t id) { return id != kNone && nodes[id].op == Op::Pixel && nodes[id].base == kNone; };
    std::vector<bool> perRow(count, false);
    std::vector<bool> readsRowPixel(count, false);
    for (std::uint32_t i = 0; i < count; ++i) {
        const Node& n = nodes[i];
        if (invariant[i] || need[i] == 0) { continue; }
        bool row = false;
        if (isPixel(i)) {
            row = !(need[i] & 1u);
        } else if (n.op == Op::Swizzle && isPixel(n.a)) {
            row = true;
            for (int k = 0; k < 4; ++k) {
                if ((need[i] >> k) & 1u) { row = row && n.swz[std::size_t(k)] != 0; }
            }
            readsRowPixel[i] = row && !perRow[n.a];
        } else if (!IsPerPixelSource(n.op) && n.op != Op::Fwidth) {
            row = true;
            for (std::uint32_t o : {n.a, n.b, n.c, n.d, n.base}) { row = row && (o == kNone || invariant[o] || perRow[o]); }
        }
        perRow[i] = row;
    }

    // 3. order: loops (KernelContext::Loop) need their bodies contiguous, after the loop-invariant values made
    //    inside them; without loops this is index order.
    const LoopInfo loops = AnalyseLoops(graph);
    if (!loops.valid) { // (Renderer::EndFrame skips such frames; this only keeps the program well formed)
        KernelProgram zero;
        zero.slots = 1;
        zero.invariant.push_back({});
        return zero;
    }
    std::vector<bool> liveNode(count);
    for (std::uint32_t i = 0; i < count; ++i) { liveNode[i] = need[i] != 0; }
    std::vector<std::uint32_t> order, pos(count, kNone);
    for (const EmitStep& st : EmissionOrder(graph, liveNode, loops)) {
        if (st.kind == EmitStep::Node) { pos[st.id] = std::uint32_t(order.size()), order.push_back(st.id); }
    }
    const auto encloses = [&](std::uint32_t outer, std::uint32_t in) {
        for (std::uint32_t l = in;; l = nodes[l].b) {
            if (l == outer) { return true; }
            if (l == kNone) { return false; }
        }
    };

    // 3b. fused multiply-add: a per-pixel Mul whose only reader is an Add in the same loop body becomes part of that
    //     Add (one instruction: the product never goes through a register). Its operands are read at the Add instead.
    std::vector<std::uint32_t> users(count, 0);
    for (std::uint32_t i : order) {
        const Node& n = nodes[i];
        for (std::uint32_t o : {n.a, n.b, n.c, n.d, n.base}) { if (o != kNone) { ++users[o]; } }
    }
    std::vector<std::uint32_t> fusedInto(count, kNone), fusedMul(count, kNone); // mul -> add, add -> mul
    for (std::uint32_t i : order) {
        const Node& n = nodes[i];
        if (n.op != Op::Add || invariant[i] || perRow[i]) { continue; }
        for (std::uint32_t m : {n.a, n.b}) {
            if (m == kNone || nodes[m].op != Op::Mul || users[m] != 1 || invariant[m] || perRow[m] || m == graph.root) { continue; }
            if (loops.inner[m] != loops.inner[i] || (need[i] & ~need[m]) != 0 || fusedInto[m] != kNone) { continue; }
            if (n.a == n.b) { continue; }
            fusedInto[m] = i, fusedMul[i] = m;
            break;
        }
    }

    // 4. register allocation: invariant and per-row values keep their slot for the whole job; per-pixel values are
    //    freed after their last per-pixel reader - inside a loop, values from outside it live until the loop ends.
    std::vector<std::uint32_t> lastUse(count, 0), slot(count, kNone);
    for (std::uint32_t i : order) {
        if (fusedInto[i] != kNone) { continue; } // (its operands are read by the Add it joined)
        const Node& n = nodes[i];
        const std::uint32_t mul = fusedMul[i];
        const std::uint32_t extra[2] = {mul != kNone ? nodes[mul].a : kNone, mul != kNone ? nodes[mul].b : kNone};
        for (std::uint32_t o : {n.a, n.b, n.c, n.d, n.base, extra[0], extra[1]}) {
            if (o == mul && mul != kNone) { continue; }
            if (o == kNone || (n.op == Op::LoopStart && o == n.b) || n.op == Op::LoopIndex || (n.op == Op::LoopCarry && o == n.a)) { continue; } // not data
            lastUse[o] = std::max(lastUse[o], pos[i]);
            for (std::uint32_t l = loops.inner[i]; l != kNone && !encloses(l, loops.inner[o]); l = nodes[l].b) {
                lastUse[o] = std::max(lastUse[o], pos[loops.end[l]]);
            }
        }
    }
    lastUse[graph.root] = std::uint32_t(order.size()); // never freed
    std::vector<std::vector<std::uint32_t>> dies(order.size() + 1);
    for (std::uint32_t i : order) {
        if (!invariant[i] && !perRow[i] && fusedInto[i] == kNone) { dies[lastUse[i]].push_back(i); }
    }
    std::vector<std::uint32_t> freeSlots;
    auto allocate = [&]() {
        if (!freeSlots.empty()) { const std::uint32_t s = freeSlots.back(); freeSlots.pop_back(); return s; }
        return p.slots++;
    };
    for (std::uint32_t i : order) {
        if (invariant[i] || perRow[i]) { slot[i] = allocate(); }
    }
    std::uint32_t rowPixel = kNone; // the pixel's (y, w, h) for per-row swizzles of a per-pixel Pixel node
    for (std::uint32_t i = 0; i < count; ++i) {
        if (readsRowPixel[i] && rowPixel == kNone) {
            rowPixel = allocate();
            KernelProgram::Instr px;
            px.op = Op::Pixel, px.mask = 0xe, px.dst = rowPixel;
            p.perRow.push_back(px);
        }
    }
    std::vector<std::uint32_t> startAt(count, 0); // LoopStart node -> its instruction in perPixel
    std::vector<std::uint32_t> state(count, kNone); // LoopCarry node -> its state register (never reused: set by LoopCarryNext)
    for (std::uint32_t i = 0; i < count; ++i) {
        if (nodes[i].op == Op::LoopCarry) { state[i] = p.slots++; }
    }
    for (std::uint32_t at = 0; at < order.size(); ++at) {
        const std::uint32_t i = order[at];
        const Node& n = nodes[i];
        if (fusedInto[i] != kNone) { // emitted as part of its Add
            for (std::uint32_t o : dies[at]) {
                if (slot[o] != kNone && std::find(freeSlots.begin(), freeSlots.end(), slot[o]) == freeSlots.end()) { freeSlots.push_back(slot[o]); }
            }
            continue;
        }
        if (!invariant[i] && !perRow[i]) { slot[i] = allocate(); }
        KernelProgram::Instr in;
        in.op = n.op, in.mask = need[i], in.dst = slot[i];
        auto s = [&](std::uint32_t o) { return o == kNone ? kNone : slot[o]; };
        in.a = readsRowPixel[i] ? rowPixel : s(n.a), in.b = s(n.b), in.c = s(n.c), in.d = s(n.d), in.base = s(n.base);
        if (const std::uint32_t mul = fusedMul[i]; mul != kNone) { // d = mul.a * mul.b + (the Add's other operand)
            in.op = Op::Fma, in.a = s(nodes[mul].a), in.b = s(nodes[mul].b), in.c = s(n.a == mul ? n.b : n.a), in.d = kNone;
        }
        in.dx = n.dx, in.dy = n.dy, in.input = n.input, in.uniform = n.uniform, in.swz = n.swz, in.value = n.value;
        if (n.op == Op::LoopStart) {
            in.b = kNone, in.input = loops.number[i], startAt[i] = std::uint32_t(p.perPixel.size());
            p.loops = true;
        } else if (n.op == Op::LoopIndex) {
            in.a = kNone, in.input = loops.number[n.a];
        } else if (n.op == Op::LoopEnd) {
            in.input = loops.number[n.a], in.dx = nodes[n.a].dx, in.uniform = startAt[n.a] + 1; // jump target: the body's first instruction
        } else if (n.op == Op::LoopCarry) {
            in.a = s(n.b), in.b = kNone, in.c = state[i], in.input = loops.number[n.a];
        } else if (n.op == Op::LoopCarryNext) {
            in.a = state[n.a], in.b = s(n.b), in.c = kNone;
        } else if (n.op == Op::LoopCarryResult) {
            in.a = state[n.a], in.b = kNone;
        }
        (invariant[i] ? p.invariant : perRow[i] ? p.perRow : p.perPixel).push_back(in);
        for (std::uint32_t o : dies[at]) { // after allocating dst: no aliasing
            if (slot[o] != kNone && std::find(freeSlots.begin(), freeSlots.end(), slot[o]) == freeSlots.end()) { freeSlots.push_back(slot[o]); }
        }
    }
    p.root = slot[graph.root];
    // Clip: one extra register, never reused, holding 1 for lanes to drop (set by Clip instructions, read at the store).
    for (auto& in : p.perPixel) {
        if (in.op != Op::Clip) { continue; }
        if (p.kill == kNone) { p.kill = p.slots++; }
        in.c = p.kill;
    }
    return p;
}

namespace {

struct Runner {
    const std::vector<const Buffer*>& inputs;
    const std::vector<std::array<float, 4>>& uniforms;
    int W, H;
    // Raster programs: every lane has its own pixel (a tile of `columns` x kLanes/columns rows, so 2x2 quads give
    // derivatives) and the interpolated vertex values. Kernels leave these null (lanes = consecutive pixels of one row).
    std::uint32_t columns = 32;
    const int* laneX = nullptr;
    const int* laneY = nullptr;
    const float* varyings = nullptr; // per varying: 4 components x kLanes
    std::span<const StorageView> storage{}; // Load / Store / Atomic buffers (kernels and compute steps)
    std::size_t sharedAt = 0;       // workgroup memory: floats from the register file's start (0: none)
    std::uint32_t sharedWords = 0;

    static void Fetch(const Buffer& b, int x, int y, float* o) {
        x = std::clamp(x, 0, static_cast<int>(b.desc.width) - 1);
        y = std::clamp(y, 0, static_cast<int>(b.desc.height) - 1);
        const float* p = b.px.data() + (std::size_t(y) * b.desc.width + x) * 4;
        o[0] = p[0], o[1] = p[1], o[2] = p[2], o[3] = p[3];
    }

    template <typename F>
    // Force-inlined (with its lambdas): a template called from EvalAvx2 is otherwise compiled once, for the baseline
    // ISA, and the AVX2 copy ran its elementwise loops 4 wide (measured 14 Dec: 0 ymm instructions in Each).
    MACRO_FORCE_INLINE static void Each(std::uint8_t mask, float* MACRO_RESTRICT o, F&& f) {
        for (std::uint32_t k = 0; k < 4; ++k) {
            if (mask & (1u << k)) { f(o + k * kLanes, k * kLanes); }
        }
    }

    /// Runs one instruction over kLanes pixels. The body is compiled three times - baseline (SSE2 / NEON / WASM), AVX2+FMA
    /// (8-wide) and AVX-512 (16-wide) - and the copy for this CPU is picked once (core/Cpu.hpp; MACRO_SIMD=avx2 caps it).
    void Eval(const KernelProgram::Instr& n, float* regs, int x0, int y) const {
        using Fn = void (Runner::*)(const KernelProgram::Instr&, float*, int, int) const;
        static const Fn chosen = ChosenSimd() >= SimdLevel::Avx512 ? &Runner::EvalAvx512 : ChosenSimd() >= SimdLevel::Avx2 ? &Runner::EvalAvx2 : &Runner::EvalBase;
        (this->*chosen)(n, regs, x0, y);
    }
    /// Storage buffer ops, lane by lane (lanes past the row's end do nothing). Every access is an atomic_ref (relaxed):
    /// other workers touch the same words, and plain accesses would be a data race in C++.
    mutable std::uint64_t laneOff = 0; ///< lanes whose LoopWhile has ended (their stores and atomics are skipped)
    mutable std::uint64_t effectOff = 0; ///< raster lanes off the triangle or failing the (early) depth test: no stores / atomics
    void Memory(const KernelProgram::Instr& n, float* o, const float* a, const float* b, const float* d, int x0, float* regs) const {
        // (a raster block is C columns x R rows of lanes (laneX/laneY): every lane is a pixel, lanes off the image skipped
        // for effects; a compute row is x0.. x0 + kLanes)
        const int lanes = laneX ? int(kLanes) : std::min<int>(int(kLanes), W - x0);
        // (workgroup memory: this segment's 64 lanes are the group; instructions run for all lanes in order, so a
        // barrier holds by construction)
        const StorageView sv = n.input == std::uint8_t(KernelContext::kShared) && sharedWords
                                   ? StorageView{reinterpret_cast<std::uint32_t*>(regs + sharedAt), sharedWords}
                                   : n.input < storage.size() ? storage[n.input] : StorageView{};
        const auto word = [&](std::uint32_t i) { return std::atomic_ref<std::uint32_t>(sv.words[i]); };
        for (int l = 0; l < lanes; ++l) {
            if (n.op != Op::BufLoad && ((((laneOff | effectOff) >> l) & 1u) || (laneX && laneX[l] >= W))) { continue; } // ended LoopWhile lane / off the image or triangle: no effects
            const std::uint32_t idx = std::bit_cast<std::uint32_t>(a[l]);
            const auto inRange = [&](std::uint32_t k) { return idx < sv.count && sv.count - idx > k; };
            if (n.op == Op::BufLoad) {
                for (std::uint32_t k = 0; k < 4; ++k) {
                    const std::uint32_t at = n.dx == 1 ? 0 : k;
                    o[k * kLanes + l] = std::bit_cast<float>(inRange(at) ? word(idx + at).load(std::memory_order_relaxed) : 0u);
                }
            } else if (n.op == Op::BufStore) {
                for (std::uint32_t k = 0; k < std::uint32_t(n.dx); ++k) {
                    if (inRange(k)) { word(idx + k).store(std::bit_cast<std::uint32_t>(b[k * kLanes + l]), std::memory_order_relaxed); }
                }
                for (std::uint32_t k = 0; k < 4; ++k) { o[k * kLanes + l] = 0.0f; }
            } else { // BufAtomic
                std::uint32_t old = 0;
                if (inRange(0)) {
                    auto w = word(idx);
                    const std::uint32_t v = std::bit_cast<std::uint32_t>(b[l]);
                    switch (AtomicOp(n.dy)) {
                        case AtomicOp::Add: old = w.fetch_add(v, std::memory_order_relaxed); break;
                        case AtomicOp::And: old = w.fetch_and(v, std::memory_order_relaxed); break;
                        case AtomicOp::Or: old = w.fetch_or(v, std::memory_order_relaxed); break;
                        case AtomicOp::Xor: old = w.fetch_xor(v, std::memory_order_relaxed); break;
                        case AtomicOp::Exchange: old = w.exchange(v, std::memory_order_relaxed); break;
                        case AtomicOp::Min: case AtomicOp::Max: {
                            old = w.load(std::memory_order_relaxed);
                            const bool min = AtomicOp(n.dy) == AtomicOp::Min;
                            while ((min ? v < old : v > old) && !w.compare_exchange_weak(old, v, std::memory_order_relaxed)) {}
                            break;
                        }
                        case AtomicOp::CompareExchange: {
                            old = std::bit_cast<std::uint32_t>(d[l]);
                            w.compare_exchange_strong(old, v, std::memory_order_relaxed); // old = the word before either way
                            break;
                        }
                    }
                }
                for (std::uint32_t k = 0; k < 4; ++k) { o[k * kLanes + l] = std::bit_cast<float>(old); }
            }
        }
    }

    /// The per-pixel code of one segment / tile: straight through, or with loop jumps (KernelContext::Loop).
    void RunPixels(const KernelProgram& p, float* regs, int x0, int y) const {
        if (!p.loops) {
            for (const auto& in : p.perPixel) { Eval(in, regs, x0, y); }
            return;
        }
        std::array<std::uint32_t, kMaxLoops> counter{};
        std::array<std::uint64_t, kMaxLoops> done{}; // LoopWhile: lanes that stopped (bit per lane)
        std::array<std::uint32_t, kMaxLoopDepth> open{};
        std::uint32_t depth = 0;
        laneOff = 0;
        constexpr std::uint64_t kAllLanes = kLanes >= 64 ? ~0ull : (1ull << kLanes) - 1;
        const auto& code = p.perPixel;
        for (std::size_t k = 0; k < code.size(); ++k) {
            const auto& in = code[k];
            float* dst = regs + std::size_t(in.dst) * kN;
            switch (in.op) {
                case Op::LoopStart:
                    counter[in.input] = 0, std::memcpy(dst, regs + std::size_t(in.a) * kN, kN * sizeof(float));
                    done[in.input] = 0, open[depth++] = in.input;
                    break;
                case Op::LoopCarry: // the first iteration starts the state at init; every iteration reads it
                    if (counter[in.input] == 0) { std::memcpy(regs + std::size_t(in.c) * kN, regs + std::size_t(in.a) * kN, kN * sizeof(float)); }
                    std::memcpy(dst, regs + std::size_t(in.c) * kN, kN * sizeof(float));
                    break;
                case Op::LoopCarryNext: { // state = next, in the lanes still running (LoopWhile)
                    float* st = regs + std::size_t(in.a) * kN;
                    const float* next = regs + std::size_t(in.b) * kN;
                    if (laneOff == 0) { std::memcpy(st, next, kN * sizeof(float)); break; }
                    for (std::uint32_t l = 0; l < kLanes; ++l) {
                        if (laneOff & (1ull << l)) { continue; }
                        for (std::uint32_t c = 0; c < 4; ++c) { st[c * kLanes + l] = next[c * kLanes + l]; }
                    }
                    break;
                }
                case Op::LoopCarryResult: std::memcpy(dst, regs + std::size_t(in.a) * kN, kN * sizeof(float)); break;
                case Op::LoopIndex: // only the components read (usually one)
                    for (std::uint32_t c = 0; c < 4; ++c) {
                        if (in.mask & (1u << c)) { std::fill_n(dst + c * kLanes, kLanes, float(counter[in.input])); }
                    }
                    break;
                case Op::LoopEnd:
                    if (in.d != kNone) { // LoopWhile: lanes stop one by one; the loop ends when all have
                        float* acc = regs + std::size_t(in.a) * kN;
                        const float* next = regs + std::size_t(in.b) * kN;
                        const float* keep = regs + std::size_t(in.d) * kN;
                        for (std::uint32_t l = 0; l < kLanes; ++l) {
                            if (done[in.input] & (1ull << l)) { continue; }
                            for (std::uint32_t c = 0; c < 4; ++c) { acc[c * kLanes + l] = next[c * kLanes + l]; }
                            if (!(keep[l] > 0.0f)) { done[in.input] |= 1ull << l; }
                        }
                        laneOff = 0;
                        for (std::uint32_t o = 0; o < depth; ++o) { laneOff |= done[open[o]]; }
                        if (++counter[in.input] < std::uint32_t(in.dx) && done[in.input] != kAllLanes) { k = std::size_t(in.uniform) - 1; }
                        else {
                            std::memcpy(dst, acc, kN * sizeof(float));
                            --depth, laneOff = 0;
                            for (std::uint32_t o = 0; o < depth; ++o) { laneOff |= done[open[o]]; }
                        }
                        break;
                    }
                    if (++counter[in.input] < std::uint32_t(in.dx)) { // acc = next; the body again
                        std::memcpy(regs + std::size_t(in.a) * kN, regs + std::size_t(in.b) * kN, kN * sizeof(float));
                        k = std::size_t(in.uniform) - 1;
                    } else {
                        std::memcpy(dst, regs + std::size_t(in.b) * kN, kN * sizeof(float));
                        --depth, laneOff = 0;
                        for (std::uint32_t o = 0; o < depth; ++o) { laneOff |= done[open[o]]; }
                    }
                    break;
                default: Eval(in, regs, x0, y); break;
            }
        }
    }
    void EvalBase(const KernelProgram::Instr& n, float* regs, int x0, int y) const { EvalBody(n, regs, x0, y); }
    MACRO_SIMD_TARGET_AVX2 void EvalAvx2(const KernelProgram::Instr& n, float* regs, int x0, int y) const { EvalBody(n, regs, x0, y); }
    MACRO_SIMD_TARGET_AVX512 void EvalAvx512(const KernelProgram::Instr& n, float* regs, int x0, int y) const { EvalBody(n, regs, x0, y); } // (16-wide)

    MACRO_FORCE_INLINE void EvalBody(const KernelProgram::Instr& n, float* regs, int x0, int y) const {
        float* MACRO_RESTRICT o = regs + std::size_t(n.dst) * kN;
        const float* a = n.a != kNone ? regs + std::size_t(n.a) * kN : nullptr;
        const float* b = n.b != kNone ? regs + std::size_t(n.b) * kN : nullptr;
        const float* c = n.c != kNone ? regs + std::size_t(n.c) * kN : nullptr;
        const float* base = n.base != kNone ? regs + std::size_t(n.base) * kN : nullptr;
        const std::uint8_t m = n.mask;
#define MACRO_ELEMENTWISE(expr)                                                                      \
    Each(m, o, [&](float* MACRO_RESTRICT oc, std::uint32_t off) MACRO_LAMBDA_INLINE {                \
        MACRO_VECTORIZE for (std::uint32_t l = 0; l < kLanes; ++l) { const std::uint32_t i = off + l; oc[l] = (expr); } \
    })
        switch (n.op) {
            case Op::Const:
            case Op::Uniform: {
                const auto& v = n.op == Op::Const ? n.value : uniforms[n.uniform];
                for (int k = 0; k < 4; ++k) { std::fill_n(o + k * kLanes, kLanes, v[k]); }
                break;
            }
            case Op::Pixel:
                for (std::uint32_t l = 0; l < kLanes; ++l) {
                    o[l] = (base ? base[l] : float(laneX ? laneX[l] : x0 + int(l))) + 0.5f;
                    o[kLanes + l] = (base ? base[kLanes + l] : float(laneY ? laneY[l] : y)) + 0.5f;
                }
                if (m & 12) { std::fill_n(o + 2 * kLanes, kLanes, float(W)), std::fill_n(o + 3 * kLanes, kLanes, float(H)); }
                break;
            case Op::ClampCoord:
                for (std::uint32_t l = 0; l < kLanes; ++l) {
                    const int px = (a ? int(a[l]) : laneX ? laneX[l] : x0 + int(l)) + n.dx, py = (a ? int(a[kLanes + l]) : laneY ? laneY[l] : y) + n.dy;
                    o[l] = float(std::clamp(px, 0, W - 1));
                    o[kLanes + l] = float(std::clamp(py, 0, H - 1));
                }
                break;
            case Op::Sample: {
                const Buffer& src = *inputs[n.input];
                const int sw = int(src.desc.width), sh = int(src.desc.height);
                if (!base && laneX) { // raster program: each lane its own pixel
                    float t[4];
                    for (std::uint32_t l = 0; l < kLanes; ++l) {
                        Fetch(src, laneX[l] + n.dx, laneY[l] + n.dy, t);
                        o[l] = t[0], o[kLanes + l] = t[1], o[2 * kLanes + l] = t[2], o[3 * kLanes + l] = t[3];
                    }
                } else if (!base) { // a row of the source: clamp y once, x per lane
                    const float* row = src.px.data() + std::size_t(std::clamp(y + n.dy, 0, sh - 1)) * sw * 4;
                    for (std::uint32_t l = 0; l < kLanes; ++l) {
                        const float* p = row + std::size_t(std::clamp(x0 + int(l) + n.dx, 0, sw - 1)) * 4;
                        o[l] = p[0], o[kLanes + l] = p[1], o[2 * kLanes + l] = p[2], o[3 * kLanes + l] = p[3];
                    }
                } else {
                    float t[4];
                    for (std::uint32_t l = 0; l < kLanes; ++l) {
                        Fetch(src, int(base[l]) + n.dx, int(base[kLanes + l]) + n.dy, t);
                        o[l] = t[0], o[kLanes + l] = t[1], o[2 * kLanes + l] = t[2], o[3 * kLanes + l] = t[3];
                    }
                }
                break;
            }
            case Op::SampleUV: {
                const Buffer& src = *inputs[n.input];
                const int sw = int(src.desc.width), sh = int(src.desc.height);
                const float fw = float(sw), fh = float(sh);
                // Pass 1 (SIMD): texel offsets and weights. Pass 2: four gathers + two lerps per needed component.
                int o00[kLanes], o10[kLanes], o01[kLanes], o11[kLanes];
                float wx[kLanes], wy[kLanes];
                MACRO_VECTORIZE for (std::uint32_t l = 0; l < kLanes; ++l) {
                    const float fx = a[l] * fw - 0.5f, fy = a[kLanes + l] * fh - 0.5f;
                    const float flx = fm::Floor(fx), fly = fm::Floor(fy);
                    wx[l] = fx - flx, wy[l] = fy - fly;
                    const int lx = int(flx), ly = int(fly);
                    const int ix0 = lx < 0 ? 0 : lx > sw - 1 ? sw - 1 : lx, ix1 = lx + 1 < 0 ? 0 : lx + 1 > sw - 1 ? sw - 1 : lx + 1;
                    const int iy0 = ly < 0 ? 0 : ly > sh - 1 ? sh - 1 : ly, iy1 = ly + 1 < 0 ? 0 : ly + 1 > sh - 1 ? sh - 1 : ly + 1;
                    o00[l] = (iy0 * sw + ix0) * 4, o10[l] = (iy0 * sw + ix1) * 4, o01[l] = (iy1 * sw + ix0) * 4, o11[l] = (iy1 * sw + ix1) * 4;
                }
                const float* px = src.px.data();
                for (std::uint32_t k = 0; k < 4; ++k) {
                    if (!(m & (1u << k))) { continue; }
                    const float* pk = px + k;
                    float* ok = o + k * kLanes;
                    for (std::uint32_t l = 0; l < kLanes; ++l) {
                        const float t00 = pk[o00[l]], t10 = pk[o10[l]], t01 = pk[o01[l]], t11 = pk[o11[l]];
                        const float top = t00 + (t10 - t00) * wx[l], bot = t01 + (t11 - t01) * wx[l];
                        ok[l] = top + (bot - top) * wy[l];
                    }
                }
                break;
            }
            case Op::SampleNearest: {
                const Buffer& src = *inputs[n.input];
                const int sw = int(src.desc.width), sh = int(src.desc.height);
                for (std::uint32_t l = 0; l < kLanes; ++l) {
                    const int ix = std::clamp(int(fm::Floor(a[l] * float(sw))), 0, sw - 1), iy = std::clamp(int(fm::Floor(a[kLanes + l] * float(sh))), 0, sh - 1);
                    const float* p = src.px.data() + (std::size_t(iy) * sw + ix) * 4;
                    o[l] = p[0], o[kLanes + l] = p[1], o[2 * kLanes + l] = p[2], o[3 * kLanes + l] = p[3];
                }
                break;
            }
            case Op::Varying:
                for (std::uint32_t k = 0; k < 4; ++k) {
                    if (!(m & (1u << k))) { continue; }
                    if (varyings) {
                        std::copy_n(varyings + std::size_t(n.input) * kN + k * kLanes, kLanes, o + k * kLanes);
                    } else {
                        std::fill_n(o + k * kLanes, kLanes, 0.0f); // kernels have no vertices
                    }
                }
                break;
            case Op::Fwidth: // 2x2 quads: x neighbour = lane ^ 1 (same row), y neighbour = lane ^ columns (same column)
                Each(m, o, [&](float* MACRO_RESTRICT oc, std::uint32_t off) MACRO_LAMBDA_INLINE {
                    if (!laneX) {
                        std::fill_n(oc, kLanes, 0.0f);
                        return;
                    }
                    const float* MACRO_RESTRICT s = a + off;
                    const std::uint32_t C = columns;
                    for (std::uint32_t l = 0; l < kLanes; l += 2) { // |d/dx|, shared by both lanes of a pair
                        const float d = std::fabs(s[l + 1] - s[l]);
                        oc[l] = d, oc[l + 1] = d;
                    }
                    for (std::uint32_t r = 0; r < kLanes; r += 2 * C) { // + |d/dy|, shared by both rows of a pair
                        MACRO_VECTORIZE for (std::uint32_t c = 0; c < C; ++c) {
                            const float d = std::fabs(s[r + C + c] - s[r + c]);
                            oc[r + c] += d, oc[r + C + c] += d;
                        }
                    }
                });
                break;
            case Op::Atan2: MACRO_ELEMENTWISE(fm::Atan2(a[i], b[i])); break;
            case Op::Add: MACRO_ELEMENTWISE(a[i] + b[i]); break;
            case Op::Sub: MACRO_ELEMENTWISE(a[i] - b[i]); break;
            case Op::Mul: MACRO_ELEMENTWISE(a[i] * b[i]); break;
            case Op::Div: MACRO_ELEMENTWISE(a[i] / b[i]); break;
            case Op::Min: MACRO_ELEMENTWISE(a[i] < b[i] ? a[i] : b[i]); break;
            case Op::Max: MACRO_ELEMENTWISE(a[i] > b[i] ? a[i] : b[i]); break;
            case Op::Pow: MACRO_ELEMENTWISE(fm::Pow(a[i], b[i])); break;
            case Op::Neg: MACRO_ELEMENTWISE(-a[i]); break;
            case Op::Abs: MACRO_ELEMENTWISE(std::fabs(a[i])); break;
            case Op::Floor: MACRO_ELEMENTWISE(fm::Floor(a[i])); break;
            case Op::Fract: MACRO_ELEMENTWISE(a[i] - fm::Floor(a[i])); break;
            case Op::Sqrt: MACRO_ELEMENTWISE(std::sqrt(a[i])); break;
            case Op::Exp: MACRO_ELEMENTWISE(fm::Exp(a[i])); break;
            case Op::Log: MACRO_ELEMENTWISE(fm::Log(a[i])); break;
            case Op::Sin: MACRO_ELEMENTWISE(fm::Sin(a[i])); break;
            case Op::Cos: MACRO_ELEMENTWISE(fm::Cos(a[i])); break;
            case Op::Less: MACRO_ELEMENTWISE(a[i] < b[i] ? 1.0f : 0.0f); break;
#define MACRO_U(p) std::bit_cast<std::uint32_t>(p[i])
#define MACRO_F(u) std::bit_cast<float>(std::uint32_t(u))
            case Op::IAdd: MACRO_ELEMENTWISE(MACRO_F(MACRO_U(a) + MACRO_U(b))); break;
            case Op::ISub: MACRO_ELEMENTWISE(MACRO_F(MACRO_U(a) - MACRO_U(b))); break;
            case Op::IMul: MACRO_ELEMENTWISE(MACRO_F(MACRO_U(a) * MACRO_U(b))); break;
            case Op::IAnd: MACRO_ELEMENTWISE(MACRO_F(MACRO_U(a) & MACRO_U(b))); break;
            case Op::IOr: MACRO_ELEMENTWISE(MACRO_F(MACRO_U(a) | MACRO_U(b))); break;
            case Op::IXor: MACRO_ELEMENTWISE(MACRO_F(MACRO_U(a) ^ MACRO_U(b))); break;
            case Op::IShl: MACRO_ELEMENTWISE(MACRO_F(MACRO_U(a) << (MACRO_U(b) & 31u))); break;
            case Op::IShr: MACRO_ELEMENTWISE(MACRO_F(MACRO_U(a) >> (MACRO_U(b) & 31u))); break;
            case Op::IDiv: MACRO_ELEMENTWISE(MACRO_F(MACRO_U(b) ? MACRO_U(a) / MACRO_U(b) : 0u)); break;
            case Op::IMod: MACRO_ELEMENTWISE(MACRO_F(MACRO_U(b) ? MACRO_U(a) % MACRO_U(b) : 0u)); break;
            case Op::ToInt: // as IntOp: out of range -> 0x80000000 (what cvttps2dq gives)
                MACRO_ELEMENTWISE(MACRO_F((a[i] > -2147483648.0f && a[i] < 2147483648.0f) ? std::uint32_t(std::int32_t(a[i])) : 0x80000000u));
                break;
            case Op::ToFloat: MACRO_ELEMENTWISE(float(std::bit_cast<std::int32_t>(a[i]))); break;
            case Op::PackHalf2:
                for (std::uint32_t l = 0; l < kLanes; ++l) {
                    o[l] = std::bit_cast<float>(std::uint32_t(FloatToHalf(a[l])) | (std::uint32_t(FloatToHalf(a[kLanes + l])) << 16));
                    o[kLanes + l] = o[2 * kLanes + l] = o[3 * kLanes + l] = 0.0f;
                }
                break;
            case Op::UnpackHalf2:
                for (std::uint32_t l = 0; l < kLanes; ++l) {
                    const std::uint32_t w = std::bit_cast<std::uint32_t>(a[l]);
                    o[l] = HalfToFloat(std::uint16_t(w & 0xffffu)), o[kLanes + l] = HalfToFloat(std::uint16_t(w >> 16));
                    o[2 * kLanes + l] = o[3 * kLanes + l] = 0.0f;
                }
                break;
#undef MACRO_U
#undef MACRO_F
            case Op::Select: MACRO_ELEMENTWISE(a[i] > 0.0f ? b[i] : c[i]); break;
            case Op::Clip: {
                float* MACRO_RESTRICT kill = regs + std::size_t(n.c) * kN; // lanes of x: test.x < 0 -> dropped
                for (std::uint32_t l = 0; l < kLanes; ++l) { kill[l] = (a[l] < 0.0f || kill[l] != 0.0f) ? 1.0f : 0.0f; }
                MACRO_ELEMENTWISE(b[i]);
                break;
            }
            case Op::Mix: MACRO_ELEMENTWISE(a[i] + (b[i] - a[i]) * c[i]); break;
            case Op::Fma: MACRO_ELEMENTWISE(a[i] * b[i] + c[i]); break;
            case Op::Dot3:
            case Op::Dot4: {
                float* MACRO_RESTRICT d0 = o + std::countr_zero(static_cast<unsigned>(m)) * kLanes; // first needed component
                MACRO_VECTORIZE for (std::uint32_t l = 0; l < kLanes; ++l) {
                    float d = a[l] * b[l] + a[kLanes + l] * b[kLanes + l] + a[2 * kLanes + l] * b[2 * kLanes + l];
                    if (n.op == Op::Dot4) { d += a[3 * kLanes + l] * b[3 * kLanes + l]; }
                    d0[l] = d;
                }
                for (std::uint32_t k = 0; k < 4; ++k) {
                    if ((m & (1u << k)) && o + k * kLanes != d0) { std::copy_n(d0, kLanes, o + k * kLanes); }
                }
                break;
            }
            case Op::Swizzle:
                for (std::uint32_t k = 0; k < 4; ++k) {
                    if (m & (1u << k)) { std::copy_n(a + n.swz[k] * kLanes, kLanes, o + k * kLanes); }
                }
                break;
            case Op::Combine: {
                const float* src[4] = {a, b, c, n.d != kNone ? regs + std::size_t(n.d) * kN : nullptr};
                for (std::uint32_t k = 0; k < 4; ++k) {
                    if (m & (1u << k)) { std::copy_n(src[k], kLanes, o + k * kLanes); }
                }
                break;
            }
            case Op::Instance: case Op::Corner: case Op::Attribute: case Op::Count: break; // vertex programs only (EvaluateVertex)
            case Op::LoopStart: case Op::LoopIndex: case Op::LoopEnd: case Op::LoopCarry: case Op::LoopCarryNext: case Op::LoopCarryResult: break; // RunPixels
            case Op::Then: MACRO_ELEMENTWISE(a[i]); break;
            case Op::Interlock: for (std::uint32_t k = 0; k < 4; ++k) { if (m & (1u << k)) { std::fill_n(o + k * kLanes, kLanes, 0.0f); } } break;
            case Op::SubgroupAdd: // (the software backend reports no subgroups; the lane block stands in for one)
                for (std::uint32_t k = 0; k < 4; ++k) {
                    if (!(m & (1u << k))) { continue; }
                    if (n.dx == 1) {
                        std::uint32_t sum = 0;
                        for (std::uint32_t l = 0; l < kLanes; ++l) { sum += std::bit_cast<std::uint32_t>(a[k * kLanes + l]); if (n.dy == 1) { o[k * kLanes + l] = std::bit_cast<float>(sum); } }
                        if (n.dy != 1) { for (std::uint32_t l = 0; l < kLanes; ++l) { o[k * kLanes + l] = std::bit_cast<float>(sum); } }
                    } else {
                        float sum = 0;
                        for (std::uint32_t l = 0; l < kLanes; ++l) { sum += a[k * kLanes + l]; if (n.dy == 1) { o[k * kLanes + l] = sum; } }
                        if (n.dy != 1) { std::fill_n(o + k * kLanes, kLanes, sum); }
                    }
                }
                break;
            case Op::BufLoad: case Op::BufStore: case Op::BufAtomic: Memory(n, o, a, b, regs + (n.d != kNone ? std::size_t(n.d) * kN : 0), x0, regs); break;
            case Op::MatMulTile: { // the group = these 64 lanes: lane l holds C[l / 4][4 (l % 4) .. + 3]
                const auto* sh = reinterpret_cast<const std::uint32_t*>(regs + sharedAt);
                const std::uint32_t A = std::bit_cast<std::uint32_t>(n.value[0]), B = std::bit_cast<std::uint32_t>(n.value[1]), K = std::uint32_t(n.dx);
                const auto at = [&](std::uint32_t w) { return sharedWords && w < sharedWords ? std::bit_cast<float>(sh[w]) : 0.0f; };
                for (std::uint32_t l = 0; l < kLanes; ++l) {
                    const std::uint32_t r = (l >> 2) & 15u, c0 = 4 * (l & 3u);
                    float sum[4] = {a ? a[l] : 0.0f, a ? a[kLanes + l] : 0.0f, a ? a[2 * kLanes + l] : 0.0f, a ? a[3 * kLanes + l] : 0.0f};
                    for (std::uint32_t kk = 0; kk < K; ++kk) {
                        const float x = at(A + r * K + kk);
                        for (std::uint32_t q = 0; q < 4; ++q) { sum[q] += x * at(B + kk * 16 + c0 + q); }
                    }
                    for (std::uint32_t q = 0; q < 4; ++q) { o[q * kLanes + l] = sum[q]; }
                }
                break;
            }
            case Op::MatMulAcc: { // the group = these 64 lanes: one product for all of them, in this segment's shared words
                if (!sharedWords) { break; }
                auto* sh = reinterpret_cast<std::uint32_t*>(regs + sharedAt);
                const std::uint32_t A = std::bit_cast<std::uint32_t>(n.value[0]), B = std::bit_cast<std::uint32_t>(n.value[1]), C = std::bit_cast<std::uint32_t>(n.value[2]);
                const std::uint32_t K = std::uint32_t(n.dx);
                const auto at = [&](std::uint32_t w) { return w < sharedWords ? std::bit_cast<float>(sh[w]) : 0.0f; };
                for (std::uint32_t r = 0; r < 16; ++r) {
                    for (std::uint32_t c = 0; c < 16; ++c) {
                        float sum = at(C + r * 16 + c);
                        for (std::uint32_t kk = 0; kk < K; ++kk) { sum += at(A + r * K + kk) * at(B + kk * 16 + c); }
                        if (C + r * 16 + c < sharedWords) { sh[C + r * 16 + c] = std::bit_cast<std::uint32_t>(sum); }
                    }
                }
                break;
            }
        }
#undef MACRO_ELEMENTWISE
    }
};

template <Format F>
void StoreRow(const float* MACRO_RESTRICT r, float* MACRO_RESTRICT dst, int lanes) {
    for (int l = 0; l < lanes; ++l) {
        for (int c = 0; c < 4; ++c) { dst[l * 4 + c] = RoundTo<F>(r[c * kLanes + l]); }
    }
}

} // namespace

void RunKernel(const KernelProgram& p, const std::vector<const Buffer*>& inputs, Buffer& out,
               const std::vector<std::array<float, 4>>& uniforms, IJobSystem& jobs, std::vector<std::vector<float>>& scratch,
               std::span<const StorageView> storage, bool compute) {
    Runner run{inputs, uniforms, int(out.desc.width), int(out.desc.height)};
    run.storage = storage;
    run.sharedAt = std::size_t(std::max(p.slots, 1u)) * kN, run.sharedWords = compute ? p.sharedWords : 0u;
    const Format format = out.desc.format;
    jobs.ParallelFor(out.desc.height, 8, [&, shared = run](std::uint32_t y0, std::uint32_t y1, std::uint32_t worker) {
        Runner run = shared; // each worker its own: RunPixels keeps per-call loop state (laneOff) in it
        std::vector<float>& regs = scratch[worker % scratch.size()];
        regs.resize(std::size_t(std::max(p.slots, 1u)) * kN + run.sharedWords);
        for (const auto& in : p.invariant) { run.Eval(in, regs.data(), 0, 0); }
        const float* root = regs.data() + std::size_t(p.root) * kN;
        for (std::uint32_t y = y0; y < y1; ++y) {
            for (const auto& in : p.perRow) { run.Eval(in, regs.data(), 0, int(y)); }
            for (int x0 = 0; x0 < run.W; x0 += int(kLanes)) {
                if (run.sharedWords) { std::fill(regs.begin() + std::ptrdiff_t(run.sharedAt), regs.end(), 0.0f); } // (a new group)
                run.RunPixels(p, regs.data(), x0, int(y));
                if (compute) { continue; } // effects only: no image
                float* dst = out.px.data() + (std::size_t(y) * run.W + x0) * 4;
                const int lanes = std::min<int>(int(kLanes), run.W - x0);
                switch (format) {
                    case Format::RGBA8: case Format::SRGBA8: StoreRow<Format::RGBA8>(root, dst, lanes); break; // (never an output)
                    case Format::RGBA16F: StoreRow<Format::RGBA16F>(root, dst, lanes); break;
                    case Format::RGBA32F: StoreRow<Format::RGBA32F>(root, dst, lanes); break;
                }
            }
        }
    });
}

// ---------------------------------------------------------------------------------------------- raster programs

namespace {

constexpr int kProgramBand = 16; // rows per job (even: row pairs never straddle two bands)

struct ProgramTri {
    int y0 = 0, y1 = 0;
    float width = 0; // of the bounding box, picks the lane tile shape
    float ex[3]{}, ey[3]{}, slope[3]{}, elo[3]{}, ehi[3]{};
    std::size_t coef = 0; // into the shared coefficient array: a0[attrs], adx[attrs], ady[attrs] (value = a0 + adx * x + ady * y)
};

inline int CeilHalfP(float v) { return static_cast<int>(std::ceil(v - 0.5f)); }

bool SetupTri(const float* v0, const float* v1, const float* v2, int attrs, ProgramTri& t, float* a0, float* adx, float* ady) {
    const float e1x = v1[0] - v0[0], e1y = v1[1] - v0[1], e2x = v2[0] - v0[0], e2y = v2[1] - v0[1];
    const float det = e1x * e2y - e2x * e1y;
    if (std::fabs(det) < 1e-12f) { return false; }
    const float inv = 1.0f / det;
    for (int k = 0; k < attrs; ++k) {
        const float d1 = v1[2 + k] - v0[2 + k], d2 = v2[2 + k] - v0[2 + k];
        adx[k] = (d1 * e2y - d2 * e1y) * inv;
        ady[k] = (d2 * e1x - d1 * e2x) * inv;
        a0[k] = v0[2 + k] - adx[k] * v0[0] - ady[k] * v0[1];
    }
    const float* v[3] = {v0, v1, v2};
    for (int i = 0; i < 3; ++i) {
        const float* a = v[i];
        const float* b = v[(i + 1) % 3];
        const bool flat = a[1] == b[1];
        t.ex[i] = a[0], t.ey[i] = a[1];
        t.slope[i] = flat ? 0.0f : (b[0] - a[0]) / (b[1] - a[1]);
        t.elo[i] = flat ? 1.0f : std::min(a[1], b[1]);
        t.ehi[i] = flat ? 0.0f : std::max(a[1], b[1]);
    }
    t.width = std::max({v0[0], v1[0], v2[0]}) - std::min({v0[0], v1[0], v2[0]});
    t.y0 = CeilHalfP(std::min({v0[1], v1[1], v2[1]}));
    t.y1 = CeilHalfP(std::max({v0[1], v1[1], v2[1]}));
    return true;
}

/// Covered pixels [xa, xb) of row y: centres inside, top-left rule (as Rasterise).
bool TriRow(const ProgramTri& t, int y, int W, int& xa, int& xb) {
    if (y < t.y0 || y >= t.y1) { return false; }
    const float yc = float(y) + 0.5f;
    float xs[3];
    int n = 0;
    for (int i = 0; i < 3; ++i) {
        if (yc >= t.elo[i] && yc < t.ehi[i]) { xs[n++] = t.ex[i] + (yc - t.ey[i]) * t.slope[i]; }
    }
    if (n < 2) { return false; }
    xa = std::max(CeilHalfP(std::min(xs[0], xs[1])), 0);
    xb = std::min(CeilHalfP(std::max(xs[0], xs[1])), W);
    return xa < xb;
}

template <Format F>
void BlendStore(const float* c, Blend blend, float* d) {
    for (int k = 0; k < 4; ++k) {
        float v;
        if (blend == Blend::Opaque) { v = c[k]; }
        else if (blend == Blend::Additive) { v = d[k] + c[k] * c[3]; }
        else if (blend == Blend::Multiply) { v = k < 3 ? c[k] * d[k] + d[k] * (1.0f - c[3]) : c[3] * c[3] + d[3] * (1.0f - c[3]); } // (premultiplied source rgb)
        else { v = c[k] * c[3] + d[k] * (1.0f - c[3]); }
        d[k] = RoundTo<F>(v);
    }
}

} // namespace

void RasteriseProgram(const FrameNode& node, const KernelProgram& p, const std::vector<const Buffer*>& textures, const Buffer* base,
                      Buffer& out, const std::vector<std::array<float, 4>>& uniforms, IJobSystem& jobs, std::vector<std::vector<float>>& scratch) {
    const int Wc = int(out.desc.width), Hc = int(out.desc.height);
    const std::array<int, 4> clip = node.Scissored() ? std::array<int, 4>{std::max(node.scissor[0], 0), std::max(node.scissor[1], 0), std::min(node.scissor[2], Wc), std::min(node.scissor[3], Hc)}
                                                     : std::array<int, 4>{0, 0, Wc, Hc};
    if (&out != base) {
        if (out.desc.width != node.desc.width || out.desc.height != node.desc.height || out.px.size() != std::size_t(node.desc.width) * node.desc.height * 4) {
            Fill(out, node.desc);
        }
    }
    out.desc = node.desc;
    const int W = int(out.desc.width), H = int(out.desc.height);
    const int V = int(node.varyings), attrs = 4 * V, stride = 2 + attrs;
    // Instanced: run the vertex program on the CPU for the 6 corners of every quad (what the GPU vertex stages do).
    std::vector<float> expanded;
    if (node.instanced && node.instanceFloats > 0) {
        static constexpr float kCorners[6][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, -1}, {1, 1}, {-1, 1}};
        const std::size_t count = node.vertexData.size() / node.instanceFloats;
        expanded.resize(count * 6 * std::size_t(stride));
        const std::size_t nOut = node.vertexProgram.outputs.size();
        std::vector<std::array<float, 4>> all(nOut * 6);
        VertexScratch vs;
        float* w = expanded.data();
        for (std::size_t q = 0; q < count; ++q) {
            const float* record = node.vertexData.data() + q * node.instanceFloats;
            EvaluateVertices(node.vertexProgram, record, kCorners, 6, all.data(), vs);
            for (std::size_t ci = 0; ci < 6; ++ci) {
                const std::array<float, 4>* outs = all.data() + ci * nOut;
                *w++ = nOut == 0 ? 0.0f : outs[0][0];
                *w++ = nOut == 0 ? 0.0f : outs[0][1];
                for (int i = 0; i < V; ++i) {
                    const std::size_t o = std::size_t(i) + 1;
                    for (int k = 0; k < 4; ++k) { *w++ = o < nOut ? outs[o][static_cast<std::size_t>(k)] : 0.0f; }
                }
            }
        }
    }
    const auto& vd = node.instanced ? expanded : node.vertexData;
    std::vector<ProgramTri> tris;
    std::vector<float> coefs;
    const std::size_t triCount = vd.size() / std::size_t(3 * stride), A = std::size_t(attrs);
    tris.reserve(triCount);
    coefs.resize(triCount * 3 * A);
    for (std::size_t t = 0; t + std::size_t(3 * stride) <= vd.size(); t += std::size_t(3 * stride)) {
        ProgramTri tri;
        tri.coef = tris.size() * 3 * A;
        float* c = coefs.data() + tri.coef;
        if (!SetupTri(&vd[t], &vd[t + stride], &vd[t + 2 * stride], attrs, tri, c, c + A, c + 2 * A)) { continue; }
        tri.y0 = std::max(tri.y0, 0), tri.y1 = std::min(tri.y1, H);
        if (tri.y0 < tri.y1) { tris.push_back(tri); }
    }
    const int bands = (H + kProgramBand - 1) / kProgramBand;
    std::vector<std::vector<std::uint32_t>> bins(static_cast<std::size_t>(bands));
    for (std::uint32_t i = 0; i < tris.size(); ++i) {
        for (int b = tris[i].y0 / kProgramBand; b <= (tris[i].y1 - 1) / kProgramBand; ++b) { bins[static_cast<std::size_t>(b)].push_back(i); }
    }
    float clear[4];
    for (int k = 0; k < 4; ++k) { clear[k] = RoundTo(out.desc.format, node.clear[k]); }
    const Format format = out.desc.format;
    const Blend blend = node.blend;
    jobs.ParallelFor(static_cast<std::uint32_t>(bands), 1, [&](std::uint32_t b0, std::uint32_t b1, std::uint32_t worker) {
        std::vector<float>& regs = scratch[worker % scratch.size()];
        const std::size_t regFloats = std::size_t(std::max(p.slots, 1u)) * kN;
        regs.resize(regFloats + std::size_t(std::max(V, 1)) * kN);
        float* vary = regs.data() + regFloats;
        int lx[kLanes], ly[kLanes];
        Runner run{textures, uniforms, W, H};
        run.laneX = lx, run.laneY = ly, run.varyings = vary;
        for (const auto& in : p.invariant) { run.Eval(in, regs.data(), 0, 0); }
        const float* root = regs.data() + std::size_t(p.root) * kN;
        float* kill = p.kill != kNone ? regs.data() + std::size_t(p.kill) * kN : nullptr; // Clip: x lanes = 1 -> dropped
        for (std::uint32_t band = b0; band < b1; ++band) {
            const int ylo = int(band) * kProgramBand, yhi = std::min(H, ylo + kProgramBand);
            for (int y = ylo; y < yhi; ++y) { // start: the base image or the clear colour
                float* row = out.px.data() + std::size_t(y) * W * 4;
                if (base && base != &out) {
                    std::copy_n(base->px.data() + std::size_t(y) * W * 4, std::size_t(W) * 4, row);
                } else if (!base) {
                    for (int x = 0; x < W; ++x) { std::copy_n(clear, 4, row + x * 4); }
                }
            }
            for (std::uint32_t idx : bins[band]) {
                const ProgramTri& t = tris[idx];
                const float* ta0 = coefs.data() + t.coef;
                const float* tadx = ta0 + attrs;
                const float* tady = tadx + attrs;
                // Lane tile: C columns x R rows (C * R = kLanes). Narrow triangles (glyphs, small shapes) get tall, narrow
                // tiles so fewer lanes run on uncovered pixels.
                const int C = t.width <= 8.0f ? 8 : t.width <= 16.0f ? 16 : 32, R = int(kLanes) / C;
                run.columns = std::uint32_t(C);
                for (int y = std::max(t.y0, ylo) & ~1; y < std::min(t.y1, yhi); y += R) {
                    int xa[kLanes / 8], xb[kLanes / 8];
                    bool any[kLanes / 8];
                    int from = W, to = 0;
                    for (int r = 0; r < R; ++r) {
                        const int yr = y + r;
                        any[r] = yr >= ylo && yr < yhi && yr >= clip[1] && yr < clip[3] && TriRow(t, yr, W, xa[r], xb[r]);
                        if (any[r]) { // scissor
                            xa[r] = std::max(xa[r], clip[0]), xb[r] = std::min(xb[r], clip[2]);
                            any[r] = xa[r] < xb[r];
                        }
                        if (any[r]) { from = std::min(from, xa[r]), to = std::max(to, xb[r]); }
                    }
                    from &= ~1;
                    for (int xs = from; xs < to; xs += C) { // one program run per tile
                        float xc[kLanes], yc[kLanes];
                        for (std::uint32_t l = 0; l < kLanes; ++l) {
                            lx[l] = xs + int(l % std::uint32_t(C)), ly[l] = y + int(l / std::uint32_t(C));
                            xc[l] = float(lx[l]) + 0.5f, yc[l] = float(ly[l]) + 0.5f;
                        }
                        for (int k = 0; k < attrs; ++k) { // plane equations, one attribute component at a time (SIMD over lanes)
                            float* MACRO_RESTRICT dst = vary + std::size_t(k / 4) * kN + std::size_t(k % 4) * kLanes;
                            const float c0 = ta0[k], cx = tadx[k], cy = tady[k];
                            MACRO_VECTORIZE for (std::uint32_t l = 0; l < kLanes; ++l) { dst[l] = c0 + cx * xc[l] + cy * yc[l]; }
                        }
                        for (const auto& in : p.perRow) { run.Eval(in, regs.data(), xs, y); } // lanes span rows here
                        if (kill) { std::fill_n(kill, kLanes, 0.0f); }
                        run.RunPixels(p, regs.data(), xs, y);
                        for (int r = 0; r < R; ++r) {
                            if (!any[r]) { continue; }
                            float* row = out.px.data() + std::size_t(y + r) * W * 4;
                            for (int c = std::max(0, xa[r] - xs); c < std::min(C, xb[r] - xs); ++c) {
                                const std::uint32_t l = std::uint32_t(r * C + c);
                                if (kill && kill[l] != 0.0f) { continue; }
                                const float col[4] = {root[l], root[kLanes + l], root[2 * kLanes + l], root[3 * kLanes + l]};
                                float* d = row + std::size_t(xs + c) * 4;
                                switch (format) {
                                    case Format::RGBA8: BlendStore<Format::RGBA8>(col, blend, d); break;
                                    case Format::RGBA16F: BlendStore<Format::RGBA16F>(col, blend, d); break;
                                    case Format::RGBA32F: BlendStore<Format::RGBA32F>(col, blend, d); break;
                                }
                            }
                        }
                    }
                }
            }
        }
    });
}

// ---------------------------------------------------------------------------------------------- mesh passes (3D)

namespace {

/// Clips a polygon (clip-space vertices of `stride` floats: x y z w, then varyings) against one plane
/// dot(plane, xyzw) >= 0 (Sutherland & Hodgman 1974). Varyings are clipped linearly in clip space, which keeps them
/// perspective-correct.
void ClipPolygon(const std::vector<float>& in, std::vector<float>& out, int stride, const float plane[4]) {
    out.clear();
    const std::size_t n = in.size() / std::size_t(stride);
    if (n == 0) { return; }
    auto dist = [&](std::size_t i) {
        const float* v = &in[i * std::size_t(stride)];
        return plane[0] * v[0] + plane[1] * v[1] + plane[2] * v[2] + plane[3] * v[3];
    };
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t j = (i + 1) % n;
        const float di = dist(i), dj = dist(j);
        const float* a = &in[i * std::size_t(stride)];
        const float* b = &in[j * std::size_t(stride)];
        if (di >= 0) { out.insert(out.end(), a, a + stride); }
        if ((di >= 0) != (dj >= 0)) {
            const float t = di / (di - dj);
            for (int k = 0; k < stride; ++k) { out.push_back(a[k] + (b[k] - a[k]) * t); }
        }
    }
}

} // namespace

void RasteriseMeshes(const FrameNode& node, const KernelProgram& p, const std::vector<const Buffer*>& textures, const Buffer* base,
                     Buffer& out, const std::vector<std::array<float, 4>>& uniforms, IJobSystem& jobs, std::vector<std::vector<float>>& scratch,
                     std::vector<float>& depth, std::span<const StorageView> storage) {
    if (&out != base) {
        if (out.desc.width != node.desc.width || out.desc.height != node.desc.height || out.px.size() != std::size_t(node.desc.width) * node.desc.height * 4) {
            Fill(out, node.desc);
        }
    }
    out.desc = node.desc;
    const int W = int(out.desc.width), H = int(out.desc.height);
    const std::size_t pixels = std::size_t(W) * std::size_t(H);
    if (depth.size() != pixels) { depth.assign(pixels, 1.0f); }
    else if (node.clearDepth) { std::fill(depth.begin(), depth.end(), 1.0f); }
    const std::array<int, 4> clip = node.Scissored() ? std::array<int, 4>{std::max(node.scissor[0], 0), std::max(node.scissor[1], 0), std::min(node.scissor[2], W), std::min(node.scissor[3], H)}
                                                     : std::array<int, 4>{0, 0, W, H};
    // 1. Vertex stage: per draw, the program for every vertex (what depends only on the draw runs once).
    const int V = int(node.varyings), clipStride = 4 + 4 * V;
    // Screen vertices: x, y, then attributes [depth, 1/w, varyings / w ...] (linear in screen space).
    const int attrs = 2 + 4 * V, stride = 2 + attrs;
    std::vector<float> screen;
    const std::size_t nOut = node.vertexProgram.outputs.size();
    std::vector<std::array<float, 4>> outs;
    VertexScratch vs;
    for (const StorageView& b : storage) { vs.buffers.emplace_back(b.words, b.count); }
    std::vector<float> poly, tmp, fan;
    static constexpr float kNear[4] = {0, 0, 1, 0}, kFar[4] = {0, 0, -1, 1}; // z >= 0, z <= w
    { // (one allocation for the screen vertices: each listed vertex once per copy, the usual case)
        std::size_t listed = 0;
        for (const MeshDraw& d : node.draws) { listed += std::size_t(d.vertexCount) * std::max<std::uint32_t>(d.instances, 1); }
        screen.reserve(std::min<std::size_t>(listed, std::size_t(1) << 22) * std::size_t(stride));
    }
    for (std::size_t di = 0; di < node.draws.size(); ++di) {
        const MeshDraw& d = node.draws[di];
        if (d.vertexCount == 0) { continue; }
        const float* record = node.instanceFloats ? node.vertexData.data() + di * node.instanceFloats : nullptr;
        // Indexed: every vertex once, then the triangles pick theirs; otherwise the range as listed.
        const bool indexed = !d.indices.empty();
        const std::uint32_t evaluated = indexed ? std::uint32_t(d.vertices.size() / node.vertexFloats) : d.vertexCount;
        outs.resize(std::size_t(evaluated) * nOut);
        std::uint32_t copies = d.instances;
        if (node.countBuffer >= 0 && std::size_t(node.countBuffer) < storage.size()) { // GPU-driven count: skip the culled copies outright
            const StorageView& b = storage[std::size_t(node.countBuffer)];
            copies = std::min(copies, d.countWord < b.count ? b.words[d.countWord] : 0u);
        }
        for (std::uint32_t copy = 0; copy < copies; ++copy) { // MeshDraw::instances: InstanceIndex() = copy
        vs.instanceId = float(copy);
        EvaluateVertices(node.vertexProgram, record, nullptr, int(evaluated), outs.data(), vs,
                         d.vertices.data() + (indexed ? 0 : std::size_t(d.firstVertex) * node.vertexFloats), node.vertexFloats);
        if (node.topology != Topology::Triangles) { // lines / points: 1-pixel-wide quads in screen space, never culled
            const std::uint32_t per = node.topology == Topology::Lines ? 2u : 1u;
            std::vector<float> ends(std::size_t(2 * clipStride)), scr(std::size_t(2 * stride));
            for (std::uint32_t t = 0; t + per <= d.vertexCount; t += per) {
                bool valid = true;
                for (std::uint32_t c = 0; c < per; ++c) {
                    const std::uint32_t v = indexed ? d.indices[d.firstVertex + t + c] : t + c;
                    if (v >= evaluated) { valid = false; break; }
                    const std::array<float, 4>* o = outs.data() + std::size_t(v) * nOut;
                    float* e = &ends[std::size_t(c) * std::size_t(clipStride)];
                    for (int k = 0; k < 4; ++k) { e[k] = nOut ? o[0][std::size_t(k)] : 0.0f; }
                    for (int i = 0; i < V; ++i) {
                        for (int k = 0; k < 4; ++k) { e[4 + 4 * i + k] = std::size_t(i) + 1 < nOut ? o[i + 1][std::size_t(k)] : 0.0f; }
                    }
                }
                if (!valid) { continue; }
                // Clip to the near (z >= 0) and far (z <= w) planes: points outside are dropped, lines are cut.
                bool keep = true;
                for (int plane = 0; plane < 2 && keep; ++plane) {
                    auto dist = [&](const float* v) { return plane == 0 ? v[2] : v[3] - v[2]; };
                    const float d0 = dist(&ends[0]), d1 = per == 2 ? dist(&ends[std::size_t(clipStride)]) : d0;
                    if (d0 < 0 && d1 < 0) { keep = false; break; }
                    if (per == 2 && (d0 < 0) != (d1 < 0)) {
                        float* out = d0 < 0 ? &ends[0] : &ends[std::size_t(clipStride)];
                        const float* a = &ends[0];
                        const float* b = &ends[std::size_t(clipStride)];
                        const float f = d0 / (d0 - d1);
                        for (int k = 0; k < clipStride; ++k) { out[k] = a[k] + (b[k] - a[k]) * f; }
                    }
                }
                if (!keep) { continue; }
                for (std::uint32_t c = 0; c < per; ++c) { // project (as the triangles below)
                    const float* v = &ends[std::size_t(c) * std::size_t(clipStride)];
                    float* o = &scr[std::size_t(c) * std::size_t(stride)];
                    const float invW = 1.0f / std::max(v[3], 1e-20f);
                    o[0] = (v[0] * invW * 0.5f + 0.5f) * float(W), o[1] = (v[1] * invW * 0.5f + 0.5f) * float(H), o[2] = v[2] * invW, o[3] = invW;
                    for (int k = 0; k < 4 * V; ++k) { o[4 + k] = v[4 + k] * invW; }
                }
                const float* s0 = &scr[0];
                const float* s1 = per == 2 ? &scr[std::size_t(stride)] : s0;
                float nx = 0.5f, ny = 0.0f, tx = 0.0f, ty = 0.5f; // points: a pixel-sized square
                if (per == 2) {
                    const float dx = s1[0] - s0[0], dy = s1[1] - s0[1], len = std::sqrt(dx * dx + dy * dy);
                    if (len < 1e-6f) { continue; }
                    nx = -dy / len * 0.5f, ny = dx / len * 0.5f, tx = 0.0f, ty = 0.0f;
                }
                auto corner = [&](const float* src, float ox, float oy) {
                    screen.insert(screen.end(), src, src + stride);
                    screen[screen.size() - std::size_t(stride)] += ox, screen[screen.size() - std::size_t(stride) + 1] += oy;
                };
                // a = s0 - n - t, b = s1 - n + t, c = s1 + n + t, d = s0 + n - t: triangles a b c, a c d
                const float ax = -nx - tx, ay = -ny - ty, bx = -nx + tx, by = -ny + ty, cx = nx + tx, cy = ny + ty, dx = nx - tx, dy = ny - ty;
                corner(s0, ax, ay), corner(s1, bx, by), corner(s1, cx, cy);
                corner(s0, ax, ay), corner(s1, cx, cy), corner(s0, dx, dy);
            }
            continue;
        }
        for (std::uint32_t t = 0; t + 2 < d.vertexCount; t += 3) {
            poly.clear();
            bool valid = true;
            for (std::uint32_t c = 0; c < 3; ++c) {
                const std::uint32_t v = indexed ? d.indices[d.firstVertex + t + c] : t + c;
                if (v >= evaluated) { valid = false; break; }
                const std::array<float, 4>* o = outs.data() + std::size_t(v) * nOut;
                for (int k = 0; k < 4; ++k) { poly.push_back(nOut ? o[0][std::size_t(k)] : 0.0f); }
                for (int i = 0; i < V; ++i) {
                    for (int k = 0; k < 4; ++k) { poly.push_back(std::size_t(i) + 1 < nOut ? o[i + 1][std::size_t(k)] : 0.0f); }
                }
            }
            if (!valid) { continue; } // an index past the vertices: skipped (as GPUs with robust access draw nothing useful)
            // Clip only when needed (most triangles are fully inside the near and far planes).
            bool inside = true;
            for (int c = 0; c < 3; ++c) {
                const float z = poly[std::size_t(c * clipStride + 2)], w = poly[std::size_t(c * clipStride + 3)];
                inside &= z >= 0.0f && z <= w && w > 0.0f;
            }
            if (!inside) {
                ClipPolygon(poly, tmp, clipStride, kNear);
                ClipPolygon(tmp, poly, clipStride, kFar);
            }
            const std::size_t count = poly.size() / std::size_t(clipStride);
            if (count < 3) { continue; }
            // Project: perspective divide, viewport (x, y in target pixels with 0,0 at the bottom-left, as Raster).
            const std::size_t first = screen.size();
            for (std::size_t c = 0; c < count; ++c) {
                const float* v = &poly[c * std::size_t(clipStride)];
                const float invW = 1.0f / std::max(v[3], 1e-20f);
                screen.push_back((v[0] * invW * 0.5f + 0.5f) * float(W));
                screen.push_back((v[1] * invW * 0.5f + 0.5f) * float(H));
                screen.push_back(v[2] * invW);
                screen.push_back(invW);
                for (int k = 0; k < 4 * V; ++k) { screen.push_back(v[4 + k] * invW); }
            }
            // Fan into triangles and cull by winding (counter-clockwise = front, y up). An unclipped triangle (nearly
            // all of them) is already in place: it only goes if culled (no copy, no allocation per triangle).
            auto culled = [&](const float* q0, const float* q1, const float* q2) {
                const float area = (q1[0] - q0[0]) * (q2[1] - q0[1]) - (q2[0] - q0[0]) * (q1[1] - q0[1]);
                return (node.cull == Cull::Back && area <= 0) || (node.cull == Cull::Front && area >= 0) || area == 0;
            };
            if (count == 3) {
                if (culled(&screen[first], &screen[first + std::size_t(stride)], &screen[first + 2 * std::size_t(stride)])) { screen.resize(first); }
                continue;
            }
            fan.clear();
            const float* p0 = &screen[first];
            for (std::size_t c = 1; c + 1 < count; ++c) {
                const float* p1 = &screen[first + c * std::size_t(stride)];
                const float* p2 = &screen[first + (c + 1) * std::size_t(stride)];
                if (culled(p0, p1, p2)) { continue; }
                fan.insert(fan.end(), p0, p0 + stride);
                fan.insert(fan.end(), p1, p1 + stride);
                fan.insert(fan.end(), p2, p2 + stride);
            }
            screen.resize(first);
            screen.insert(screen.end(), fan.begin(), fan.end());
        }
        }
    }
    // 2. Triangle setup and binning, as RasteriseProgram (attributes: depth, 1/w, varyings / w).
    std::vector<ProgramTri> tris;
    std::vector<float> coefs;
    const std::size_t triCount = screen.size() / std::size_t(3 * stride), A = std::size_t(attrs);
    coefs.resize(triCount * 3 * A);
    for (std::size_t t = 0; t + std::size_t(3 * stride) <= screen.size(); t += std::size_t(3 * stride)) {
        ProgramTri tri;
        tri.coef = tris.size() * 3 * A;
        float* c = coefs.data() + tri.coef;
        if (!SetupTri(&screen[t], &screen[t + std::size_t(stride)], &screen[t + 2 * std::size_t(stride)], attrs, tri, c, c + A, c + 2 * A)) { continue; }
        tri.y0 = std::max(tri.y0, 0), tri.y1 = std::min(tri.y1, H);
        if (tri.y0 < tri.y1) { tris.push_back(tri); }
    }
    const int bands = (H + kProgramBand - 1) / kProgramBand;
    std::vector<std::vector<std::uint32_t>> bins(static_cast<std::size_t>(bands));
    for (std::uint32_t i = 0; i < tris.size(); ++i) {
        for (int b = tris[i].y0 / kProgramBand; b <= (tris[i].y1 - 1) / kProgramBand; ++b) { bins[static_cast<std::size_t>(b)].push_back(i); }
    }
    float clearColour[4];
    for (int k = 0; k < 4; ++k) { clearColour[k] = RoundTo(out.desc.format, node.clear[k]); }
    const Format format = out.desc.format;
    // 3. Fragments, in bands of rows on the job system (each band owns its rows of colour and depth).
    jobs.ParallelFor(static_cast<std::uint32_t>(bands), 1, [&](std::uint32_t b0, std::uint32_t b1, std::uint32_t worker) {
        std::vector<float>& regs = scratch[worker % scratch.size()];
        const std::size_t regFloats = std::size_t(std::max(p.slots, 1u)) * kN;
        regs.resize(regFloats + std::size_t(std::max(V, 1)) * kN + 2 * kLanes);
        float* vary = regs.data() + regFloats;
        float* laneDepth = vary + std::size_t(std::max(V, 1)) * kN;
        float* laneW = laneDepth + kLanes;
        int lx[kLanes], ly[kLanes];
        Runner run{textures, uniforms, W, H};
        run.storage = storage; // fragment reads (mesh passes)
        run.laneX = lx, run.laneY = ly, run.varyings = vary;
        for (const auto& in : p.invariant) { run.Eval(in, regs.data(), 0, 0); }
        const float* root = regs.data() + std::size_t(p.root) * kN;
        float* kill = p.kill != kNone ? regs.data() + std::size_t(p.kill) * kN : nullptr; // Clip: x lanes = 1 -> dropped
        for (std::uint32_t band = b0; band < b1; ++band) {
            const int ylo = int(band) * kProgramBand, yhi = std::min(H, ylo + kProgramBand);
            for (int y = ylo; y < yhi; ++y) {
                float* row = out.px.data() + std::size_t(y) * W * 4;
                if (base && base != &out) { std::copy_n(base->px.data() + std::size_t(y) * W * 4, std::size_t(W) * 4, row); }
                else if (!base) {
                    for (int x = 0; x < W; ++x) { std::copy_n(clearColour, 4, row + x * 4); }
                }
            }
            for (std::uint32_t idx : bins[band]) {
                const ProgramTri& t = tris[idx];
                const float* ta0 = coefs.data() + t.coef;
                const float* tadx = ta0 + attrs;
                const float* tady = tadx + attrs;
                const int C = t.width <= 8.0f ? 8 : t.width <= 16.0f ? 16 : 32, R = int(kLanes) / C;
                run.columns = std::uint32_t(C);
                for (int y = std::max(t.y0, ylo) & ~1; y < std::min(t.y1, yhi); y += R) {
                    int xa[kLanes / 8], xb[kLanes / 8];
                    bool any[kLanes / 8];
                    int from = W, to = 0;
                    for (int r = 0; r < R; ++r) {
                        const int yr = y + r;
                        any[r] = yr >= ylo && yr < yhi && yr >= clip[1] && yr < clip[3] && TriRow(t, yr, W, xa[r], xb[r]);
                        if (any[r]) {
                            xa[r] = std::max(xa[r], clip[0]), xb[r] = std::min(xb[r], clip[2]);
                            any[r] = xa[r] < xb[r];
                        }
                        if (any[r]) { from = std::min(from, xa[r]), to = std::max(to, xb[r]); }
                    }
                    from &= ~1;
                    for (int xs = from; xs < to; xs += C) {
                        float xc[kLanes], yc[kLanes];
                        for (std::uint32_t l = 0; l < kLanes; ++l) {
                            lx[l] = xs + int(l % std::uint32_t(C)), ly[l] = y + int(l / std::uint32_t(C));
                            xc[l] = float(lx[l]) + 0.5f, yc[l] = float(ly[l]) + 0.5f;
                        }
                        // Early depth test: skip the tile if no covered lane passes.
                        for (std::uint32_t l = 0; l < kLanes; ++l) {
                            laneDepth[l] = ta0[0] + tadx[0] * xc[l] + tady[0] * yc[l];
                            laneW[l] = 1.0f / (ta0[1] + tadx[1] * xc[l] + tady[1] * yc[l]);
                        }
                        bool visible = !node.depthTest;
                        for (int r = 0; r < R && !visible; ++r) {
                            if (!any[r]) { continue; }
                            const float* drow = depth.data() + std::size_t(y + r) * W;
                            for (int c = std::max(0, xa[r] - xs); c < std::min(C, xb[r] - xs) && !visible; ++c) {
                                visible = laneDepth[r * C + c] <= drow[xs + c];
                            }
                        }
                        if (!visible) { continue; }
                        for (int k = 0; k < 4 * V; ++k) { // perspective-correct: (a / w) / (1 / w)
                            float* MACRO_RESTRICT dst = vary + std::size_t(k / 4) * kN + std::size_t(k % 4) * kLanes;
                            const float c0 = ta0[2 + k], cx = tadx[2 + k], cy = tady[2 + k];
                            MACRO_VECTORIZE for (std::uint32_t l = 0; l < kLanes; ++l) { dst[l] = (c0 + cx * xc[l] + cy * yc[l]) * laneW[l]; }
                        }
                        // lanes that may write storage: on the triangle and passing the depth test (GPUs: early fragment tests)
                        std::uint64_t on = 0;
                        for (int r = 0; r < R; ++r) {
                            if (!any[r]) { continue; }
                            const float* drow = depth.data() + std::size_t(y + r) * W;
                            for (int c = std::max(0, xa[r] - xs); c < std::min(C, xb[r] - xs); ++c) {
                                const std::uint32_t l = std::uint32_t(r * C + c);
                                if (!node.depthTest || laneDepth[l] <= drow[xs + c]) { on |= std::uint64_t(1) << l; }
                            }
                        }
                        run.effectOff = ~on;
                        for (const auto& in : p.perRow) { run.Eval(in, regs.data(), xs, y); }
                        if (kill) { std::fill_n(kill, kLanes, 0.0f); }
                        run.RunPixels(p, regs.data(), xs, y);
                        run.effectOff = 0;
                        for (int r = 0; r < R; ++r) {
                            if (!any[r]) { continue; }
                            float* row = out.px.data() + std::size_t(y + r) * W * 4;
                            float* drow = depth.data() + std::size_t(y + r) * W;
                            for (int c = std::max(0, xa[r] - xs); c < std::min(C, xb[r] - xs); ++c) {
                                const std::uint32_t l = std::uint32_t(r * C + c);
                                if (kill && kill[l] != 0.0f) { continue; } // dropped: no depth, no colour
                                const float z = laneDepth[l];
                                if (node.depthTest && !(z <= drow[xs + c])) { continue; }
                                if (node.depthWrite) { drow[xs + c] = z; }
                                const float col[4] = {root[l], root[kLanes + l], root[2 * kLanes + l], root[3 * kLanes + l]};
                                float* dpx = row + std::size_t(xs + c) * 4;
                                switch (format) {
                                    case Format::RGBA8: BlendStore<Format::RGBA8>(col, node.blend, dpx); break;
                                    case Format::RGBA16F: BlendStore<Format::RGBA16F>(col, node.blend, dpx); break;
                                    case Format::RGBA32F: BlendStore<Format::RGBA32F>(col, node.blend, dpx); break;
                                }
                            }
                        }
                    }
                }
            }
        }
    });
}

} // namespace macro::gfx
