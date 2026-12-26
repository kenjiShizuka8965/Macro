// MSL emitter for kernel graphs (Metal). Text, one `const float4` per live graph node - a line-by-line twin of the
// WGSL emitter (WgslEmitter.cpp), which follows the SPIR-V emitter, the reference for every case. MSL is C++ based,
// so the differences are spelling: float4 for vec4f, as_type<> for bitcast, unpack_unorm4x8_to_float for
// unpack4x8unorm, half2 for the 16-bit pairs. MACRO_RENDER_DEBUG=2 prints the generated code.
#include <algorithm>
#include <array>
#include "MslEmitter.hpp"
#include <bit>
#include <cmath>
#include <cstdio>
#include <set>
#include <string>
#include "HeapLayout.hpp"

namespace macro::gfx {

namespace {

std::string Num(float v) { // a float literal; MSL has no inf/nan literals either
    if (!std::isfinite(v)) {
        char buf[48];
        std::snprintf(buf, sizeof(buf), "as_type<float>(0x%08xu)", std::bit_cast<std::uint32_t>(v));
        return buf;
    }
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.9g", v);
    std::string s = buf;
    if (s.find_first_of(".e") == std::string::npos) { s += ".0"; } // "1f" is not a valid literal, "1.0f" is
    return s + "f";
}

std::string V(std::uint32_t id) { return "v" + std::to_string(id); }

/// Workgroup memory of the kernel being emitted (KernelContext::Shared): its size, and what happened since the last
/// barrier (1 read, 2 written). (Static: kernels are emitted one at a time, on the render thread.)
struct SharedState { std::uint32_t words = 0, pending = 0; const KernelGraph* graph = nullptr; } g_shared;
constexpr const char* kBarrier = "    threadgroup_barrier(mem_flags::mem_threadgroup);\n";

/// MatMulTile on simdgroup matrices (Apple GPUs: two 32-wide simdgroups per group of 64): a tile chain carried by a loop
/// is four simdgroup_float8x8 (a 2x2 of 8x8) owned by simdgroup owner % 2, kept in registers across iterations; A and B
/// are read straight from workgroup memory as floats. float4 <-> matrix conversions go through `mst` (256 floats).
struct TileState {
    bool on = false;
    std::uint32_t epoch = 0, fragEpoch = ~0u; ///< epoch: bumped when workgroup memory may change (fragments reload)
    std::set<std::string> frags;            ///< A / B fragments declared and loaded in this epoch
    bool stageRead = false; ///< mst was read since the last barrier
    TileCarries t;
    std::vector<bool> live, needFloat;
} g_tile;
bool TileMatrix(std::uint32_t i) { return g_tile.on && i != kNone && i < g_tile.t.matrix.size() && g_tile.t.matrix[i]; }
std::string Owner(std::uint32_t i) { return std::to_string(g_tile.t.owner[i] % 2u); }
/// A tile's four 8x8 matrices as separate variables (name_0 .. name_3: registers, never an indexed array in memory).
std::string Quad(const std::string& name) { return name + "_0, " + name + "_1, " + name + "_2, " + name + "_3"; }
std::string StageBarrier() {
    if (!g_tile.stageRead) { return ""; }
    g_tile.stageRead = false;
    return kBarrier;
}
/// The group's float4s (thread l: row l / 4, columns 4 (l % 4) ..) into matrix array `var` of the owner simdgroup.
std::string ToMatrixText(const std::vector<Node>& nodes, std::uint32_t value, const std::string& var, std::uint32_t owner) {
    const Node& v = nodes[value];
    if (v.op == Op::Const && v.value == std::array<float, 4>{0, 0, 0, 0}) {
        std::string z;
        for (int q = 0; q < 4; ++q) { z += "    " + var + "_" + std::to_string(q) + " = make_filled_simdgroup_matrix<float, 8, 8>(0.0f);\n"; }
        return z;
    }
    std::string s = StageBarrier();
    s += "    { const uint ml = gid.x & 63u, at = (ml >> 2u) * 16u + (ml & 3u) * 4u; mst[at] = " + V(value) + ".x; mst[at + 1u] = " + V(value) + ".y; mst[at + 2u] = " +
         V(value) + ".z; mst[at + 3u] = " + V(value) + ".w; }\n";
    s += kBarrier;
    s += "    if (sg == " + std::to_string(owner % 2u) + "u) {";
    for (int q = 0; q < 4; ++q) { s += " simdgroup_load(" + var + "_" + std::to_string(q) + ", &mst[" + std::to_string((q >> 1) * 128 + (q & 1) * 8) + "u], 16);"; }
    s += " }\n";
    g_tile.stageRead = true;
    return s;
}
/// The owner's matrix array back to this thread's float4: statements into s, the expression returned.
std::string FromMatrixText(const std::string& var, std::uint32_t owner, std::uint32_t id, std::string& s) {
    s += StageBarrier();
    s += "    if (sg == " + std::to_string(owner % 2u) + "u) {";
    for (int q = 0; q < 4; ++q) { s += " simdgroup_store(" + var + "_" + std::to_string(q) + ", &mst[" + std::to_string((q >> 1) * 128 + (q & 1) * 8) + "u], 16);"; }
    s += " }\n";
    s += kBarrier;
    const std::string f = "fm" + std::to_string(id);
    s += "    const uint " + f + "a = ((gid.x & 63u) >> 2u) * 16u + (gid.x & 3u) * 4u;\n";
    g_tile.stageRead = true;
    return "float4(mst[" + f + "a], mst[" + f + "a + 1u], mst[" + f + "a + 2u], mst[" + f + "a + 3u])";
}

/// The text around a loop body (KernelContext::Loop): "acc<S>" carries the value, "i<S>" counts.
std::string LoopText(const std::vector<Node>& nodes, const LoopInfo& loops, const EmitStep& step) {
    const std::string id = std::to_string(step.id);
    const Node& end = nodes[loops.end[step.id]];
    const bool barriers = g_shared.words > 0 && end.d == kNone && g_shared.graph && LoopWritesShared(*g_shared.graph, loops, step.id); // (fixed loops only: every thread runs every iteration)
    ++g_tile.epoch; // (a loop's first and later iterations: fragments of the code before are out of scope or stale)
    if (step.kind == EmitStep::Open) {
        const std::string before = g_shared.words > 0 && g_shared.pending ? kBarrier : ""; // (once, before the loop)
        if (g_shared.words > 0) { g_shared.pending = 0; }
        (void)barriers;
        // Fixed loops of 8+ iterations without barriers: unrolled by 4 (Apple GPUs run scalar ALUs: the counter, compare and
        // branch of every iteration otherwise cost close to the body - the M1 reached 31% of peak on op_bench alu.fma).
        const bool unroll = end.d == kNone && !barriers && nodes[step.id].dx >= 8;
        std::string carries; // (KernelContext::Loop with several accs: the others, set in the first iteration)
        for (std::uint32_t c = step.id + 1; c < nodes.size(); ++c) {
            if (nodes[c].op != Op::LoopCarry || nodes[c].a != step.id) { continue; }
            if (TileMatrix(c)) { // a matrix tile chain: four 8x8 simdgroup matrices, set before the loop
                carries += "    simdgroup_float8x8 " + Quad("mc" + std::to_string(c)) + ";\n";
                if (g_tile.live[c]) { carries += ToMatrixText(nodes, nodes[c].b, "mc" + std::to_string(c), g_tile.t.owner[c]); }
                continue;
            }
            carries += "    float4 carry" + std::to_string(c) + " = float4(0.0f);\n";
        }
        carries += StageBarrier(); // (once here, rather than at the end of every iteration)
        return before + carries + "    float4 acc" + id + " = " + V(nodes[step.id].a) + ";\n" + (unroll ? "    #pragma clang loop unroll_count(4)\n" : "") + "    for (int i" + id + " = 0; i" + id + " < " + std::to_string(nodes[step.id].dx) + "; i" + id + "++) {\n" +
               (barriers ? kBarrier : "");
    }
    const std::string keep = end.d == kNone ? std::string() : "    if (!(" + V(end.d) + ".x > 0" + std::string(".0f") + ")) { break; }\n"; // LoopWhile
    std::string sync = barriers && g_shared.pending ? kBarrier : "";
    if (barriers) { g_shared.pending = 0; }
    sync += StageBarrier(); // (the next iteration may write mst)
    return sync + "    acc" + id + " = " + V(end.b) + ";\n" + keep + "    }\n";
}

/// The 32 bits of a float as a uint literal.
std::string Hex(float v) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "0x%08xu", std::bit_cast<std::uint32_t>(v));
    return buf;
}
/// A constant whose bits a decimal literal would not keep (integer bit patterns: NaN, inf, denormal or -0 floats).
bool NeedsBits(const std::array<float, 4>& v) {
    for (float x : v) {
        if ((x != 0.0f && !std::isnormal(x)) || (x == 0.0f && std::signbit(x))) { return true; }
    }
    return false;
}
std::string UintConst(const std::array<float, 4>& v) { return "uint4(" + Hex(v[0]) + ", " + Hex(v[1]) + ", " + Hex(v[2]) + ", " + Hex(v[3]) + ")"; }
/// An operand of an integer op as unsigned bits (constants as uint literals: denormal float literals may be flushed).
std::string UintOf(const std::vector<Node>& nodes, std::uint32_t id) {
    return nodes[id].op == Op::Const ? UintConst(nodes[id].value) : "as_type<uint4>(" + V(id) + ")";
}
/// Integer ops (Kernel.hpp): bits in, bits out.
std::string IntExpr(const std::vector<Node>& nodes, const Node& n) {
    if (n.op == Op::ToInt) { return "as_type<float4>(uint4(int4(" + V(n.a) + ")))"; }
    if (n.op == Op::ToFloat) { return "float4(int4(" + UintOf(nodes, n.a) + "))"; }
    const std::string a = UintOf(nodes, n.a), b = UintOf(nodes, n.b);
    const char* op = n.op == Op::IAdd ? " + " : n.op == Op::ISub ? " - " : n.op == Op::IMul ? " * " : n.op == Op::IAnd ? " & " : n.op == Op::IOr ? " | " : n.op == Op::IXor ? " ^ " : n.op == Op::IShl ? " << " : " >> ";
    if (n.op == Op::IShl || n.op == Op::IShr) { return "as_type<float4>(" + a + op + "(" + b + " & uint4(31u)))"; }
    if (n.op == Op::IDiv || n.op == Op::IMod) { return "as_type<float4>(select(" + a + (n.op == Op::IDiv ? " / " : " % ") + "max(" + b + ", uint4(1u)), uint4(0u), " + b + " == uint4(0u)))"; }
    return "as_type<float4>(" + a + op + b + ")";
}

