// WGSL emitter for kernel graphs (WebGPU). Text, one `let` per live graph node - the same lowering as the SPIR-V
// emitter (SpirvEmitter.cpp), which is the reference for every case below. Generated code is meant to be readable:
// MACRO_RENDER_DEBUG=2 prints it.
#include <algorithm>
#include <array>
#include "WgslEmitter.hpp"
#include <bit>
#include <cmath>
#include <cstdio>
#include "HeapLayout.hpp"

namespace macro::gfx {

namespace { bool g_subgroups = false; } // (SetWgslSubgroups)

namespace {

std::string Num(float v) { // an f32 literal; WGSL has no inf/nan literals
    if (!std::isfinite(v)) {
        char buf[48];
        // (through a uniform: Tint evaluates bitcast<f32>(constant) at compile time and rejects a NaN / inf result)
        std::snprintf(buf, sizeof(buf), "bitcast<f32>(0x%08xu | (root.w & 0u))", std::bit_cast<std::uint32_t>(v));
        return buf;
    }
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.9g", v);
    return std::string(buf) + "f";
}

std::string V(std::uint32_t id) { return "v" + std::to_string(id); }

/// Workgroup memory of the kernel being emitted (KernelContext::Shared): size and what happened since the last barrier
/// (1 read, 2 written). (Static: kernels are emitted one at a time.)
struct SharedState { std::uint32_t words = 0, pending = 0; const KernelGraph* graph = nullptr; } g_shared;
constexpr const char* kBarrier = "    workgroupBarrier();\n";

/// The text around a loop body (KernelContext::Loop): "acc<S>" carries the value, "i<S>" counts.
std::string LoopText(const std::vector<Node>& nodes, const LoopInfo& loops, const EmitStep& step) {
    const std::string id = std::to_string(step.id);
    const Node& end = nodes[loops.end[step.id]];
    const bool barriers = g_shared.words > 0 && end.d == kNone && g_shared.graph && LoopWritesShared(*g_shared.graph, loops, step.id); // (fixed loops only)
    if (step.kind == EmitStep::Open) {
        const std::string before = g_shared.words > 0 && g_shared.pending ? kBarrier : ""; // (once, before the loop)
        if (g_shared.words > 0) { g_shared.pending = 0; }
        (void)barriers;
        std::string carries; // (KernelContext::Loop with several accs: the others, set in the first iteration)
        for (std::uint32_t c = step.id + 1; c < nodes.size(); ++c) { if (nodes[c].op == Op::LoopCarry && nodes[c].a == step.id) { carries += "    var carry" + std::to_string(c) + ": vec4f;\n"; } }
        return before + carries + "    var acc" + id + " = " + V(nodes[step.id].a) + ";\n    for (var i" + id + " = 0; i" + id + " < " + std::to_string(nodes[step.id].dx) + "; i" + id + "++) {\n" +
               (barriers ? kBarrier : "");
    }
    const std::string keep = end.d == kNone ? std::string() : "    if (!(" + V(end.d) + ".x > 0" + std::string(".0") + ")) { break; }\n"; // LoopWhile
    const std::string sync = barriers && g_shared.pending ? kBarrier : "";
    if (barriers) { g_shared.pending = 0; }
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
std::string UintConst(const std::array<float, 4>& v) { return "vec4u(" + Hex(v[0]) + ", " + Hex(v[1]) + ", " + Hex(v[2]) + ", " + Hex(v[3]) + ")"; }
/// A bit-pattern constant as vec4f: a NaN / inf pattern goes through the root uniform (Tint folds a constant
/// bitcast<vec4f> and refuses non-finite results: "value -nan cannot be represented as 'f32'" - a 0xfffffff0 index
/// sentinel broke a kernel in Chrome 14x).
std::string BitsConst(const std::array<float, 4>& v) {
    for (float x : v) {
        if (!std::isfinite(x)) { return "bitcast<vec4f>(" + UintConst(v) + " | vec4u(root.w & 0u))"; }
    }
    return "bitcast<vec4f>(" + UintConst(v) + ")";
}
/// An operand of an integer op as unsigned bits (constants as uint literals: denormal float literals may be flushed).
std::string UintOf(const std::vector<Node>& nodes, std::uint32_t id) {
    return nodes[id].op == Op::Const ? UintConst(nodes[id].value) : "bitcast<vec4u>(" + V(id) + ")";
}
/// Integer ops (Kernel.hpp): bits in, bits out.
std::string IntExpr(const std::vector<Node>& nodes, const Node& n) {
    if (n.op == Op::ToInt) { return "bitcast<vec4f>(vec4u(vec4i(" + V(n.a) + ")))"; }
    if (n.op == Op::ToFloat) { return "vec4f(vec4i(" + UintOf(nodes, n.a) + "))"; }
    const std::string a = UintOf(nodes, n.a), b = UintOf(nodes, n.b);
    const char* op = n.op == Op::IAdd ? " + " : n.op == Op::ISub ? " - " : n.op == Op::IMul ? " * " : n.op == Op::IAnd ? " & " : n.op == Op::IOr ? " | " : n.op == Op::IXor ? " ^ " : n.op == Op::IShl ? " << " : " >> ";
    if (n.op == Op::IShl || n.op == Op::IShr) { return "bitcast<vec4f>(" + a + op + "(" + b + " & vec4u(31u)))"; }
    if (n.op == Op::IDiv || n.op == Op::IMod) { return "bitcast<vec4f>(select(" + a + (n.op == Op::IDiv ? " / " : " % ") + "max(" + b + ", vec4u(1u)), vec4u(0u), " + b + " == vec4u(0u)))"; }
    return "bitcast<vec4f>(" + a + op + b + ")";
}

/// Storage buffer ops (KernelContext::Load / Store / Atomic), as statements before the node's `let`; same rules as
/// the SPIR-V emitter (branch-free bounds: out-of-range addresses become heap word 0, the sink).
/// KernelContext::MatMulAcc, portable form (WebGPU has no matrix units yet): thread l computes C[l / 4][4 (l % 4) ..].
std::string MatMulOp(const Node& n, std::string& s) {
    if (g_shared.words == 0) { return "vec4f(0.0)"; }
    if (g_shared.pending) { s += kBarrier; }
    g_shared.pending = 3;
    const std::string A = std::to_string(std::bit_cast<std::uint32_t>(n.value[0])), B = std::to_string(std::bit_cast<std::uint32_t>(n.value[1])),
                      C = std::to_string(std::bit_cast<std::uint32_t>(n.value[2])), K = std::to_string(n.dx);
    s += "    { let ml = gid.x & 63u; let mr = ml >> 2u; let mc = (ml & 3u) * 4u;\n"
         "      for (var i = 0u; i < 4u; i++) {\n"
         "        var sum = bitcast<f32>(sh[" + C + "u + mr * 16u + mc + i]);\n"
         "        for (var kk = 0u; kk < " + K + "u; kk++) { sum += bitcast<f32>(sh[" + A + "u + mr * " + K + "u + kk]) * bitcast<f32>(sh[" + B + "u + kk * 16u + mc + i]); }\n"
         "        sh[" + C + "u + mr * 16u + mc + i] = bitcast<u32>(sum);\n"
         "      } }\n";
    return "vec4f(0.0)";
}

/// KernelContext::MatMulTile, portable: thread l adds row l / 4 of A times columns 4 (l % 4) .. + 3 of B to its float4.
std::string TileOp(const Node& n, std::uint32_t id, std::string& s) {
    if (g_shared.words == 0) { return V(n.a); }
    if (g_shared.pending & 2u) { s += kBarrier, g_shared.pending = 0; }
    g_shared.pending |= 1u;
    const std::string t = "t" + std::to_string(id), A = std::to_string(std::bit_cast<std::uint32_t>(n.value[0])),
                      B = std::to_string(std::bit_cast<std::uint32_t>(n.value[1])), K = std::to_string(n.dx);
    s += "    var " + t + " = " + V(n.a) + ";\n";
    s += "    { let ml = gid.x & 63u; let mr = ml >> 2u; let mc = (ml & 3u) * 4u;\n"
         "      for (var kk = 0u; kk < " + K + "u; kk++) {\n"
         "        let b = " + B + "u + kk * 16u + mc;\n"
         "        " + t + " += vec4f(bitcast<f32>(sh[b]), bitcast<f32>(sh[b + 1u]), bitcast<f32>(sh[b + 2u]), bitcast<f32>(sh[b + 3u])) * bitcast<f32>(sh[" + A + "u + mr * " + K + "u + kk]);\n"
         "      } }\n";
    return t;
}

std::string MemoryOp(const Node& n, std::uint32_t id, std::size_t images, std::size_t storage, std::string& s) {
    if (n.input == std::uint8_t(KernelContext::kShared) && g_shared.words > 0) { // workgroup memory (+1 sink word)
        const bool load = n.op == Op::BufLoad, store = n.op == Op::BufStore;
        if ((load && (g_shared.pending & 2)) || (!load && (g_shared.pending & 1))) { s += kBarrier, g_shared.pending = 0; }
        g_shared.pending |= load ? 1u : store ? 2u : 3u;
        const std::string t = "m" + std::to_string(id), w = std::to_string(g_shared.words);
        s += "    let " + t + "i = bitcast<u32>(" + V(n.a) + ".x);\n";
        const auto at = [&](std::uint32_t c) {
            const std::string i = t + "i + " + std::to_string(c) + "u";
            return n.base != kNone ? "(" + i + ")" : "select(" + w + "u, " + i + ", " + i + " < " + w + "u)";
        };
        if (load) {
            const std::uint32_t count = n.dx == 1 ? 1u : 4u;
            std::string out = "vec4f(";
            for (std::uint32_t c = 0; c < count; ++c) {
                const std::string i = t + "i + " + std::to_string(c) + "u";
                s += "    let " + t + "r" + std::to_string(c) + " = " + (n.base != kNone ? "sh[" + at(c) + "]" : "select(0u, sh[" + at(c) + "], " + i + " < " + w + "u)") + ";\n";
                out += (c ? ", " : "") + std::string("bitcast<f32>(") + t + "r" + std::to_string(c) + ")";
            }
            return count == 1 ? "vec4f(bitcast<f32>(" + t + "r0))" : out + ")";
        }
        static const char* kXyzw = "xyzw";
        if (store) {
            for (std::uint32_t c = 0; c < std::uint32_t(n.dx); ++c) { s += "    sh[" + at(c) + "] = bitcast<u32>(" + V(n.b) + "." + kXyzw[c] + ");\n"; }
            return "vec4f(0.0f)";
        }
        return "vec4f(0.0f)"; // (workgroup atomics: TODO - sh is not atomic<u32> here)
    }
    if (n.input >= storage) { return "vec4f(0.0f)"; }
    const std::string k = std::to_string(images + n.input), t = "m" + std::to_string(id);
    static const char* kXyzw = "xyzw";
    s += "    let " + t + "i = bitcast<u32>(" + V(n.a) + ".x); let " + t + "w = u32(w" + k + ");\n";
    const auto ok = [&](std::uint32_t c) {
        if (n.base != kNone) { return std::string("true"); } // proven in range (RangeAnalysis.cpp): no check
        return "(" + t + "i < " + t + "w" + (c ? " && " + std::to_string(c) + "u < " + t + "w - " + t + "i" : std::string()) + ")";
    };
    const auto addr = [&](std::uint32_t c) { return "select(0u, o" + k + " + " + t + "i + " + std::to_string(c) + "u, " + ok(c) + ")"; };
    if (n.op == Op::BufLoad) {
        const std::uint32_t count = n.dx == 1 ? 1u : 4u;
        for (std::uint32_t c = 0; c < count; ++c) { s += "    let " + t + "r" + std::to_string(c) + " = select(0u, heap[" + addr(c) + "], " + ok(c) + ");\n"; }
        if (count == 1) { return "vec4f(bitcast<f32>(" + t + "r0))"; }
        return "vec4f(bitcast<f32>(" + t + "r0), bitcast<f32>(" + t + "r1), bitcast<f32>(" + t + "r2), bitcast<f32>(" + t + "r3))";
    }
    if (n.op == Op::BufStore) {
        for (std::uint32_t c = 0; c < std::uint32_t(n.dx); ++c) { s += "    heap[" + addr(c) + "] = bitcast<u32>(" + V(n.b) + "." + kXyzw[c] + ");\n"; }
        return "vec4f(0.0f)";
    }
    const std::string v = "bitcast<u32>(" + V(n.b) + ".x)";
    const AtomicOp op = AtomicOp(n.dy);
    if (op == AtomicOp::CompareExchange) { // the weak form may fail spuriously: retry until it either swaps or sees another value
        const std::string cmp = "bitcast<u32>(" + V(n.d) + ".x)";
        s += "    var " + t + "o = 0u;\n    loop {\n        let r = atomicCompareExchangeWeak(&heap[" + addr(0) + "], " + cmp + ", " + v +
             ");\n        if (r.exchanged || r.old_value != " + cmp + ") { " + t + "o = r.old_value; break; }\n    }\n";
    } else {
        const char* fn = op == AtomicOp::Add ? "atomicAdd" : op == AtomicOp::Min ? "atomicMin" : op == AtomicOp::Max ? "atomicMax" : op == AtomicOp::And ? "atomicAnd"
                       : op == AtomicOp::Or ? "atomicOr" : op == AtomicOp::Xor ? "atomicXor" : "atomicExchange";
        s += "    let " + t + "o = " + fn + "(&heap[" + addr(0) + "], " + v + ");\n";
    }
    return "vec4f(bitcast<f32>(select(0u, " + t + "o, " + ok(0) + ")))";
}

/// WGSL atomics need an atomic<u32> array: in kernels that use them the heap is declared so, and every plain access
/// becomes atomicLoad / atomicStore (relaxed: compiled to ordinary loads and stores).
std::string AtomicHeap(const std::string& in) {
    std::string s = in;
    const std::string from = "var<storage, read_write> heap : array<u32>;";
    if (const auto at = s.find(from); at != std::string::npos) { s.replace(at, from.size(), "var<storage, read_write> heap : array<atomic<u32>>;"); }
    std::string out;
    std::size_t i = 0;
    while (true) {
        const std::size_t h = s.find("heap[", i);
        if (h == std::string::npos) { out += s.substr(i); break; }
        out += s.substr(i, h - i);
        if (h > 0 && s[h - 1] == '&') { out += "heap["; i = h + 5; continue; } // already an atomic op's pointer
        std::size_t j = h + 5;
        for (int depth = 1; j < s.size() && depth > 0; ++j) { depth += s[j] == '[' ? 1 : s[j] == ']' ? -1 : 0; }
        const std::string access = s.substr(h, j - h); // heap[...]
        if (s.compare(j, 3, " = ") == 0) { // heap[x] = v;  ->  atomicStore(&heap[x], v);
            const std::size_t end = s.find(';', j);
            out += "atomicStore(&" + access + ", " + s.substr(j + 3, end - j - 3) + ")";
            i = end;
        } else {
            out += "atomicLoad(&" + access + ")";
            i = j;
        }
    }
    return out;
}

const char* Fetch(Format f) { return f == Format::SRGBA8 ? "fetchS8" : f == Format::RGBA8 ? "fetch8" : f == Format::RGBA16F ? "fetch16" : "fetch32"; }

// Shared helpers: parameter words and texel decoding (unpack4x8unorm / unpack2x16float / raw floats). Kernels
// bind the heap read_write; raster stages may only read it.
const char* kHeapRW = "@group(0) @binding(0) var<storage, read_write> heap : array<u32>;\n";
const char* kHeapRO = "@group(0) @binding(0) var<storage, read> heap : array<u32>;\n";
const char* kHelpers = R"(@group(0) @binding(1) var<uniform> root : vec4<u32>;

fn P(k : u32) -> u32 { return heap[root.x + k]; }
fn F(i : u32) -> f32 { return bitcast<f32>(heap[i]); }
fn fetch8(off : u32, w : i32, x : i32, y : i32) -> vec4f { return unpack4x8unorm(heap[off + u32(y * w + x)]); }
fn srgbToLinear(c : f32) -> f32 { return select(pow((c + 0.055) / 1.055, 2.4), c / 12.92, c <= 0.04045); }
fn fetchS8(off : u32, w : i32, x : i32, y : i32) -> vec4f {
    let c = unpack4x8unorm(heap[off + u32(y * w + x)]);
    return vec4f(srgbToLinear(c.x), srgbToLinear(c.y), srgbToLinear(c.z), c.w);
}
fn fetch16(off : u32, w : i32, x : i32, y : i32) -> vec4f {
    let i = off + u32(y * w + x) * 2u;
    return vec4f(unpack2x16float(heap[i]), unpack2x16float(heap[i + 1u]));
}
fn fetch32(off : u32, w : i32, x : i32, y : i32) -> vec4f {
    let i = off + u32(y * w + x) * 4u;
    return vec4f(F(i), F(i + 1u), F(i + 2u), F(i + 3u));
}
)";

/// A kernel (compute, one invocation per output pixel) or a raster program (vertex stage pulling the vertices +
/// fragment stage), sharing the lowering of the graph.
std::string VertexStage(const KernelGraph& g, std::uint32_t varyings, bool mesh, std::size_t inputs = 0, std::size_t storage = 0);

std::string Emit(const KernelGraph& graph, std::span<const Format> inputs, Format output, bool fragment, std::uint32_t varyings,
                 const KernelGraph* vertexProgram = nullptr, bool mesh = false, std::size_t storage = 0, bool compute = false) {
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

    std::string s = std::string(fragment ? kHeapRO : kHeapRW) + kHelpers;
    if (!fragment) {
        if (g_shared.words > 0) { // groups of 64 along x; no early return (barriers need uniform control flow; never taken: x % 64 == 0)
            s += "\nvar<workgroup> sh : array<u32, " + std::to_string(g_shared.words + 1) + ">;\n@compute @workgroup_size(64, 1)\nfn main(@builtin(global_invocation_id) gid : vec3<u32>) {\n";
            s += "    let outOff = P(0u); let outW = P(1u); let outH = P(2u);\n";
        } else {
            // compute steps: groups of 64 along x (a wave covers one contiguous run of a buffer, as on Vulkan); image kernels 8 x 8
            s += compute ? "\n@compute @workgroup_size(64, 1)\nfn main(@builtin(global_invocation_id) gid : vec3<u32>) {\n"
                         : "\n@compute @workgroup_size(8, 8)\nfn main(@builtin(global_invocation_id) gid : vec3<u32>) {\n";
            s += "    let outOff = P(0u); let outW = P(1u); let outH = P(2u);\n";
            s += "    if (gid.x >= outW || gid.y >= outH) { return; }\n";
        }
        s += "    let px = i32(gid.x); let py = i32(gid.y);\n";
    } else {
        // Vertex stage: vertex `i` at P(0) + i * P(3) words: x, y, then the varyings. WebGPU's clip y points up:
        // flipped so that image row r is framebuffer row r (as on Vulkan) and the fragment position is the pixel.
        if (vertexProgram) {
            s += VertexStage(*vertexProgram, varyings, mesh, inputs.size(), storage);
        } else {
            s += "\nstruct VOut {\n    @invariant @builtin(position) position : vec4f,\n";
            for (std::uint32_t i = 0; i < varyings; ++i) { s += "    @location(" + std::to_string(i) + ") v" + std::to_string(i) + " : vec4f,\n"; }
            s += "};\n\n@vertex fn vs(@builtin(vertex_index) vertex : u32) -> VOut {\n";
            s += "    let b = P(0u) + vertex * P(3u);\n";
            s += "    let ndc = vec2f(F(b), F(b + 1u)) / vec2f(f32(P(1u)), f32(P(2u))) * 2.0f - 1.0f;\n";
            s += "    var o : VOut;\n    o.position = vec4f(ndc.x, -ndc.y, 0.0f, 1.0f);\n";
            for (std::uint32_t i = 0; i < varyings; ++i) {
                const std::string at = std::to_string(2 + 4 * i);
                s += "    o.v" + std::to_string(i) + " = vec4f(F(b + " + at + "u), F(b + " + std::to_string(3 + 4 * i) + "u), F(b + " + std::to_string(4 + 4 * i) +
                     "u), F(b + " + std::to_string(5 + 4 * i) + "u));\n";
            }
            s += "    return o;\n}\n\n";
        }
        // Fragment stage: straight-line code (fwidth needs uniform control flow).
        s += "@fragment fn fs(frag : VOut) -> @location(0) vec4f {\n";
        s += "    let outW = P(1u); let outH = P(2u);\n";
        s += "    let px = i32(frag.position.x); let py = i32(frag.position.y);\n";
    }
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        const std::string k = std::to_string(i), b = std::to_string(4 + 4 * i);
        s += "    let o" + k + " = P(" + b + "u); let w" + k + " = i32(P(" + std::to_string(5 + 4 * i) + "u)); let h" + k + " = i32(P(" +
             std::to_string(6 + 4 * i) + "u));\n";
    }
    static const char* kXyzw = "xyzw";
    auto coordX = [&](std::uint32_t base) { return base == kNone ? std::string("px") : "i32(" + V(base) + ".x)"; };
    auto coordY = [&](std::uint32_t base) { return base == kNone ? std::string("py") : "i32(" + V(base) + ".y)"; };
    std::vector<std::string> clips; // Clip conditions: tested after the whole program (fragment stage)
    const LoopInfo loopInfo = AnalyseLoops(graph);
    for (const EmitStep& step : EmissionOrder(graph, live, loopInfo)) {
        if (step.kind != EmitStep::Node) { s += LoopText(nodes, loopInfo, step); continue; }
        const std::uint32_t i = step.id;
        const Node& n = nodes[i];
        std::string e;
        switch (n.op) {
            case Op::Const: e = NeedsBits(n.value) ? BitsConst(n.value) : "vec4f(" + Num(n.value[0]) + ", " + Num(n.value[1]) + ", " + Num(n.value[2]) + ", " + Num(n.value[3]) + ")"; break;
            case Op::Uniform: {
                std::uint32_t slot = 0;
                while (slot < table.size() && table[slot] != n.uniform) { ++slot; }
                const std::string at = "root.x + " + std::to_string(uniformBase + 4 * slot) + "u";
                e = "vec4f(F(" + at + "), F(" + at + " + 1u), F(" + at + " + 2u), F(" + at + " + 3u))";
                break;
            }
            case Op::Pixel:
                e = n.base == kNone ? (fragment ? std::string("vec4f(frag.position.x, frag.position.y, f32(outW), f32(outH))")
                                                : std::string("vec4f(f32(gid.x) + 0.5f, f32(gid.y) + 0.5f, f32(outW), f32(outH))"))
                                    : "vec4f(" + V(n.base) + ".x + 0.5f, " + V(n.base) + ".y + 0.5f, f32(outW), f32(outH))";
                break;
            case Op::ClampCoord:
                e = "vec4f(f32(clamp(" + coordX(n.a) + " + " + std::to_string(n.dx) + ", 0, i32(outW) - 1)), f32(clamp(" + coordY(n.a) + " + " +
                    std::to_string(n.dy) + ", 0, i32(outH) - 1)), 0.0f, 0.0f)";
                break;
            case Op::Sample: {
                const std::string k = std::to_string(n.input);
                e = std::string(Fetch(inputs[n.input])) + "(o" + k + ", w" + k + ", clamp(" + coordX(n.base) + " + " + std::to_string(n.dx) + ", 0, w" + k +
                    " - 1), clamp(" + coordY(n.base) + " + " + std::to_string(n.dy) + ", 0, h" + k + " - 1))";
                break;
            }
            case Op::SampleUV: { // bilinear with clamped taps, exactly like the software backend
                const std::string k = std::to_string(n.input), f = Fetch(inputs[n.input]), a = V(n.a), id = V(i);
                s += "    let " + id + "fx = " + a + ".x * f32(w" + k + ") - 0.5f; let " + id + "fy = " + a + ".y * f32(h" + k + ") - 0.5f;\n";
                s += "    let " + id + "lx = floor(" + id + "fx); let " + id + "ly = floor(" + id + "fy);\n";
                s += "    let " + id + "tx = " + id + "fx - " + id + "lx; let " + id + "ty = " + id + "fy - " + id + "ly;\n";
                s += "    let " + id + "x0 = clamp(i32(" + id + "lx), 0, w" + k + " - 1); let " + id + "x1 = clamp(i32(" + id + "lx) + 1, 0, w" + k + " - 1);\n";
                s += "    let " + id + "y0 = clamp(i32(" + id + "ly), 0, h" + k + " - 1); let " + id + "y1 = clamp(i32(" + id + "ly) + 1, 0, h" + k + " - 1);\n";
                auto tap = [&](const char* x, const char* y) { return f + "(o" + k + ", w" + k + ", " + id + x + ", " + id + y + ")"; };
                s += "    let " + id + "a = " + tap("x0", "y0") + "; let " + id + "b = " + tap("x1", "y0") + ";\n";
                s += "    let " + id + "c = " + tap("x0", "y1") + "; let " + id + "d = " + tap("x1", "y1") + ";\n";
                s += "    let " + id + "top = " + id + "a + (" + id + "b - " + id + "a) * " + id + "tx;\n";
                s += "    let " + id + "bot = " + id + "c + (" + id + "d - " + id + "c) * " + id + "tx;\n";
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
            case Op::Less: e = "select(vec4f(0.0f), vec4f(1.0f), " + V(n.a) + " < " + V(n.b) + ")"; break;
            case Op::Select: e = "select(" + V(n.c) + ", " + V(n.b) + ", " + V(n.a) + " > vec4f(0.0f))"; break;
            case Op::Mix: e = V(n.a) + " + (" + V(n.b) + " - " + V(n.a) + ") * " + V(n.c); break; // written out: same rounding
            case Op::Dot3: e = "vec4f(dot(" + V(n.a) + ".xyz, " + V(n.b) + ".xyz))"; break;
            case Op::Dot4: e = "vec4f(dot(" + V(n.a) + ", " + V(n.b) + "))"; break;
            case Op::Swizzle: e = V(n.a) + "." + std::string{kXyzw[n.swz[0]], kXyzw[n.swz[1]], kXyzw[n.swz[2]], kXyzw[n.swz[3]]}; break;
            case Op::Combine: e = "vec4f(" + V(n.a) + ".x, " + V(n.b) + ".x, " + V(n.c) + ".x, " + V(n.d) + ".x)"; break;
            case Op::Atan2: e = "atan2(" + V(n.a) + ", " + V(n.b) + ")"; break;
            case Op::IAdd: case Op::ISub: case Op::IMul: case Op::IAnd: case Op::IOr: case Op::IXor: case Op::IShl: case Op::IShr: case Op::IDiv: case Op::IMod:
            case Op::ToInt: case Op::ToFloat: e = IntExpr(nodes, n); break;
            case Op::PackHalf2: e = "vec4f(bitcast<f32>(pack2x16float(" + V(n.a) + ".xy)), 0.0, 0.0, 0.0)"; break;
            case Op::UnpackHalf2: e = "vec4f(unpack2x16float(bitcast<u32>(" + V(n.a) + ".x)), 0.0, 0.0)"; break;
            case Op::LoopStart: e = "acc" + std::to_string(i); break;
            case Op::LoopIndex: e = "vec4f(f32(i" + std::to_string(n.a) + "))"; break;
            case Op::LoopEnd: e = "acc" + std::to_string(n.a); break;
            case Op::LoopCarry: e = "select(carry" + std::to_string(i) + ", " + V(n.b) + ", i" + std::to_string(n.a) + " == 0)"; break;
            case Op::LoopCarryNext: s += "    carry" + std::to_string(n.a) + " = " + V(n.b) + ";\n"; e = "vec4f(0.0)"; break;
            case Op::LoopCarryResult: e = "carry" + std::to_string(n.a); break;
            case Op::Then: e = V(n.a); break;
            case Op::BufLoad: case Op::BufStore: case Op::BufAtomic: e = MemoryOp(n, i, inputs.size() - storage, storage, s); break;
            case Op::MatMulAcc: e = MatMulOp(n, s); break;
            case Op::MatMulTile: e = TileOp(n, i, s); break;
            case Op::SubgroupAdd: // subgroupAdd / subgroupInclusiveAdd (the "subgroups" feature, fixed-size subgroups only)
                if (!g_subgroups) { e = V(n.a); break; } // (not reported then: never emitted for real)
                e = n.dx == 1 ? "bitcast<vec4f>(" + std::string(n.dy == 1 ? "subgroupInclusiveAdd" : "subgroupAdd") + "(bitcast<vec4u>(" + V(n.a) + ")))"
                              : std::string(n.dy == 1 ? "subgroupInclusiveAdd" : "subgroupAdd") + "(" + V(n.a) + ")";
                break;
            case Op::Interlock: e = "vec4f(0.0)"; break; // (no fragment stores on WebGPU: never emitted for real)
            case Op::Fwidth: e = fragment ? "fwidth(" + V(n.a) + ")" : std::string("vec4f(0.0f)"); break;
            case Op::Varying: e = n.input < varyings ? "frag.v" + std::to_string(n.input) : std::string("vec4f(0.0f)"); break;
            case Op::SampleNearest: {
                const std::string k = std::to_string(n.input), a = V(n.a);
                e = std::string(Fetch(inputs[n.input])) + "(o" + k + ", w" + k + ", clamp(i32(floor(" + a + ".x * f32(w" + k + "))), 0, w" + k +
                    " - 1), clamp(i32(floor(" + a + ".y * f32(h" + k + "))), 0, h" + k + " - 1))";
                break;
            }
            case Op::Clip: // the value passes through; the discard waits until the end (derivatives stay valid)
                e = V(n.b);
                if (fragment) { clips.push_back(V(n.a)); }
                break;
            case Op::Instance: case Op::Corner: case Op::Attribute: case Op::InstanceId: case Op::Count: e = "vec4f(0.0f)"; break;
        }
        s += "    let " + V(i) + " = " + e + ";\n";
    }
    const std::string r = V(graph.root);
    for (const std::string& c : clips) { s += "    if (" + c + ".x < 0.0f) { discard; }\n"; }
    if (fragment) { return s + "    return " + r + ";\n}\n"; }
    bool atomics = false;
    for (std::size_t i = 0; i < nodes.size(); ++i) { atomics = atomics || (live[i] && nodes[i].op == Op::BufAtomic); }
    if (compute) { // effects only: no image
        s += "}\n";
        return atomics ? AtomicHeap(s) : s;
    }
    s += "    let at = outOff + (gid.y * outW + gid.x) * " + std::to_string(HeapWordsPerPixel(output)) + "u;\n";
    if (output == Format::RGBA8) {
        s += "    heap[at] = pack4x8unorm(" + r + ");\n"; // clamps to 0..1 and rounds, like RoundTo<RGBA8>
    } else if (output == Format::RGBA16F) {
        // pack2x16float is undefined beyond the half range: clamp to the largest half (the software backend gives inf).
        s += "    let c = clamp(" + r + ", vec4f(-65504.0f), vec4f(65504.0f));\n";
        s += "    heap[at] = pack2x16float(c.xy);\n    heap[at + 1u] = pack2x16float(c.zw);\n";
    } else {
        s += "    heap[at] = bitcast<u32>(" + r + ".x); heap[at + 1u] = bitcast<u32>(" + r + ".y);\n";
        s += "    heap[at + 2u] = bitcast<u32>(" + r + ".z); heap[at + 3u] = bitcast<u32>(" + r + ".w);\n";
    }
    s += "}\n";
    return atomics ? AtomicHeap(s) : s;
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
    s += "\nstruct VOut {\n    @invariant @builtin(position) position : vec4f,\n";
    for (std::uint32_t i = 0; i < varyings; ++i) {
        s += "    @location(" + std::to_string(i) + ")" + (i >= g.flatFrom ? " @interpolate(flat)" : "") + " v" + std::to_string(i) + " : vec4f,\n";
    }
    if (mesh) {
        s += "};\n\n@vertex fn vs(@builtin(vertex_index) vertex : u32, @builtin(instance_index) inst : u32) -> VOut {\n";
        s += "    let rec = P(0u) + (inst >> 16u) * (P(3u) & 0xffffu); let iid = f32(inst & 0xffffu); // draw << 16 | copy\n";
        s += "    let att = vertex * (P(3u) >> 16u);\n";
        s += "    let cx = 0.0f; let cy = 0.0f;\n";
    } else {
        s += "};\n\n@vertex fn vs(@builtin(vertex_index) vertex : u32) -> VOut {\n";
        s += "    let quad = vertex / 6u; let corner = vertex % 6u;\n";
        s += "    let rec = P(0u) + quad * P(3u);\n";
        s += "    let cx = select(-1.0f, 1.0f, corner == 1u || corner == 2u || corner == 4u);\n";
        s += "    let cy = select(-1.0f, 1.0f, corner == 2u || corner == 4u || corner == 5u);\n";
    }
    static const char* kXyzw = "xyzw";
    const LoopInfo loopInfo = AnalyseLoops(g);
    for (std::size_t b = 0; b < storage && b < inputs; ++b) { // the pass's storage buffers (read only here)
        const std::size_t j = inputs - storage + b;
        s += "    let o" + std::to_string(j) + " = P(" + std::to_string(4 + 4 * j) + "u); let w" + std::to_string(j) + " = i32(P(" + std::to_string(5 + 4 * j) + "u));\n";
    }
    for (const EmitStep& step : EmissionOrder(g, live, loopInfo)) {
        if (step.kind != EmitStep::Node) { s += LoopText(nodes, loopInfo, step); continue; }
        const std::uint32_t i = step.id;
        const Node& n = nodes[i];
        std::string e;
        switch (n.op) {
            case Op::Const: e = NeedsBits(n.value) ? BitsConst(n.value) : "vec4f(" + Num(n.value[0]) + ", " + Num(n.value[1]) + ", " + Num(n.value[2]) + ", " + Num(n.value[3]) + ")"; break;
            case Op::Instance: e = "vec4f(F(rec + " + std::to_string(n.input) + "u))"; break;
            case Op::Corner: e = "vec4f(cx, cy, 0.0f, 0.0f)"; break;
            case Op::Attribute: e = "vec4f(F(att + " + std::to_string(n.input) + "u))"; break;
            case Op::InstanceId: e = mesh ? "vec4f(iid)" : "vec4f(0.0f)"; break;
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
            case Op::Less: e = "select(vec4f(0.0f), vec4f(1.0f), " + V(n.a) + " < " + V(n.b) + ")"; break;
            case Op::Select: e = "select(" + V(n.c) + ", " + V(n.b) + ", " + V(n.a) + " > vec4f(0.0f))"; break;
            case Op::Mix: e = V(n.a) + " + (" + V(n.b) + " - " + V(n.a) + ") * " + V(n.c); break;
            case Op::Dot3: e = "vec4f(dot(" + V(n.a) + ".xyz, " + V(n.b) + ".xyz))"; break;
            case Op::Dot4: e = "vec4f(dot(" + V(n.a) + ", " + V(n.b) + "))"; break;
            case Op::Swizzle: e = V(n.a) + "." + std::string{kXyzw[n.swz[0]], kXyzw[n.swz[1]], kXyzw[n.swz[2]], kXyzw[n.swz[3]]}; break;
            case Op::Combine: e = "vec4f(" + V(n.a) + ".x, " + V(n.b) + ".x, " + V(n.c) + ".x, " + V(n.d) + ".x)"; break;
            case Op::Atan2: e = "atan2(" + V(n.a) + ", " + V(n.b) + ")"; break;
            case Op::IAdd: case Op::ISub: case Op::IMul: case Op::IAnd: case Op::IOr: case Op::IXor: case Op::IShl: case Op::IShr: case Op::IDiv: case Op::IMod:
            case Op::ToInt: case Op::ToFloat: e = IntExpr(nodes, n); break;
            case Op::PackHalf2: e = "vec4f(bitcast<f32>(pack2x16float(" + V(n.a) + ".xy)), 0.0, 0.0, 0.0)"; break;
            case Op::UnpackHalf2: e = "vec4f(unpack2x16float(bitcast<u32>(" + V(n.a) + ".x)), 0.0, 0.0)"; break;
            case Op::LoopStart: e = "acc" + std::to_string(i); break;
            case Op::LoopIndex: e = "vec4f(f32(i" + std::to_string(n.a) + "))"; break;
            case Op::LoopEnd: e = "acc" + std::to_string(n.a); break;
            case Op::LoopCarry: e = "select(carry" + std::to_string(i) + ", " + V(n.b) + ", i" + std::to_string(n.a) + " == 0)"; break;
            case Op::LoopCarryNext: s += "    carry" + std::to_string(n.a) + " = " + V(n.b) + ";\n"; e = "vec4f(0.0)"; break;
            case Op::LoopCarryResult: e = "carry" + std::to_string(n.a); break;
            case Op::Then: e = V(n.a); break;
            case Op::BufLoad: case Op::BufStore: case Op::BufAtomic: e = MemoryOp(n, i, inputs - storage, storage, s); break; // (loads only: Renderer)
            default: e = "vec4f(0.0f)"; break; // pixels, textures, varyings, uniforms: not available to vertex programs
        }
        s += "    let " + V(i) + " = " + e + ";\n";
    }
    const std::string pos = V(g.outputs.at(0));
    if (mesh) {
        s += "    var o : VOut;\n    o.position = vec4f(" + pos + ".x, -" + pos + ".y, " + pos + ".z, " + pos + ".w);\n";
    } else {
        s += "    let ndc = " + pos + ".xy / vec2f(f32(P(1u)), f32(P(2u))) * 2.0f - 1.0f;\n";
        s += "    var o : VOut;\n    o.position = vec4f(ndc.x, -ndc.y, 0.0f, 1.0f);\n";
    }
    for (std::uint32_t i = 0; i < varyings && i + 1 < g.outputs.size(); ++i) { s += "    o.v" + std::to_string(i) + " = " + V(g.outputs[i + 1]) + ";\n"; }
    s += "    return o;\n}\n\n";
    return s;
}

} // namespace

void SetWgslSubgroups(bool on) noexcept { g_subgroups = on; }
std::string EmitKernelWgsl(const KernelGraph& graph, std::span<const Format> inputs, Format output, std::size_t storage, bool compute) {
    g_shared = {compute ? graph.sharedWords : 0u, 0u, &graph};
    const bool subgroups = g_subgroups && compute && std::any_of(graph.Nodes().begin(), graph.Nodes().end(), [](const Node& n) { return n.op == Op::SubgroupAdd; });
    return (subgroups ? "enable subgroups;\n" : "") + Emit(graph, inputs, output, false, 0, nullptr, false, storage, compute);
}
std::string EmitRasterWgsl(const KernelGraph& program, std::span<const Format> textures, std::uint32_t varyings, const KernelGraph* vertexProgram, bool mesh,
                           std::uint32_t storage) {
    g_shared = {}; // (raster programs: no workgroup memory)
    return Emit(program, textures, Format::RGBA32F, true, varyings, vertexProgram, mesh, storage);
}

// ---------------------------------------------------------------------------------------------- fixed shaders

const char* const kWgslRaster = R"(// Raster step (port of shaders/Raster.slang): vertex pulling and texture sampling from the heap.
@group(0) @binding(0) var<storage, read> heap : array<u32>;
@group(0) @binding(1) var<uniform> root : vec4<u32>;

fn P(k : u32) -> u32 { return heap[root.x + k]; }
fn F(i : u32) -> f32 { return bitcast<f32>(heap[i]); }

struct VOut {
    @builtin(position) position : vec4f,
    @location(0) colour : vec4f,
    @location(1) uv : vec2f,
};

@vertex fn vs(@builtin(vertex_index) vertex : u32) -> VOut {
    let b = P(0u) + vertex * 8u;
    let size = vec2f(f32(P(1u)), f32(P(2u)));
    var o : VOut;
    // Target pixels (row 0 = first image row) to clip space. WebGPU's clip y points up (Vulkan's down): flip, so
    // image row r is still framebuffer row r.
    let ndc = vec2f(F(b), F(b + 1u)) / size * 2.0f - 1.0f;
    o.position = vec4f(ndc.x, -ndc.y, 0.0f, 1.0f);
    o.uv = vec2f(F(b + 2u), F(b + 3u));
    o.colour = vec4f(F(b + 4u), F(b + 5u), F(b + 6u), F(b + 7u));
    return o;
}

fn texel(fmt : u32, off : u32, w : i32, x : i32, y : i32) -> vec4f {
    let pixel = u32(y * w + x);
    if (fmt == 1u) { return unpack4x8unorm(heap[off + pixel]); }
    if (fmt == 2u) { return vec4f(unpack2x16float(heap[off + pixel * 2u]), unpack2x16float(heap[off + pixel * 2u + 1u])); }
    let f = off + pixel * 4u;
    return vec4f(F(f), F(f + 1u), F(f + 2u), F(f + 3u));
}

@fragment fn fs(i : VOut) -> @location(0) vec4f {
    let fmt = P(6u);
    let w = i32(P(4u));
    let h = i32(P(5u));
    // Derivatives first, in uniform control flow (WGSL requires it). Min/mag choice as on the other backends.
    let dx = dpdx(i.uv) * vec2f(f32(w), f32(h));
    let dy = dpdy(i.uv) * vec2f(f32(w), f32(h));
    if (fmt == 0u) { return i.colour; }
    let off = P(3u);
    let minified = max(dx.x * dx.x + dy.x * dy.x, dx.y * dx.y + dy.y * dy.y) > 1.0f;
    let useLinear = ((P(7u) >> select(0u, 1u, minified)) & 1u) != 0u;
    var t : vec4f;
    if (!useLinear) {
        let x = clamp(i32(floor(i.uv.x * f32(w))), 0, w - 1);
        let y = clamp(i32(floor(i.uv.y * f32(h))), 0, h - 1);
        t = texel(fmt, off, w, x, y);
    } else {
        let fx = i.uv.x * f32(w) - 0.5f;
        let fy = i.uv.y * f32(h) - 0.5f;
        let flx = floor(fx);
        let fly = floor(fy);
        let ax = fx - flx;
        let ay = fy - fly;
        let x0 = clamp(i32(flx), 0, w - 1);
        let x1 = clamp(i32(flx) + 1, 0, w - 1);
        let y0 = clamp(i32(fly), 0, h - 1);
        let y1 = clamp(i32(fly) + 1, 0, h - 1);
        let top = mix(texel(fmt, off, w, x0, y0), texel(fmt, off, w, x1, y0), ax);
        let bot = mix(texel(fmt, off, w, x0, y1), texel(fmt, off, w, x1, y1), ax);
        t = mix(top, bot, ay);
    }
    return i.colour * t;
}
)";

