// Lowering a (fused) kernel graph to Slang: one compute shader per kernel step. Slang then produces SPIR-V,
// Metal, WGSL, HLSL or GLSL, so this is the only code generator the engine maintains.
#include <cstdio>
#include <map>
#include "Plan.hpp"

namespace macro::gfx {

namespace {
std::string F(float v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.9g", v);
    std::string s = buf;
    if (s.find_first_of(".einn") == std::string::npos) { s += ".0"; }
    if (s == "inf") { return "(1.0/0.0)"; }
    if (s == "-inf") { return "(-1.0/0.0)"; }
    if (s == "nan" || s == "-nan") { return "(0.0/0.0)"; }
    return s;
}
std::string V(std::uint32_t id) { return "v" + std::to_string(id); }

/// The text around a loop body (KernelContext::Loop): "acc<S>" carries the value, "i<S>" counts.
std::string LoopText(const std::vector<Node>& nodes, const LoopInfo& loops, const EmitStep& step) {
    const std::string id = std::to_string(step.id);
    if (step.kind == EmitStep::Open) {
        std::string carries;
        for (std::uint32_t c = step.id + 1; c < nodes.size(); ++c) { if (nodes[c].op == Op::LoopCarry && nodes[c].a == step.id) { carries += "    float4 carry" + std::to_string(c) + " = float4(0.0f);\n"; } }
        return carries + "    float4 acc" + id + " = " + V(nodes[step.id].a) + ";\n    for (int i" + id + " = 0; i" + id + " < " + std::to_string(nodes[step.id].dx) + "; i" + id + "++) {\n";
    }
    const Node& end = nodes[loops.end[step.id]];
    const std::string keep = end.d == kNone ? std::string() : "    if (!(" + V(end.d) + ".x > 0" + std::string(".0f") + ")) { break; }\n"; // LoopWhile
    return "    acc" + id + " = " + V(end.b) + ";\n" + keep + "    }\n";
}
} // namespace

std::string GenerateSlang(const Step& step, const std::vector<ImageDesc>& inputDescs) {
    const KernelGraph& g = step.kernel;
    std::map<std::uint32_t, std::uint32_t> uniformSlot; // frame uniform index -> local array index
    for (const Node& n : g.Nodes()) {
        if (n.op == Op::Uniform && !uniformSlot.contains(n.uniform)) {
            const auto next = static_cast<std::uint32_t>(uniformSlot.size());
            uniformSlot[n.uniform] = next;
        }
    }
    std::string s;
    s += "// MacroEngine gfx: generated from kernel '" + step.name + "'\n";
    s += "// output " + std::to_string(step.desc.width) + "x" + std::to_string(step.desc.height) + "\n";
    for (std::size_t i = 0; i < inputDescs.size(); ++i) { s += "Texture2D<float4> input" + std::to_string(i) + ";\n"; }
    s += "SamplerState linearClamp;\nRWTexture2D<float4> output;\n";
    if (!uniformSlot.empty()) { s += "cbuffer Uniforms { float4 u[" + std::to_string(uniformSlot.size()) + "]; };\n"; }
    s += "float4 tap(Texture2D<float4> t, uint2 s, int2 p) { return t.Load(int3(clamp(p, int2(0, 0), int2(s) - 1), 0)); }\n\n";
    s += "[shader(\"compute\")]\n[numthreads(8, 8, 1)]\nvoid main(uint3 id : SV_DispatchThreadID)\n{\n";
    s += "    uint2 size; output.GetDimensions(size.x, size.y);\n    if (id.x >= size.x || id.y >= size.y) return;\n";
    s += "    int2 pix = int2(id.xy);\n";
    for (std::size_t i = 0; i < inputDescs.size(); ++i) { // once per input, not per tap (R-3)
        const std::string k = std::to_string(i);
        s += "    uint2 size" + k + "; input" + k + ".GetDimensions(size" + k + ".x, size" + k + ".y);\n";
    }
    static const char* kXyzw = "xyzw";
    const std::vector<bool> live(g.Nodes().size(), true);
    const LoopInfo loopInfo = AnalyseLoops(g);
    for (const EmitStep& step : EmissionOrder(g, live, loopInfo)) {
        if (step.kind != EmitStep::Node) { s += LoopText(g.Nodes(), loopInfo, step); continue; }
        const std::uint32_t i = step.id;
        const Node& n = g.Nodes()[i];
        std::string e;
        const std::string coord = n.base == kNone ? "pix" : "int2(" + V(n.base) + ".xy)";
        switch (n.op) {
            case Op::Const: e = "float4(" + F(n.value[0]) + ", " + F(n.value[1]) + ", " + F(n.value[2]) + ", " + F(n.value[3]) + ")"; break;
            case Op::Uniform: e = "u[" + std::to_string(uniformSlot[n.uniform]) + "]"; break;
            case Op::Pixel: e = "float4(float2(" + coord + ") + 0.5, float2(size))"; break;
            case Op::ClampCoord: {
                const std::string from = n.a == kNone ? "pix" : "int2(" + V(n.a) + ".xy)";
                e = "float4(float2(clamp(" + from + " + int2(" + std::to_string(n.dx) + ", " + std::to_string(n.dy) +
                    "), int2(0, 0), int2(size) - 1)), 0.0, 0.0)";
                break;
            }
            case Op::Sample:
                e = "tap(input" + std::to_string(n.input) + ", size" + std::to_string(n.input) + ", " + coord + " + int2(" + std::to_string(n.dx) + ", " + std::to_string(n.dy) + "))";
                break;
            case Op::SampleUV: e = "input" + std::to_string(n.input) + ".SampleLevel(linearClamp, " + V(n.a) + ".xy, 0.0)"; break;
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
            case Op::Fract: e = "frac(" + V(n.a) + ")"; break;
            case Op::Sqrt: e = "sqrt(" + V(n.a) + ")"; break;
            case Op::Exp: e = "exp(" + V(n.a) + ")"; break;
            case Op::Log: e = "log(" + V(n.a) + ")"; break;
            case Op::Sin: e = "sin(" + V(n.a) + ")"; break;
            case Op::Cos: e = "cos(" + V(n.a) + ")"; break;
            case Op::Less: e = "float4(" + V(n.a) + " < " + V(n.b) + ")"; break;
            case Op::Select: e = "select(" + V(n.a) + " > 0.0, " + V(n.b) + ", " + V(n.c) + ")"; break;
            case Op::Mix: e = "lerp(" + V(n.a) + ", " + V(n.b) + ", " + V(n.c) + ")"; break;
            case Op::Dot3: e = "float4(dot(" + V(n.a) + ".xyz, " + V(n.b) + ".xyz))"; break;
            case Op::Dot4: e = "float4(dot(" + V(n.a) + ", " + V(n.b) + "))"; break;
            case Op::Swizzle:
                e = V(n.a) + "." + std::string{kXyzw[n.swz[0]], kXyzw[n.swz[1]], kXyzw[n.swz[2]], kXyzw[n.swz[3]]};
                break;
            case Op::Combine: e = "float4(" + V(n.a) + ".x, " + V(n.b) + ".x, " + V(n.c) + ".x, " + V(n.d) + ".x)"; break;
            case Op::IAdd: case Op::ISub: case Op::IMul: case Op::IAnd: case Op::IOr: case Op::IXor: case Op::IShl: case Op::IShr: case Op::IDiv: case Op::IMod: {
                const char* o = n.op == Op::IAdd ? " + " : n.op == Op::ISub ? " - " : n.op == Op::IMul ? " * " : n.op == Op::IAnd ? " & " : n.op == Op::IOr ? " | " : n.op == Op::IXor ? " ^ " : n.op == Op::IShl ? " << " : " >> ";
                const std::string b = (n.op == Op::IShl || n.op == Op::IShr) ? "(asuint(" + V(n.b) + ") & 31u)" : "asuint(" + V(n.b) + ")";
                e = "asfloat(asuint(" + V(n.a) + ")" + o + b + ")";
                if (n.op == Op::IDiv || n.op == Op::IMod) { e = "asfloat(asuint(" + V(n.b) + ") == 0u ? 0u : asuint(" + V(n.a) + ")" + (n.op == Op::IDiv ? " / " : " % ") + "asuint(" + V(n.b) + "))"; }
                break;
            }
            case Op::ToInt: e = "asfloat(int4(" + V(n.a) + "))"; break;
            case Op::ToFloat: e = "float4(asint(" + V(n.a) + "))"; break;
            case Op::PackHalf2: e = "float4(asfloat(f32tof16(" + V(n.a) + ".x) | (f32tof16(" + V(n.a) + ".y) << 16)), 0, 0, 0)"; break;
            case Op::UnpackHalf2: e = "float4(f16tof32(asuint(" + V(n.a) + ".x)), f16tof32(asuint(" + V(n.a) + ".x) >> 16), 0, 0)"; break;
            case Op::LoopStart: e = "acc" + std::to_string(i); break;
            case Op::LoopIndex: e = "float4(float(i" + std::to_string(n.a) + "))"; break;
            case Op::LoopEnd: e = "acc" + std::to_string(n.a); break;
            case Op::LoopCarry: e = "(i" + std::to_string(n.a) + " == 0 ? " + V(n.b) + " : carry" + std::to_string(i) + ")"; break;
            case Op::LoopCarryNext: s += "    carry" + std::to_string(n.a) + " = " + V(n.b) + ";\n"; e = "float4(0.0)"; break;
            case Op::LoopCarryResult: e = "carry" + std::to_string(n.a); break;
            case Op::Then: e = V(n.a); break;
            case Op::BufLoad: case Op::BufStore: case Op::BufAtomic: case Op::MatMulAcc: case Op::Interlock: e = "float4(0.0)"; break;
            case Op::MatMulTile: e = V(n.a); break;
            case Op::SubgroupAdd: e = n.dy == 1 ? "WavePrefixSum(" + V(n.a) + ") + " + V(n.a) : "WaveActiveSum(" + V(n.a) + ")"; break; // (storage: Vulkan / software so far; Renderer skips such frames elsewhere)
            case Op::Instance: case Op::Corner: case Op::Attribute: case Op::Count: break;
        }
        s += "    float4 " + V(i) + " = " + e + ";\n";
    }
    s += "    output[id.xy] = " + V(g.root) + ";\n}\n";
    return s;
}

} // namespace macro::gfx