const char* Fetch(Format f) { return f == Format::SRGBA8 ? "fetchS8" : f == Format::RGBA8 ? "fetch8" : f == Format::RGBA16F ? "fetch16" : "fetch32"; }

// Shared helpers. Heap pixels: RGBA8 = one word (x in the low byte), RGBA16F = two words of half pairs (x low),
// RGBA32F = four words - the same packing as pack4x8unorm / pack2x16float on the other GPU backends.
const char* kHeader = R"(#include <metal_stdlib>
using namespace metal;

#define P(k) heap[root.x + (k)]
static inline float F(const HEAP uint* heap, uint i) { return as_type<float>(heap[i]); }
static inline float4 fetch8(const HEAP uint* heap, uint off, int w, int x, int y) { return unpack_unorm4x8_to_float(heap[off + uint(y * w + x)]); }
static inline float srgbToLinear(float c) { return c <= 0.04045f ? c / 12.92f : pow((c + 0.055f) / 1.055f, 2.4f); }
static inline float4 fetchS8(const HEAP uint* heap, uint off, int w, int x, int y) {
    const float4 c = unpack_unorm4x8_to_float(heap[off + uint(y * w + x)]);
    return float4(srgbToLinear(c.x), srgbToLinear(c.y), srgbToLinear(c.z), c.w);
}
static inline float4 fetch16(const HEAP uint* heap, uint off, int w, int x, int y) {
    const uint i = off + uint(y * w + x) * 2u;
    return float4(float2(as_type<half2>(heap[i])), float2(as_type<half2>(heap[i + 1u])));
}
static inline float4 fetch32(const HEAP uint* heap, uint off, int w, int x, int y) {
    const uint i = off + uint(y * w + x) * 4u;
    return float4(F(heap, i), F(heap, i + 1u), F(heap, i + 2u), F(heap, i + 3u));
}
)";

// Helpers take `const device uint*`: kernels pass their writable heap, raster stages their read-only one.
std::string Header() { return std::string("#define HEAP device\n") + kHeader; }

std::string VertexStage(const KernelGraph& g, std::uint32_t varyings, bool mesh, std::size_t inputs = 0, std::size_t storage = 0);

/// Storage buffer ops (KernelContext::Load / Store / Atomic), as statements before the node's value; same rules as the
/// SPIR-V emitter (branch-free bounds: out-of-range addresses become heap word 0, the sink). Atomics on the heap's
/// words through `device atomic_uint*` (relaxed). UNTESTED here (no Mac): TESTING.md 9.11.
/// KernelContext::MatMulAcc: simdgroup matrices (Apple GPUs: 32-wide simdgroups, 2 per group of 64; each takes two
/// of C's four 8x8 tiles, K in steps of 8). TODO: Metal 4 tensor ops (mpp::tensor_ops::matmul2d) on M5 and later.
std::string MatMulOp(const Node& n, std::string& s) {
    if (g_shared.words == 0) { return "float4(0.0f)"; }
    if (g_shared.pending) { s += kBarrier; }
    g_shared.pending = 3;
    const std::string A = std::to_string(std::bit_cast<std::uint32_t>(n.value[0])), B = std::to_string(std::bit_cast<std::uint32_t>(n.value[1])),
                      C = std::to_string(std::bit_cast<std::uint32_t>(n.value[2])), K = std::to_string(n.dx);
    s += "    { const uint sg = (gid.x & 63u) >> 5u;\n"
         "      for (uint tile = sg * 2u; tile < sg * 2u + 2u; ++tile) {\n"
         "        const uint tr = (tile >> 1u) * 8u, tc = (tile & 1u) * 8u;\n"
         "        simdgroup_float8x8 acc; simdgroup_load(acc, (threadgroup float*)&sh[" + C + "u + tr * 16u + tc], 16);\n"
         "        for (uint kk = 0u; kk < " + K + "u; kk += 8u) {\n"
         "          simdgroup_float8x8 ma, mb;\n"
         "          simdgroup_load(ma, (threadgroup float*)&sh[" + A + "u + tr * " + K + "u + kk], " + K + ");\n"
         "          simdgroup_load(mb, (threadgroup float*)&sh[" + B + "u + kk * 16u + tc], 16);\n"
         "          simdgroup_multiply_accumulate(acc, ma, mb, acc);\n"
         "        }\n"
         "        simdgroup_store(acc, (threadgroup float*)&sh[" + C + "u + tr * 16u + tc], 16);\n"
         "      } }\n";
    return "float4(0.0f)";
}

/// KernelContext::MatMulTile held as simdgroup matrices: the owner simdgroup multiplies its 2x2 of 8x8 blocks, each A and
/// B fragment loaded once for the tile (K = 16: 8 loads for 8 multiply-adds, not 16).
std::string TileSimdgroup(const std::vector<Node>& nodes, const Node& n, std::uint32_t id, std::string& s) {
    if (g_shared.pending & 2u) { s += kBarrier, g_shared.pending = 0; }
    g_shared.pending |= 1u;
    g_tile.frags.clear(); // (fragments shared across a tile's 2x2 blocks only: sharing them across tiles spilled on the M5, 2.8x slower)
    const std::uint32_t A = std::bit_cast<std::uint32_t>(n.value[0]), B = std::bit_cast<std::uint32_t>(n.value[1]), K = std::uint32_t(n.dx);
    const std::string mt = "mt" + std::to_string(id), owner = Owner(id);
    s += "    simdgroup_float8x8 " + Quad(mt) + ";\n";
    const bool chained = TileMatrix(n.a);
    if (!chained) { s += ToMatrixText(nodes, n.a, mt, g_tile.t.owner[id]); }
    const std::string src = chained ? "mc" + std::to_string(n.a) : mt;
    std::string loads, body;
    auto frag = [&](bool isA, std::uint32_t off, std::uint32_t r, std::uint32_t c) { // r, c: the 8x8 block's origin
        const std::string name = std::string(isA ? "fa" : "fb") + std::to_string(r) + "_" + std::to_string(c);
        if (g_tile.frags.insert(name).second) {
            const std::uint32_t at = isA ? off + r * K + c : off + r * 16 + c;
            loads += "        simdgroup_float8x8 " + name + "; simdgroup_load(" + name + ", (threadgroup float*)&sh[" + std::to_string(at) + "u], " + std::to_string(isA ? K : 16u) + ");\n";
        }
        return name;
    };
    for (std::uint32_t q = 0; q < 4; ++q) {
        const std::uint32_t tr = (q >> 1) * 8, tc = (q & 1) * 8;
        body += "        { simdgroup_float8x8 acc = " + src + "_" + std::to_string(q) + ";\n";
        for (std::uint32_t kk = 0; kk < K; kk += 8) {
            const std::string fa = frag(true, A, tr, kk), fb = frag(false, B, kk, tc);
            body += "          simdgroup_multiply_accumulate(acc, " + fa + ", " + fb + ", acc);\n";
        }
        body += "          " + mt + "_" + std::to_string(q) + " = acc; }\n";
    }
    s += "    if (sg == " + owner + "u) {\n" + loads + body + "    }\n";
    return g_tile.needFloat[id] ? FromMatrixText(mt, g_tile.t.owner[id], id, s) : "float4(0.0f)";
}