const char* const kWgslPack = R"(// Render target -> heap at the target's format.
@group(0) @binding(0) var<storage, read_write> heap : array<u32>;
@group(0) @binding(1) var<uniform> root : vec4<u32>;
@group(1) @binding(0) var rt : texture_2d<f32>;

@compute @workgroup_size(8, 8)
fn main(@builtin(global_invocation_id) gid : vec3<u32>) {
    if (gid.x >= root.y || gid.y >= root.z) { return; }
    let c = textureLoad(rt, vec2<i32>(gid.xy), 0);
    let pixel = gid.y * root.y + gid.x;
    if (root.w == 1u) {
        heap[root.x + pixel] = pack4x8unorm(c);
    } else if (root.w == 2u) {
        let h = clamp(c, vec4f(-65504.0f), vec4f(65504.0f));
        heap[root.x + pixel * 2u] = pack2x16float(h.xy);
        heap[root.x + pixel * 2u + 1u] = pack2x16float(h.zw);
    } else {
        let at = root.x + pixel * 4u;
        heap[at] = bitcast<u32>(c.x); heap[at + 1u] = bitcast<u32>(c.y);
        heap[at + 2u] = bitcast<u32>(c.z); heap[at + 3u] = bitcast<u32>(c.w);
    }
}
)";