/// KernelContext::MatMulTile, portable: thread l adds row l / 4 of A times columns 4 (l % 4) .. + 3 of B to its float4.
std::string TileOp(const Node& n, std::uint32_t id, std::string& s) {
    if (g_shared.words == 0) { return V(n.a); }
    if (g_shared.pending & 2u) { s += kBarrier, g_shared.pending = 0; }
    g_shared.pending |= 1u;
    const std::string t = "t" + std::to_string(id), A = std::to_string(std::bit_cast<std::uint32_t>(n.value[0])),
                      B = std::to_string(std::bit_cast<std::uint32_t>(n.value[1])), K = std::to_string(n.dx);
    s += "    float4 " + t + " = " + V(n.a) + ";\n";
    s += "    { const uint ml = gid.x & 63u, mr = ml >> 2u, mc = (ml & 3u) * 4u;\n"
         "      for (uint kk = 0u; kk < " + K + "u; kk++) {\n"
         "        const uint b = " + B + "u + kk * 16u + mc;\n"
         "        " + t + " += as_type<float4>(uint4(sh[b], sh[b + 1u], sh[b + 2u], sh[b + 3u])) * as_type<float>(sh[" + A + "u + mr * " + K + "u + kk]);\n"
         "      } }\n";
    return t;
}

/// Op::RayQuery: Metal ray tracing (MSL 2.3+). The handle's first word is the scene's slot in MetalBackend's
/// acceleration-structure table (an argument buffer of gpuResourceIDs at buffer 3).
std::string RayQueryOp(const Node& n, std::uint32_t id, std::string& s) {
    const std::string q = "rq" + std::to_string(id);
    s += "    raytracing::intersector<raytracing::triangle_data> " + q + "i;\n";
    s += "    " + q + "i.assume_geometry_type(raytracing::geometry_type::triangle);\n";
    s += "    " + q + "i.force_opacity(raytracing::forced_opacity::opaque);\n";
    s += "    " + q + "i.accept_any_intersection(" + (n.dx == 1 ? "true" : "false") + ");\n";
    s += "    const raytracing::ray " + q + "r(" + V(n.a) + ".xyz, " + V(n.b) + ".xyz, " + Num(n.value[1]) + ", " + Num(n.value[0]) + ");\n";
    s += "    const auto " + q + " = " + q + "i.intersect(" + q + "r, rs.as[min(as_type<uint>(" + V(n.c) + ".x), " + std::to_string(kRaySceneSlots - 1) + "u)]);\n";
    s += "    const bool " + q + "h = " + q + ".type == raytracing::intersection_type::triangle;\n";
    return "(" + q + "h ? float4(" + q + ".distance, float(" + q + ".primitive_id), " + q + ".triangle_barycentric_coord) : float4(" + Num(n.value[0]) + ", -1.0f, 0.0f, 0.0f))";
}

std::string MemoryOp(const Node& n, std::uint32_t id, std::size_t images, std::size_t storage, std::string& s) {
    if (n.input == std::uint8_t(KernelContext::kShared) && g_shared.words > 0) { // workgroup memory (+1 sink word)
        const bool load = n.op == Op::BufLoad, store = n.op == Op::BufStore;
        if ((load && (g_shared.pending & 2)) || (!load && (g_shared.pending & 1))) { s += kBarrier, g_shared.pending = 0; }
        g_shared.pending |= load ? 1u : store ? 2u : 3u;
        if (!load) { ++g_tile.epoch; } // (MatMulTile fragments are stale)
        const std::string t = "m" + std::to_string(id), w = std::to_string(g_shared.words);
        s += "    const uint " + t + "i = as_type<uint>(" + V(n.a) + ".x);\n";
        const auto at = [&](std::uint32_t c) {
            const std::string i = t + "i + " + std::to_string(c) + "u";
            return n.base != kNone ? "(" + i + ")" : "(" + i + " < " + w + "u ? " + i + " : " + w + "u)";
        };
        if (load) {
            const std::uint32_t count = n.dx == 1 ? 1u : 4u;
            std::string out = "float4(";
            for (std::uint32_t c = 0; c < count; ++c) {
                s += "    const uint " + t + "r" + std::to_string(c) + " = " + (n.base != kNone ? "" : "(" + t + "i + " + std::to_string(c) + "u < " + w + "u) ? ") + "sh[" + at(c) + "]" + (n.base != kNone ? "" : " : 0u") + ";\n";
                out += (c ? ", " : "") + std::string("as_type<float>(") + t + "r" + std::to_string(c) + ")";
            }
            return count == 1 ? "float4(as_type<float>(" + t + "r0))" : out + ")";
        }
        static const char* kXyzw = "xyzw";
        if (store) {
            for (std::uint32_t c = 0; c < std::uint32_t(n.dx); ++c) { s += "    sh[" + at(c) + "] = as_type<uint>(" + V(n.b) + "." + kXyzw[c] + ");\n"; }
            return "float4(0.0f)";
        }
        const std::string v = "as_type<uint>(" + V(n.b) + ".x)", ptr = "(threadgroup atomic_uint*)&sh[" + at(0) + "]";
        const AtomicOp op = AtomicOp(n.dy);
        if (op == AtomicOp::CompareExchange) {
            s += "    uint " + t + "o = as_type<uint>(" + V(n.d) + ".x);\n    while (!atomic_compare_exchange_weak_explicit(" + ptr + ", &" + t + "o, " + v +
                 ", memory_order_relaxed, memory_order_relaxed) && " + t + "o == as_type<uint>(" + V(n.d) + ".x)) {}\n";
            return "float4(as_type<float>(" + t + "o))";
        }
        const char* fn = op == AtomicOp::Add ? "add" : op == AtomicOp::Min ? "min" : op == AtomicOp::Max ? "max" : op == AtomicOp::And ? "and" : op == AtomicOp::Or ? "or" : op == AtomicOp::Xor ? "xor" : "exchange";
        return "float4(as_type<float>(atomic_" + std::string(op == AtomicOp::Exchange ? "exchange" : std::string("fetch_") + fn) + "_explicit(" + ptr + ", " + v + ", memory_order_relaxed)))";
    }
    if (n.input >= storage) { return "float4(0.0f)"; }
    const std::string k = std::to_string(images + n.input), t = "m" + std::to_string(id);
    static const char* kXyzw = "xyzw";
    s += "    const uint " + t + "i = as_type<uint>(" + V(n.a) + ".x); const uint " + t + "w = uint(w" + k + ");\n";
    const auto ok = [&](std::uint32_t c) {
        if (n.base != kNone) { return std::string("true"); } // proven in range (RangeAnalysis.cpp): no check
        return "(" + t + "i < " + t + "w" + (c ? " && " + std::to_string(c) + "u < " + t + "w - " + t + "i" : std::string()) + ")";
    };
    const auto addr = [&](std::uint32_t c) { return "(" + ok(c) + " ? o" + k + " + " + t + "i + " + std::to_string(c) + "u : 0u)"; };
    if (n.op == Op::BufLoad) {
        const std::uint32_t count = n.dx == 1 ? 1u : 4u;
        for (std::uint32_t c = 0; c < count; ++c) { s += "    const uint " + t + "r" + std::to_string(c) + " = " + ok(c) + " ? heap[" + addr(c) + "] : 0u;\n"; }
        if (count == 1) { return "float4(as_type<float>(" + t + "r0))"; }
        return "float4(as_type<float>(" + t + "r0), as_type<float>(" + t + "r1), as_type<float>(" + t + "r2), as_type<float>(" + t + "r3))";
    }
    if (n.op == Op::BufStore) {
        for (std::uint32_t c = 0; c < std::uint32_t(n.dx); ++c) { s += "    heap[" + addr(c) + "] = as_type<uint>(" + V(n.b) + "." + kXyzw[c] + ");\n"; }
        return "float4(0.0f)";
    }
    const std::string v = "as_type<uint>(" + V(n.b) + ".x)", ptr = "(device atomic_uint*)&heap[" + addr(0) + "]";
    const AtomicOp op = AtomicOp(n.dy);
    if (op == AtomicOp::CompareExchange) { // MSL has only the weak form: retry until it swaps or sees another value
        const std::string cmp = "as_type<uint>(" + V(n.d) + ".x)";
        s += "    uint " + t + "o = " + cmp + ";\n    while (!atomic_compare_exchange_weak_explicit(" + ptr + ", &" + t + "o, " + v +
             ", memory_order_relaxed, memory_order_relaxed) && " + t + "o == " + cmp + ") {}\n";
    } else {
        const char* fn = op == AtomicOp::Add ? "atomic_fetch_add_explicit" : op == AtomicOp::Min ? "atomic_fetch_min_explicit" : op == AtomicOp::Max ? "atomic_fetch_max_explicit"
                       : op == AtomicOp::And ? "atomic_fetch_and_explicit" : op == AtomicOp::Or ? "atomic_fetch_or_explicit" : op == AtomicOp::Xor ? "atomic_fetch_xor_explicit"
                       : "atomic_exchange_explicit";
        s += "    const uint " + t + "o = " + fn + "(" + ptr + ", " + v + ", memory_order_relaxed);\n";
    }
    return "float4(as_type<float>(" + ok(0) + " ? " + t + "o : 0u))";
}

std::string Emit(const KernelGraph& graph, std::span<const Format> inputs, Format output, bool fragment, std::uint32_t varyings,
                 const KernelGraph* vertexProgram = nullptr, bool mesh = false, std::size_t storage = 0, bool compute = false, std::uint32_t native = 0) {
    auto isNative = [&](std::uint32_t i) { return i < 32 && ((native >> i) & 1u) != 0; };
    g_tile = {}; // (set below for kernels with MatMulTile chains; LoopText reads it)
    const auto& nodes = graph.Nodes();
    std::vector<bool> live(nodes.size(), false);
    live[graph.root] = true;
    for (std::size_t i = nodes.size(); i-- > 0;) {
        if (!live[i]) { continue; }
        for (std::uint32_t o : {nodes[i].a, nodes[i].b, nodes[i].c, nodes[i].d, nodes[i].base}) {
            if (o != kNone) { live[o] = true; }
        }
    }
    const std::vector<std::uint32_t> table = KernelUniformTable(graph);
    const std::uint32_t uniformBase = 4u + 4u * std::uint32_t(inputs.size());

    std::string s = Header();
    // Native textures (TextureMode::Filtered): an argument buffer of texture handles at buffer 2 (Metal 3 layout:
    // MetalBackend writes gpuResourceIDs), indexed by the input's parameter-block offset; trilinear, clamped.
    bool rays = false; // hardware ray queries: the acceleration-structure table at buffer 3
    for (const Node& n : nodes) { rays = rays || n.op == Op::RayQuery; }
    const std::string nativeArg = std::string(native ? ", constant NativeTextures& nt [[buffer(2)]]" : "") + (rays ? ", constant RayScenes& rs [[buffer(3)]]" : "");
    if (rays) {
        s += "\n#include <metal_raytracing>\nstruct RayScenes { array<raytracing::primitive_acceleration_structure, " + std::to_string(kRaySceneSlots) + "> as; };\n";
    }
    if (native) {
        s += "\nstruct NativeTextures { array<texture2d<float>, " + std::to_string(kNativeTextureSlots) + "> t; };\n";
        s += "constexpr sampler kTrilinear(filter::linear, mip_filter::linear, address::clamp_to_edge);\n";
    }
    if (!fragment) {
        s += "\nkernel void kmain(device uint* heap [[buffer(0)]], constant uint4& root [[buffer(1)]]" + nativeArg + ", uint2 gid [[thread_position_in_grid]]) {\n";
        s += "    const uint outOff = P(0u); const uint outW = P(1u); const uint outH = P(2u);\n";
        s += "    if (gid.x >= outW || gid.y >= outH) { return; }\n";
        if (g_shared.words > 0) { s += "    threadgroup uint sh[" + std::to_string(g_shared.words + 1) + "];\n"; }
        if (g_shared.words > 0) { // MatMulTile chains held as simdgroup matrices
            g_tile.t = AnalyseTileCarries(graph, 8, false);
            for (std::uint32_t i = 0; i < nodes.size(); ++i) { g_tile.on = g_tile.on || (g_tile.t.matrix[i] && live[i]); }
            if (g_tile.on) {
                g_tile.live = live;
                g_tile.needFloat.assign(nodes.size(), false);
                for (std::uint32_t u = 0; u < nodes.size(); ++u) {
                    if (!live[u]) { continue; }
                    const Node& un = nodes[u];
                    for (std::uint32_t o : {un.a, un.b, un.c, un.d, un.base}) {
                        if (o == kNone || !g_tile.t.matrix[o] || nodes[o].op != Op::MatMulTile) { continue; }
                        const bool chain = (un.op == Op::MatMulTile && g_tile.t.matrix[u] && un.a == o) || (un.op == Op::LoopCarryNext && un.b == o && g_tile.t.matrix[un.a]);
                        if (!chain) { g_tile.needFloat[o] = true; }
                    }
                }
                s += "    threadgroup float mst[256];\n    const uint sg = (gid.x & 63u) >> 5u;\n";
            }
        }
        s += "    const int px = int(gid.x); const int py = int(gid.y);\n";
    } else {
        // Vertex stage: vertex `i` at P(0) + i * P(3) words: x, y, then the varyings. Metal's clip y points up:
        // flipped so that image row r is framebuffer row r (as on Vulkan) and the fragment position is the pixel.
        if (vertexProgram) {
            s += VertexStage(*vertexProgram, varyings, mesh, inputs.size(), storage);
        } else {
            s += "\nstruct VOut {\n    float4 position [[position, invariant]];\n"; // (invariant: pre-pass and lit pass positions agree to the bit)
            for (std::uint32_t i = 0; i < varyings; ++i) { s += "    float4 v" + std::to_string(i) + ";\n"; }
            s += "};\n\nvertex VOut vs(const device uint* heap [[buffer(0)]], constant uint4& root [[buffer(1)]], uint vertexId [[vertex_id]]) {\n";
            s += "    const uint b = P(0u) + vertexId * P(3u);\n";
            s += "    const float2 ndc = float2(F(heap, b), F(heap, b + 1u)) / float2(float(P(1u)), float(P(2u))) * 2.0f - 1.0f;\n";
            s += "    VOut o;\n    o.position = float4(ndc.x, -ndc.y, 0.0f, 1.0f);\n";
            for (std::uint32_t i = 0; i < varyings; ++i) {
                const std::uint32_t at = 2 + 4 * i;
                s += "    o.v" + std::to_string(i) + " = float4(F(heap, b + " + std::to_string(at) + "u), F(heap, b + " + std::to_string(at + 1) + "u), F(heap, b + " +
                     std::to_string(at + 2) + "u), F(heap, b + " + std::to_string(at + 3) + "u));\n";
            }
            s += "    return o;\n}\n\n";
        }
        // Fragment stage: straight-line code (fwidth needs uniform control flow).
        const bool writes = (graph.OpKinds() & 4u) != 0; // (fragment stores / atomics: per-pixel lists)
        // KernelContext::Interlock: the heap in raster order group 0 - its accesses run per pixel in draw order
        // (the whole program: Metal has no narrower section).
        const bool ordered = writes && std::any_of(graph.Nodes().begin(), graph.Nodes().end(), [](const Node& n) { return n.op == Op::Interlock; });
        s += std::string(writes ? "[[early_fragment_tests]] " : "") + "fragment float4 fs(VOut frag [[stage_in]], " + (writes ? "device" : "const device") + " uint* heap [[buffer(0)" + (ordered ? ", raster_order_group(0)" : "") + "]], constant uint4& root [[buffer(1)]]" + nativeArg + ") {\n";
        s += "    const uint outW = P(1u); const uint outH = P(2u);\n";
        s += "    const int px = int(frag.position.x); const int py = int(frag.position.y);\n";
    }
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        const std::string k = std::to_string(i);
        s += "    const uint o" + k + " = P(" + std::to_string(4 + 4 * i) + "u); const int w" + k + " = int(P(" + std::to_string(5 + 4 * i) +
             "u)); const int h" + k + " = int(P(" + std::to_string(6 + 4 * i) + "u));\n";
    }
    s += "    (void)px; (void)py; (void)outW; (void)outH;\n";
    static const char* kXyzw = "xyzw";
    auto coordX = [&](std::uint32_t base) { return base == kNone ? std::string("px") : "int(" + V(base) + ".x)"; };
    auto coordY = [&](std::uint32_t base) { return base == kNone ? std::string("py") : "int(" + V(base) + ".y)"; };
    std::vector<std::string> clips; // Clip conditions: tested after the whole program (fragment stage)
    const LoopInfo loopInfo = AnalyseLoops(graph);
    for (const EmitStep& step : EmissionOrder(graph, live, loopInfo)) {
        if (step.kind != EmitStep::Node) { s += LoopText(nodes, loopInfo, step); continue; }
        const std::uint32_t i = step.id;
        const Node& n = nodes[i];
        std::string e;
        switch (n.op) {
            case Op::Const: e = NeedsBits(n.value) ? "as_type<float4>(" + UintConst(n.value) + ")" : "float4(" + Num(n.value[0]) + ", " + Num(n.value[1]) + ", " + Num(n.value[2]) + ", " + Num(n.value[3]) + ")"; break;
            case Op::Uniform: {
                std::uint32_t slot = 0;
                while (slot < table.size() && table[slot] != n.uniform) { ++slot; }
                const std::string at = "root.x + " + std::to_string(uniformBase + 4 * slot) + "u";
                e = "float4(F(heap, " + at + "), F(heap, " + at + " + 1u), F(heap, " + at + " + 2u), F(heap, " + at + " + 3u))";
                break;
            }
            case Op::Pixel:
                e = n.base == kNone ? (fragment ? std::string("float4(frag.position.x, frag.position.y, float(outW), float(outH))")
                                                : std::string("float4(float(gid.x) + 0.5f, float(gid.y) + 0.5f, float(outW), float(outH))"))
                                    : "float4(" + V(n.base) + ".x + 0.5f, " + V(n.base) + ".y + 0.5f, float(outW), float(outH))";
                break;
            case Op::ClampCoord:
                e = "float4(float(clamp(" + coordX(n.a) + " + " + std::to_string(n.dx) + ", 0, int(outW) - 1)), float(clamp(" + coordY(n.a) + " + " +
                    std::to_string(n.dy) + ", 0, int(outH) - 1)), 0.0f, 0.0f)";
                break;
            case Op::Sample: {
                const std::string k = std::to_string(n.input);
                if (isNative(n.input)) {
                    e = "nt.t[o" + k + "].read(uint2(clamp(" + coordX(n.base) + " + " + std::to_string(n.dx) + ", 0, w" + k + " - 1), clamp(" + coordY(n.base) +
                        " + " + std::to_string(n.dy) + ", 0, h" + k + " - 1)), 0)";
                    break;
                }
                e = std::string(Fetch(inputs[n.input])) + "(heap, o" + k + ", w" + k + ", clamp(" + coordX(n.base) + " + " + std::to_string(n.dx) + ", 0, w" + k +
                    " - 1), clamp(" + coordY(n.base) + " + " + std::to_string(n.dy) + ", 0, h" + k + " - 1))";
                break;
            }
            case Op::SampleUV: { // bilinear with clamped taps, exactly like the software backend
                const std::string k = std::to_string(n.input), f = Fetch(inputs[n.input]), a = V(n.a), id = V(i);
                if (isNative(n.input)) { // hardware trilinear (fragment: the level from derivatives; else level 0)
                    const Node& coord = nodes[n.a];
                    const std::string level = !fragment ? ", level(0.0f)"
                                            : coord.op == Op::Fract ? ", gradient2d(dfdx(" + V(coord.a) + ".xy), dfdy(" + V(coord.a) + ".xy))" // (seams: unwrapped)
                                                                    : "";
                    e = "nt.t[o" + k + "].sample(kTrilinear, " + a + ".xy" + level + ")";
                    break;
                }
                s += "    const float " + id + "fx = " + a + ".x * float(w" + k + ") - 0.5f; const float " + id + "fy = " + a + ".y * float(h" + k + ") - 0.5f;\n";
                s += "    const float " + id + "lx = floor(" + id + "fx); const float " + id + "ly = floor(" + id + "fy);\n";
                s += "    const float " + id + "tx = " + id + "fx - " + id + "lx; const float " + id + "ty = " + id + "fy - " + id + "ly;\n";
                s += "    const int " + id + "x0 = clamp(int(" + id + "lx), 0, w" + k + " - 1); const int " + id + "x1 = clamp(int(" + id + "lx) + 1, 0, w" + k + " - 1);\n";
                s += "    const int " + id + "y0 = clamp(int(" + id + "ly), 0, h" + k + " - 1); const int " + id + "y1 = clamp(int(" + id + "ly) + 1, 0, h" + k + " - 1);\n";
                auto tap = [&](const char* x, const char* y) { return f + "(heap, o" + k + ", w" + k + ", " + id + x + ", " + id + y + ")"; };
                s += "    const float4 " + id + "a = " + tap("x0", "y0") + "; const float4 " + id + "b = " + tap("x1", "y0") + ";\n";
                s += "    const float4 " + id + "c = " + tap("x0", "y1") + "; const float4 " + id + "d = " + tap("x1", "y1") + ";\n";
                s += "    const float4 " + id + "top = " + id + "a + (" + id + "b - " + id + "a) * " + id + "tx;\n";
                s += "    const float4 " + id + "bot = " + id + "c + (" + id + "d - " + id + "c) * " + id + "tx;\n";
                e = id + "top + (" + id + "bot - " + id + "top) * " + id + "ty";
                break;
            }
            case Op::Add: e = V(n.a) + " + " + V(n.b); break;
            case Op::Sub: e = V(n.a) + " - " + V(n.b); break;
            case Op::Mul: e = V(n.a) + " * " + V(n.b); break;
            case Op::Div: e = V(n.a) + " / " + V(n.b); break;
            case Op::Min: e = "min(" + V(n.a) + ", " + V(n.b) + ")"; break;
            case Op::Max: e = "max(" + V(n.a) + ", " + V(n.b) + ")"; break;
            case Op::Pow: e = "pow(" + V(n.a) + ", " + V(n.b) + ")"; break;
            case Op::Neg: e = "-" + V(n.a); break;
            case Op::Abs: e = "abs(" + V(n.a) + ")"; break;
            case Op::Floor: e = "floor(" + V(n.a) + ")"; break;
            case Op::Fract: e = "fract(" + V(n.a) + ")"; break;
            case Op::Sqrt: e = "sqrt(" + V(n.a) + ")"; break;
            case Op::Exp: e = "exp(" + V(n.a) + ")"; break;
            case Op::Log: e = "log(" + V(n.a) + ")"; break;
            case Op::Sin: e = "sin(" + V(n.a) + ")"; break;
            case Op::Cos: e = "cos(" + V(n.a) + ")"; break;
            case Op::Less: e = "select(float4(0.0f), float4(1.0f), " + V(n.a) + " < " + V(n.b) + ")"; break;
            case Op::Select: e = "select(" + V(n.c) + ", " + V(n.b) + ", " + V(n.a) + " > float4(0.0f))"; break;
            case Op::Mix: e = V(n.a) + " + (" + V(n.b) + " - " + V(n.a) + ") * " + V(n.c); break; // written out: same rounding
            case Op::Dot3: e = "float4(dot(" + V(n.a) + ".xyz, " + V(n.b) + ".xyz))"; break;
            case Op::Dot4: e = "float4(dot(" + V(n.a) + ", " + V(n.b) + "))"; break;
            case Op::Swizzle: e = V(n.a) + "." + std::string{kXyzw[n.swz[0]], kXyzw[n.swz[1]], kXyzw[n.swz[2]], kXyzw[n.swz[3]]}; break;
            case Op::Combine: e = "float4(" + V(n.a) + ".x, " + V(n.b) + ".x, " + V(n.c) + ".x, " + V(n.d) + ".x)"; break;
            case Op::Atan2: e = "atan2(" + V(n.a) + ", " + V(n.b) + ")"; break;
            case Op::IAdd: case Op::ISub: case Op::IMul: case Op::IAnd: case Op::IOr: case Op::IXor: case Op::IShl: case Op::IShr: case Op::IDiv: case Op::IMod:
            case Op::ToInt: case Op::ToFloat: e = IntExpr(nodes, n); break;
            case Op::PackHalf2: e = "float4(as_type<float>(as_type<uint>(half2(" + V(n.a) + ".xy))), 0.0f, 0.0f, 0.0f)"; break;
            case Op::UnpackHalf2: e = "float4(float2(as_type<half2>(as_type<uint>(" + V(n.a) + ".x))), 0.0f, 0.0f)"; break;
            case Op::LoopStart: e = "acc" + std::to_string(i); break;
            case Op::LoopIndex: e = "float4(float(i" + std::to_string(n.a) + "))"; break;
            case Op::LoopEnd: e = "acc" + std::to_string(n.a); break;
            case Op::LoopCarry:
                e = TileMatrix(i) ? "float4(0.0f)" : "(i" + std::to_string(n.a) + " == 0 ? " + V(n.b) + " : carry" + std::to_string(i) + ")";
                break;
            case Op::LoopCarryNext:
                if (TileMatrix(n.a)) {
                    s += "    if (sg == " + Owner(n.a) + "u) {";
                    for (int q = 0; q < 4; ++q) { s += " mc" + std::to_string(n.a) + "_" + std::to_string(q) + " = mt" + std::to_string(n.b) + "_" + std::to_string(q) + ";"; }
                    s += " }\n";
                } else {
                    s += "    carry" + std::to_string(n.a) + " = " + V(n.b) + ";\n";
                }
                e = "float4(0.0f)";
                break;
            case Op::LoopCarryResult: e = TileMatrix(n.a) ? FromMatrixText("mc" + std::to_string(n.a), g_tile.t.owner[n.a], i, s) : "carry" + std::to_string(n.a); break;
            case Op::Then: e = V(n.a); break;
            case Op::BufLoad: case Op::BufStore: case Op::BufAtomic: e = MemoryOp(n, i, inputs.size() - storage, storage, s); break;
            case Op::MatMulAcc: e = MatMulOp(n, s); break;
            case Op::MatMulTile: e = TileMatrix(i) ? TileSimdgroup(nodes, n, i, s) : TileOp(n, i, s); break;
            case Op::RayQuery: e = RayQueryOp(n, i, s); break;
            case Op::Fma: case Op::TensorMatMul: break; // (software-only fused op; a tensor kernel is emitted whole)
            case Op::Interlock: e = "float4(0.0f)"; break; // (the raster order group on the heap does it)
            case Op::SubgroupAdd: // simd_sum / simd_prefix_inclusive_sum (Apple: 32-lane simdgroups)
                e = n.dx == 1 ? "as_type<float4>(" + std::string(n.dy == 1 ? "simd_prefix_inclusive_sum" : "simd_sum") + "(as_type<uint4>(" + V(n.a) + ")))"
                              : std::string(n.dy == 1 ? "simd_prefix_inclusive_sum" : "simd_sum") + "(" + V(n.a) + ")";
                break;
            case Op::Fwidth: e = fragment ? "fwidth(" + V(n.a) + ")" : std::string("float4(0.0f)"); break;
            case Op::Varying: e = n.input < varyings ? "frag.v" + std::to_string(n.input) : std::string("float4(0.0f)"); break;
            case Op::SampleNearest: {
                const std::string k = std::to_string(n.input), a = V(n.a);
                if (isNative(n.input)) {
                    e = "nt.t[o" + k + "].read(uint2(clamp(int(floor(" + a + ".x * float(w" + k + "))), 0, w" + k + " - 1), clamp(int(floor(" + a + ".y * float(h" + k +
                        "))), 0, h" + k + " - 1)), 0)";
                    break;
                }
                e = std::string(Fetch(inputs[n.input])) + "(heap, o" + k + ", w" + k + ", clamp(int(floor(" + a + ".x * float(w" + k + "))), 0, w" + k +
                    " - 1), clamp(int(floor(" + a + ".y * float(h" + k + "))), 0, h" + k + " - 1))";
                break;
            }
            case Op::Clip: // the value passes through; the discard waits until the end (derivatives stay valid)
                e = V(n.b);
                if (fragment) { clips.push_back(V(n.a)); }
                break;
            case Op::Instance: case Op::Corner: case Op::Attribute: case Op::InstanceId: case Op::Count: e = "float4(0.0f)"; break;
        }
        s += "    const float4 " + V(i) + " = " + e + ";\n";
    }
    const std::string r = V(graph.root);
    for (const std::string& c : clips) { s += "    if (" + c + ".x < 0.0f) { discard_fragment(); }\n"; }
    if (fragment) { return s + "    return " + r + ";\n}\n"; }
    if (compute) { return s + "}\n"; } // effects only: no image
    s += "    const uint at = outOff + (gid.y * outW + gid.x) * " + std::to_string(HeapWordsPerPixel(output)) + "u;\n";
    if (output == Format::RGBA8) {
        s += "    heap[at] = pack_float_to_unorm4x8(" + r + ");\n"; // clamps to 0..1 and rounds, like RoundTo<RGBA8>
    } else if (output == Format::RGBA16F) {
        // Beyond the half range: clamp to the largest half (as on WebGPU).
        s += "    const float4 c = clamp(" + r + ", float4(-65504.0f), float4(65504.0f));\n";
        s += "    heap[at] = as_type<uint>(half2(c.xy));\n    heap[at + 1u] = as_type<uint>(half2(c.zw));\n";
    } else {
        s += "    heap[at] = as_type<uint>(" + r + ".x); heap[at + 1u] = as_type<uint>(" + r + ".y);\n";
        s += "    heap[at + 2u] = as_type<uint>(" + r + ".z); heap[at + 3u] = as_type<uint>(" + r + ".w);\n";
    }
    s += "}\n";
    return s;
}