const char* const kWgslCopy = R"(// Heap -> heap copy of root.z words from root.x to root.y (64 per workgroup, 2D grid for large copies).
@group(0) @binding(0) var<storage, read_write> heap : array<u32>;
@group(0) @binding(1) var<uniform> root : vec4<u32>;

@compute @workgroup_size(64)
fn main(@builtin(global_invocation_id) gid : vec3<u32>, @builtin(num_workgroups) groups : vec3<u32>) {
    let i = gid.y * groups.x * 64u + gid.x;
    if (i < root.z) { heap[root.y + i] = heap[root.x + i]; }
}
)";

const char* const kWgslPresent = R"(// Heap image -> canvas: bilinear scale into the letterbox viewport, row 0 (bottom) to the top, sRGB-encoded.
@group(0) @binding(0) var<storage, read> heap : array<u32>;
@group(0) @binding(1) var<uniform> root : vec4<u32>;

struct VOut { @builtin(position) position : vec4f, @location(0) uv : vec2f };

@vertex fn vs(@builtin(vertex_index) vertex : u32) -> VOut {
    let p = vec2f(f32((vertex << 1u) & 2u), f32(vertex & 2u)); // (0,0) (2,0) (0,2): one triangle covers the viewport
    var o : VOut;
    o.position = vec4f(p * 2.0f - 1.0f, 0.0f, 1.0f);
    o.uv = vec2f(p.x, p.y); // uv.y = 0 at the bottom of the viewport
    return o;
}

fn texel(x : i32, y : i32) -> vec4f {
    let w = i32(root.y);
    let pixel = u32(y * w + x);
    if (root.w == 1u) { return unpack4x8unorm(heap[root.x + pixel]); }
    if (root.w == 2u) { return vec4f(unpack2x16float(heap[root.x + pixel * 2u]), unpack2x16float(heap[root.x + pixel * 2u + 1u])); }
    let f = root.x + pixel * 4u;
    return vec4f(bitcast<f32>(heap[f]), bitcast<f32>(heap[f + 1u]), bitcast<f32>(heap[f + 2u]), bitcast<f32>(heap[f + 3u]));
}

fn encode(v : vec3f) -> vec3f { // linear -> sRGB
    let c = clamp(v, vec3f(0.0f), vec3f(1.0f));
    return select(1.055f * pow(c, vec3f(1.0f / 2.4f)) - 0.055f, c * 12.92f, c <= vec3f(0.0031308f));
}

@fragment fn fs(i : VOut) -> @location(0) vec4f {
    let w = i32(root.y);
    let h = i32(root.z);
    let fx = i.uv.x * f32(w) - 0.5f;
    let fy = i.uv.y * f32(h) - 0.5f; // our row 0 is the bottom, as uv.y = 0 is
    let lx = floor(fx);
    let ly = floor(fy);
    let x0 = clamp(i32(lx), 0, w - 1);
    let x1 = clamp(i32(lx) + 1, 0, w - 1);
    let y0 = clamp(i32(ly), 0, h - 1);
    let y1 = clamp(i32(ly) + 1, 0, h - 1);
    let top = mix(texel(x0, y0), texel(x1, y0), fx - lx);
    let bot = mix(texel(x0, y1), texel(x1, y1), fx - lx);
    let c = mix(top, bot, fy - ly);
    return vec4f(encode(c.rgb), 1.0f);
}
)";