/// Vertex stage of an instanced raster: quad = vertex / 6, corner = vertex % 6 ((-1,-1) (1,-1) (1,1) / (-1,-1) (1,1)
/// (-1,1)); the instance record starts at P(0) + quad * P(3) words. The vertex program's nodes are lowered like the
/// fragment ones (SpirvEmitter.cpp's KernelEmitter::Vertex is the reference).
/// Mesh pass: the draw's record at P(0) + instance * (P(3) & 0xffff), the vertex's attributes at vertex * (P(3) >> 16)
/// (absolute heap words, HeapLayout.hpp); the program's output is clip space, y negated as for the pixel path.
std::string VertexStage(const KernelGraph& g, std::uint32_t varyings, bool mesh, std::size_t inputs, std::size_t storage) {
    const auto& nodes = g.Nodes();
    std::vector<bool> live(nodes.size(), false);
    for (std::uint32_t o : g.outputs) { live[o] = true; }
    for (std::size_t i = nodes.size(); i-- > 0;) {
        if (!live[i]) { continue; }
        for (std::uint32_t o : {nodes[i].a, nodes[i].b, nodes[i].c, nodes[i].d, nodes[i].base}) {
            if (o != kNone) { live[o] = true; }
        }
    }
    std::string s;
    s += "\nstruct VOut {\n    float4 position [[position, invariant]];\n"; // (invariant: pre-pass and lit pass positions agree to the bit)
    for (std::uint32_t i = 0; i < varyings; ++i) { s += "    float4 v" + std::to_string(i) + (i >= g.flatFrom ? " [[flat]];\n" : ";\n"); }
    if (mesh) { // instance_id includes the draw's baseInstance (= the draw number), vertex_id its vertexStart
        s += "};\n\nvertex VOut vs(const device uint* heap [[buffer(0)]], constant uint4& root [[buffer(1)]], uint vertexId [[vertex_id]], "
             "uint instanceId [[instance_id]]) {\n";
        s += "    const uint rec = P(0u) + (instanceId >> 16u) * (P(3u) & 0xffffu); const float iid = float(instanceId & 0xffffu); // draw << 16 | copy\n";
        s += "    const uint att = vertexId * (P(3u) >> 16u);\n";
        s += "    const float cx = 0.0f; const float cy = 0.0f;\n";
    } else {
        s += "};\n\nvertex VOut vs(const device uint* heap [[buffer(0)]], constant uint4& root [[buffer(1)]], uint vertexId [[vertex_id]]) {\n";
        s += "    const uint quad = vertexId / 6u; const uint corner = vertexId % 6u;\n";
        s += "    const uint rec = P(0u) + quad * P(3u);\n";
        s += "    const float cx = select(-1.0f, 1.0f, corner == 1u || corner == 2u || corner == 4u);\n";
        s += "    const float cy = select(-1.0f, 1.0f, corner == 2u || corner == 4u || corner == 5u);\n";
    }
    for (std::size_t b = 0; b < storage && b < inputs; ++b) { // the pass's storage buffers (read only here)
        const std::string k = std::to_string(inputs - storage + b);
        s += "    const uint o" + k + " = P(" + std::to_string(4 + 4 * (inputs - storage + b)) + "u); const int w" + k + " = int(P(" + std::to_string(5 + 4 * (inputs - storage + b)) + "u));\n";
    }
    static const char* kXyzw = "xyzw";
    const LoopInfo loopInfo = AnalyseLoops(g);
    for (const EmitStep& step : EmissionOrder(g, live, loopInfo)) {
        if (step.kind != EmitStep::Node) { s += LoopText(nodes, loopInfo, step); continue; }
        const std::uint32_t i = step.id;
        const Node& n = nodes[i];
        std::string e;
        switch (n.op) {
            case Op::Const: e = NeedsBits(n.value) ? "as_type<float4>(" + UintConst(n.value) + ")" : "float4(" + Num(n.value[0]) + ", " + Num(n.value[1]) + ", " + Num(n.value[2]) + ", " + Num(n.value[3]) + ")"; break;
            case Op::Instance: e = "float4(F(heap, rec + " + std::to_string(n.input) + "u))"; break;
            case Op::Corner: e = "float4(cx, cy, 0.0f, 0.0f)"; break;
            case Op::Attribute: e = "float4(F(heap, att + " + std::to_string(n.input) + "u))"; break;
            case Op::InstanceId: e = mesh ? "float4(iid)" : "float4(0.0f)"; break;
            case Op::Add: e = V(n.a) + " + " + V(n.b); break;
            case Op::Sub: e = V(n.a) + " - " + V(n.b); break;
            case Op::Mul: e = V(n.a) + " * " + V(n.b); break;
            case Op::Div: e = V(n.a) + " / " + V(n.b); break;
            case Op::Min: e = "min(" + V(n.a) + ", " + V(n.b) + ")"; break;
            case Op::Max: e = "max(" + V(n.a) + ", " + V(n.b) + ")"; break;
            case Op::Pow: e = "pow(" + V(n.a) + ", " + V(n.b) + ")"; break;
            case Op::Neg: e = "-" + V(n.a); break;
            case Op::Abs: e = "abs(" + V(n.a) + ")"; break;
            case Op::Floor: e = "floor(" + V(n.a) + ")"; break;
            case Op::Fract: e = "fract(" + V(n.a) + ")"; break;
            case Op::Sqrt: e = "sqrt(" + V(n.a) + ")"; break;
            case Op::Exp: e = "exp(" + V(n.a) + ")"; break;
            case Op::Log: e = "log(" + V(n.a) + ")"; break;
            case Op::Sin: e = "sin(" + V(n.a) + ")"; break;
            case Op::Cos: e = "cos(" + V(n.a) + ")"; break;
            case Op::Less: e = "select(float4(0.0f), float4(1.0f), " + V(n.a) + " < " + V(n.b) + ")"; break;
            case Op::Select: e = "select(" + V(n.c) + ", " + V(n.b) + ", " + V(n.a) + " > float4(0.0f))"; break;
            case Op::Mix: e = V(n.a) + " + (" + V(n.b) + " - " + V(n.a) + ") * " + V(n.c); break;
            case Op::Dot3: e = "float4(dot(" + V(n.a) + ".xyz, " + V(n.b) + ".xyz))"; break;
            case Op::Dot4: e = "float4(dot(" + V(n.a) + ", " + V(n.b) + "))"; break;
            case Op::Swizzle: e = V(n.a) + "." + std::string{kXyzw[n.swz[0]], kXyzw[n.swz[1]], kXyzw[n.swz[2]], kXyzw[n.swz[3]]}; break;
            case Op::Combine: e = "float4(" + V(n.a) + ".x, " + V(n.b) + ".x, " + V(n.c) + ".x, " + V(n.d) + ".x)"; break;
            case Op::Atan2: e = "atan2(" + V(n.a) + ", " + V(n.b) + ")"; break;
            case Op::IAdd: case Op::ISub: case Op::IMul: case Op::IAnd: case Op::IOr: case Op::IXor: case Op::IShl: case Op::IShr: case Op::IDiv: case Op::IMod:
            case Op::ToInt: case Op::ToFloat: e = IntExpr(nodes, n); break;
            case Op::PackHalf2: e = "float4(as_type<float>(as_type<uint>(half2(" + V(n.a) + ".xy))), 0.0f, 0.0f, 0.0f)"; break;
            case Op::UnpackHalf2: e = "float4(float2(as_type<half2>(as_type<uint>(" + V(n.a) + ".x))), 0.0f, 0.0f)"; break;
            case Op::LoopStart: e = "acc" + std::to_string(i); break;
            case Op::LoopIndex: e = "float4(float(i" + std::to_string(n.a) + "))"; break;
            case Op::LoopEnd: e = "acc" + std::to_string(n.a); break;
            case Op::LoopCarry: e = "(i" + std::to_string(n.a) + " == 0 ? " + V(n.b) + " : carry" + std::to_string(i) + ")"; break;
            case Op::LoopCarryNext: s += "    carry" + std::to_string(n.a) + " = " + V(n.b) + ";\n"; e = "float4(0.0f)"; break;
            case Op::LoopCarryResult: e = "carry" + std::to_string(n.a); break;
            case Op::Then: e = V(n.a); break;
            case Op::BufLoad: case Op::BufStore: case Op::BufAtomic: e = MemoryOp(n, i, inputs - storage, storage, s); break; // (loads only: Renderer)
            default: e = "float4(0.0f)"; break; // pixels, textures, varyings, uniforms: not available to vertex programs
        }
        s += "    const float4 " + V(i) + " = " + e + ";\n";
    }
    const std::string pos = V(g.outputs.at(0));
    if (mesh) {
        s += "    VOut o;\n    o.position = float4(" + pos + ".x, -" + pos + ".y, " + pos + ".z, " + pos + ".w);\n";
    } else {
        s += "    const float2 ndc = " + pos + ".xy / float2(float(P(1u)), float(P(2u))) * 2.0f - 1.0f;\n";
        s += "    VOut o;\n    o.position = float4(ndc.x, -ndc.y, 0.0f, 1.0f);\n";
    }
    for (std::uint32_t i = 0; i < varyings && i + 1 < g.outputs.size(); ++i) { s += "    o.v" + std::to_string(i) + " = " + V(g.outputs[i + 1]) + ";\n"; }
    s += "    return o;\n}\n\n";
    return s;
}

} // namespace