const char* const kWgslLoad = R"(// Heap image -> render target, texel for texel (the start of a draw onto a base image).
@group(0) @binding(0) var<storage, read> heap : array<u32>;
@group(0) @binding(1) var<uniform> root : vec4<u32>;

@vertex fn vs(@builtin(vertex_index) vertex : u32) -> @builtin(position) vec4f {
    let p = vec2f(f32((vertex << 1u) & 2u), f32(vertex & 2u));
    return vec4f(p * 2.0f - 1.0f, 0.0f, 1.0f);
}

@fragment fn fs(@builtin(position) position : vec4f) -> @location(0) vec4f {
    let pixel = u32(position.y) * root.y + u32(position.x); // framebuffer row r = image row r
    if (root.w == 1u) { return unpack4x8unorm(heap[root.x + pixel]); }
    if (root.w == 2u) { return vec4f(unpack2x16float(heap[root.x + pixel * 2u]), unpack2x16float(heap[root.x + pixel * 2u + 1u])); }
    let f = root.x + pixel * 4u;
    return vec4f(bitcast<f32>(heap[f]), bitcast<f32>(heap[f + 1u]), bitcast<f32>(heap[f + 2u]), bitcast<f32>(heap[f + 3u]));
}
)";

} // namespace macro::gfx