std::string TensorMatMulMsl(std::uint32_t m, std::uint32_t n, std::uint32_t k, std::uint32_t a, std::uint32_t b, std::uint32_t c, bool add, bool relaxed, bool halfInputs) {
    // One threadgroup of 64 threads (2 simdgroups) per 64 x 32 tile of C; the tensor op runs the whole K (MPP picks the
    // inner tiling and uses the neural accelerators where the GPU has them). Row-major fp32 tensors over the heap: a
    // tensor's x extent is its row length. a, b, c: the parameter-block slots of the three storage buffers.
    auto u = [](std::uint32_t v) { return std::to_string(v); };
    std::string s = "#include <metal_stdlib>\n#include <MetalPerformancePrimitives/MetalPerformancePrimitives.h>\nusing namespace metal;\nusing namespace mpp::tensor_ops;\n";
    s += "#define P(k) heap[root.x + (k)]\n"; // (not P(x): the parameter would replace root.x)
    s += "kernel void kmain(device uint* heap [[buffer(0)]], constant uint4& root [[buffer(1)]], uint2 tg [[threadgroup_position_in_grid]]) {\n";
    const std::string in = halfInputs ? "half" : "float"; // (fp16 inputs: what the M5's neural accelerators take)
    s += "    device " + in + "* A = (device " + in + "*)(heap + P(" + u(4 + 4 * a) + "u));\n";
    s += "    device " + in + "* B = (device " + in + "*)(heap + P(" + u(4 + 4 * b) + "u));\n";
    s += "    device float* C = (device float*)(heap + P(" + u(4 + 4 * c) + "u));\n";
    s += "    auto mA = tensor(A, dextents<int, 2>{" + u(k) + ", " + u(m) + "}, array<int, 2>{1, " + u(k) + "});\n";
    s += "    auto mB = tensor(B, dextents<int, 2>{" + u(n) + ", " + u(k) + "}, array<int, 2>{1, " + u(n) + "});\n";
    s += "    auto mC = tensor(C, dextents<int, 2>{" + u(n) + ", " + u(m) + "}, array<int, 2>{1, " + u(n) + "});\n";
    s += "    auto tA = mA.slice(0, int(tg.y) * 64);\n    auto tB = mB.slice(int(tg.x) * 32, 0);\n    auto tC = mC.slice(int(tg.x) * 32, int(tg.y) * 64);\n";
    s += "    constexpr auto desc = matmul2d_descriptor(64, 32, " + u(k) + ", false, false, " + (relaxed ? "true" : "false") + ", matmul2d_descriptor::mode::" +
         (add ? "multiply_accumulate" : "multiply") + ");\n";
    s += "    matmul2d<desc, execution_simdgroups<2>> op;\n    op.run(tA, tB, tC);\n}\n";
    return s;
}

std::string EmitKernelMsl(const KernelGraph& graph, std::span<const Format> inputs, Format output, std::size_t storage, bool compute, std::uint32_t native) {
    for (const Node& node : graph.Nodes()) { // a tensor-op matrix multiply is the whole kernel
        if (node.op != Op::TensorMatMul || !compute) { continue; }
        const std::uint32_t buffers = std::bit_cast<std::uint32_t>(node.value[3]), images = std::uint32_t(inputs.size() - storage);
        return TensorMatMulMsl(std::bit_cast<std::uint32_t>(node.value[0]), std::bit_cast<std::uint32_t>(node.value[1]), std::bit_cast<std::uint32_t>(node.value[2]),
                               images + (buffers & 255u), images + ((buffers >> 8) & 255u), images + ((buffers >> 16) & 255u), (node.dy & 1) != 0, (node.dy & 2) != 0,
                               (node.dy & 4) != 0);
    }
    g_shared = {compute ? graph.sharedWords : 0u, 0u, &graph};
    return Emit(graph, inputs, output, false, 0, nullptr, false, storage, compute, native);
}
std::string EmitRasterMsl(const KernelGraph& program, std::span<const Format> textures, std::uint32_t varyings, const KernelGraph* vertexProgram, bool mesh,
                          std::uint32_t native, std::uint32_t storage, bool points) {
    g_shared = {}; // (raster programs: no workgroup memory)
    std::string s = Emit(program, textures, Format::RGBA32F, true, varyings, vertexProgram, mesh, storage, false, native);
    if (points && mesh) { // Topology::Points: the vertex stage returns VOut plus [[point_size]] (the fragment's VOut matches by name)
        std::string p = "struct VOutP {\n    float4 position [[position]];\n    float ps [[point_size]];\n";
        for (std::uint32_t i = 0; i < varyings; ++i) { p += "    float4 v" + std::to_string(i) + (vertexProgram && i >= vertexProgram->flatFrom ? " [[flat]];\n" : ";\n"); }
        p += "};\n\n";
        const std::size_t at = s.find("vertex VOut vs(");
        if (at != std::string::npos) { s.replace(at, 15, p + "vertex VOutP vs("); }
        const std::size_t o = s.find("    VOut o;\n", at);
        if (o != std::string::npos) { s.replace(o, 12, "    VOutP o;\n    o.ps = 1.0f;\n"); }
    }
    return s;
}

// ---------------------------------------------------------------------------------------------- fixed shaders

const char* const kMslRaster = R"(// Raster step (port of shaders/Raster.slang): vertex pulling and texture sampling from the heap.
#include <metal_stdlib>
using namespace metal;

#define P(k) heap[root.x + (k)]
static inline float F(const device uint* heap, uint i) { return as_type<float>(heap[i]); }

struct VOut {
    float4 position [[position]];
    float4 colour;
    float2 uv;
};

vertex VOut vs(const device uint* heap [[buffer(0)]], constant uint4& root [[buffer(1)]], uint vertexId [[vertex_id]]) {
    const uint b = P(0u) + vertexId * 8u;
    const float2 size = float2(float(P(1u)), float(P(2u)));
    // Target pixels (row 0 = first image row) to clip space; Metal's clip y points up: flip, so image row r is
    // still framebuffer row r.
    const float2 ndc = float2(F(heap, b), F(heap, b + 1u)) / size * 2.0f - 1.0f;
    VOut o;
    o.position = float4(ndc.x, -ndc.y, 0.0f, 1.0f);
    o.uv = float2(F(heap, b + 2u), F(heap, b + 3u));
    o.colour = float4(F(heap, b + 4u), F(heap, b + 5u), F(heap, b + 6u), F(heap, b + 7u));
    return o;
}

static float4 texel(const device uint* heap, uint fmt, uint off, int w, int x, int y) {
    const uint pixel = uint(y * w + x);
    if (fmt == 1u) { return unpack_unorm4x8_to_float(heap[off + pixel]); }
    if (fmt == 2u) { return float4(float2(as_type<half2>(heap[off + pixel * 2u])), float2(as_type<half2>(heap[off + pixel * 2u + 1u]))); }
    const uint f = off + pixel * 4u;
    return float4(F(heap, f), F(heap, f + 1u), F(heap, f + 2u), F(heap, f + 3u));
}

fragment float4 fs(VOut i [[stage_in]], const device uint* heap [[buffer(0)]], constant uint4& root [[buffer(1)]]) {
    const uint fmt = P(6u);
    const int w = int(P(4u));
    const int h = int(P(5u));
    // Derivatives first, in uniform control flow. Min/mag choice as on the other backends.
    const float2 dx = dfdx(i.uv) * float2(float(w), float(h));
    const float2 dy = dfdy(i.uv) * float2(float(w), float(h));
    if (fmt == 0u) { return i.colour; }
    const uint off = P(3u);
    const bool minified = max(dx.x * dx.x + dy.x * dy.x, dx.y * dx.y + dy.y * dy.y) > 1.0f;
    const bool useLinear = ((P(7u) >> (minified ? 1u : 0u)) & 1u) != 0u;
    float4 t;
    if (!useLinear) {
        const int x = clamp(int(floor(i.uv.x * float(w))), 0, w - 1);
        const int y = clamp(int(floor(i.uv.y * float(h))), 0, h - 1);
        t = texel(heap, fmt, off, w, x, y);
    } else {
        const float fx = i.uv.x * float(w) - 0.5f;
        const float fy = i.uv.y * float(h) - 0.5f;
        const float flx = floor(fx);
        const float fly = floor(fy);
        const float ax = fx - flx;
        const float ay = fy - fly;
        const int x0 = clamp(int(flx), 0, w - 1);
        const int x1 = clamp(int(flx) + 1, 0, w - 1);
        const int y0 = clamp(int(fly), 0, h - 1);
        const int y1 = clamp(int(fly) + 1, 0, h - 1);
        const float4 top = mix(texel(heap, fmt, off, w, x0, y0), texel(heap, fmt, off, w, x1, y0), ax);
        const float4 bot = mix(texel(heap, fmt, off, w, x0, y1), texel(heap, fmt, off, w, x1, y1), ax);
        t = mix(top, bot, ay);
    }
    return i.colour * t;
}
)";

const char* const kMslPack = R"(// Render target -> heap at the target's format.
#include <metal_stdlib>
using namespace metal;

kernel void kmain(device uint* heap [[buffer(0)]], constant uint4& root [[buffer(1)]], texture2d<float, access::read> rt [[texture(0)]],
                  uint2 gid [[thread_position_in_grid]]) {
    if (gid.x >= root.y || gid.y >= root.z) { return; }
    const float4 c = rt.read(gid);
    const uint pixel = gid.y * root.y + gid.x;
    if (root.w == 1u) {
        heap[root.x + pixel] = pack_float_to_unorm4x8(c);
    } else if (root.w == 2u) {
        const float4 h = clamp(c, float4(-65504.0f), float4(65504.0f));
        heap[root.x + pixel * 2u] = as_type<uint>(half2(h.xy));
        heap[root.x + pixel * 2u + 1u] = as_type<uint>(half2(h.zw));
    } else {
        const uint at = root.x + pixel * 4u;
        heap[at] = as_type<uint>(c.x); heap[at + 1u] = as_type<uint>(c.y);
        heap[at + 2u] = as_type<uint>(c.z); heap[at + 3u] = as_type<uint>(c.w);
    }
}
)";

const char* const kMslPresent = R"(// Heap image -> drawable: bilinear scale into the letterbox viewport, row 0 (bottom) to the top, sRGB-encoded.
#include <metal_stdlib>
using namespace metal;

struct VOut { float4 position [[position]]; float2 uv; };

vertex VOut vs(uint vertexId [[vertex_id]]) {
    const float2 p = float2(float((vertexId << 1u) & 2u), float(vertexId & 2u)); // (0,0) (2,0) (0,2): one triangle covers the viewport
    VOut o;
    o.position = float4(p * 2.0f - 1.0f, 0.0f, 1.0f);
    o.uv = p; // uv.y = 0 at the bottom of the viewport
    return o;
}

static float4 texel(const device uint* heap, uint4 root, int x, int y) {
    const int w = int(root.y);
    const uint pixel = uint(y * w + x);
    if (root.w == 1u) { return unpack_unorm4x8_to_float(heap[root.x + pixel]); }
    if (root.w == 2u) { return float4(float2(as_type<half2>(heap[root.x + pixel * 2u])), float2(as_type<half2>(heap[root.x + pixel * 2u + 1u]))); }
    const uint f = root.x + pixel * 4u;
    return float4(as_type<float>(heap[f]), as_type<float>(heap[f + 1u]), as_type<float>(heap[f + 2u]), as_type<float>(heap[f + 3u]));
}

static float3 encode(float3 v) { // linear -> sRGB (LINEAR_OUT: the drawable is sRGB, the GPU encodes on write)
#if defined(LINEAR_OUT)
    return clamp(v, float3(0.0f), float3(1.0f));
#else
    const float3 c = clamp(v, float3(0.0f), float3(1.0f));
    return select(1.055f * pow(c, float3(1.0f / 2.4f)) - 0.055f, c * 12.92f, c <= float3(0.0031308f));
#endif
}

fragment float4 fs(VOut i [[stage_in]], const device uint* heap [[buffer(0)]], constant uint4& root [[buffer(1)]]) {
    const int w = int(root.y);
    const int h = int(root.z);
    const float fx = i.uv.x * float(w) - 0.5f;
    const float fy = i.uv.y * float(h) - 0.5f; // our row 0 is the bottom, as uv.y = 0 is
    const float lx = floor(fx);
    const float ly = floor(fy);
    const int x0 = clamp(int(lx), 0, w - 1);
    const int x1 = clamp(int(lx) + 1, 0, w - 1);
    const int y0 = clamp(int(ly), 0, h - 1);
    const int y1 = clamp(int(ly) + 1, 0, h - 1);
    const float4 top = mix(texel(heap, root, x0, y0), texel(heap, root, x1, y0), fx - lx);
    const float4 bot = mix(texel(heap, root, x0, y1), texel(heap, root, x1, y1), fx - lx);
    const float4 c = mix(top, bot, fy - ly);
    return float4(encode(c.rgb), 1.0f);
}
)";

const char* const kMslPresentTexture = R"(// Render target -> drawable: as kMslPresent, sampled with the GPU's bilinear filter.
#include <metal_stdlib>
using namespace metal;

struct VOut { float4 position [[position]]; float2 uv; };

vertex VOut vs(uint vertexId [[vertex_id]]) {
    const float2 p = float2(float((vertexId << 1u) & 2u), float(vertexId & 2u));
    VOut o;
    o.position = float4(p * 2.0f - 1.0f, 0.0f, 1.0f);
    o.uv = p; // texture row 0 (image row 0, our bottom) at uv.y = 0, the bottom of the viewport
    return o;
}

static float3 encode(float3 v) { // linear -> sRGB (LINEAR_OUT: the drawable is sRGB, the GPU encodes on write)
#if defined(LINEAR_OUT)
    return clamp(v, float3(0.0f), float3(1.0f));
#else
    const float3 c = clamp(v, float3(0.0f), float3(1.0f));
    return select(1.055f * pow(c, float3(1.0f / 2.4f)) - 0.055f, c * 12.92f, c <= float3(0.0031308f));
#endif
}

fragment float4 fs(VOut i [[stage_in]], texture2d<float> image [[texture(0)]]) {
    constexpr sampler bilinear(filter::linear, address::clamp_to_edge);
    return float4(encode(image.sample(bilinear, i.uv).rgb), 1.0f);
}
)";

const char* const kMslLoad = R"(// Heap image -> render target, texel for texel (the start of a draw onto a base image).
#include <metal_stdlib>
using namespace metal;

struct VOut { float4 position [[position]]; };

vertex VOut vs(uint vertexId [[vertex_id]]) {
    const float2 p = float2(float((vertexId << 1u) & 2u), float(vertexId & 2u));
    VOut o;
    o.position = float4(p * 2.0f - 1.0f, 0.0f, 1.0f);
    return o;
}

fragment float4 fs(VOut i [[stage_in]], const device uint* heap [[buffer(0)]], constant uint4& root [[buffer(1)]]) {
    const uint pixel = uint(i.position.y) * root.y + uint(i.position.x); // framebuffer row r = image row r
    if (root.w == 1u) { return unpack_unorm4x8_to_float(heap[root.x + pixel]); }
    if (root.w == 2u) { return float4(float2(as_type<half2>(heap[root.x + pixel * 2u])), float2(as_type<half2>(heap[root.x + pixel * 2u + 1u]))); }
    const uint f = root.x + pixel * 4u;
    return float4(as_type<float>(heap[f]), as_type<float>(heap[f + 1u]), as_type<float>(heap[f + 2u]), as_type<float>(heap[f + 3u]));
}
)";

} // namespace macro::gfx
