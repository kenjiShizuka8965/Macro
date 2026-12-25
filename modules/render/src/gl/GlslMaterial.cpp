#include <array>
#include "GlslMaterial.hpp"
#include <bit>
#include <cmath>
#include <cstdio>

namespace macro {

namespace {
using gfx::Op;
using gfx::kNone;

std::string Num(float v) {
    char buf[48];
    if (!std::isfinite(v)) {
        std::snprintf(buf, sizeof(buf), "uintBitsToFloat(0x%08xu)", std::bit_cast<std::uint32_t>(v));
        return buf;
    }
    std::snprintf(buf, sizeof(buf), "%.9g", v);
    std::string s = buf;
    if (s.find_first_of(".e") == std::string::npos) { s += ".0"; }
    return s;
}
std::string V(std::uint32_t id) { return "m" + std::to_string(id); }

/// The text around a loop body (KernelContext::Loop): "acc<S>" carries the value, "i<S>" counts.
std::string LoopText(const std::vector<gfx::Node>& nodes, const gfx::LoopInfo& loops, const gfx::EmitStep& step) {
    const std::string id = std::to_string(step.id);
    if (step.kind == gfx::EmitStep::Open) {
        return "    vec4 acc" + id + " = " + V(nodes[step.id].a) + ";\n    for (int i" + id + " = 0; i" + id + " < " + std::to_string(nodes[step.id].dx) + "; i" + id + "++) {\n";
    }
    return "    acc" + id + " = " + V(nodes[loops.end[step.id]].b) + ";\n    }\n";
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
std::string UintConst(const std::array<float, 4>& v) { return "uvec4(" + Hex(v[0]) + ", " + Hex(v[1]) + ", " + Hex(v[2]) + ", " + Hex(v[3]) + ")"; }
/// An operand of an integer op as unsigned bits (constants as uint literals: denormal float literals may be flushed).
std::string UintOf(const std::vector<gfx::Node>& nodes, std::uint32_t id) {
    return nodes[id].op == Op::Const ? UintConst(nodes[id].value) : "floatBitsToUint(" + V(id) + ")";
}
/// Integer ops (Kernel.hpp): bits in, bits out.
std::string IntExpr(const std::vector<gfx::Node>& nodes, const gfx::Node& n) {
    if (n.op == Op::ToInt) { return "uintBitsToFloat(uvec4(ivec4(" + V(n.a) + ")))"; }
    if (n.op == Op::ToFloat) { return "vec4(ivec4(" + UintOf(nodes, n.a) + "))"; }
    const std::string a = UintOf(nodes, n.a), b = UintOf(nodes, n.b);
    const char* op = n.op == Op::IAdd ? " + " : n.op == Op::ISub ? " - " : n.op == Op::IMul ? " * " : n.op == Op::IAnd ? " & " : n.op == Op::IOr ? " | " : n.op == Op::IXor ? " ^ " : n.op == Op::IShl ? " << " : " >> ";
    if (n.op == Op::IShl || n.op == Op::IShr) { return "uintBitsToFloat(" + a + op + "(" + b + " & uvec4(31u)))"; }
    if (n.op == Op::IDiv || n.op == Op::IMod) { return "uintBitsToFloat((" + a + (n.op == Op::IDiv ? " / " : " % ") + "max(" + b + ", uvec4(1u))) * uvec4(notEqual(" + b + ", uvec4(0u))))"; }
    return "uintBitsToFloat(" + a + op + b + ")";
}
std::string Tex(int i) { return i == 0 ? "uTexture0" : i == 1 ? "uTexture1" : "uTexture2"; }
} // namespace

std::string EmitMaterialGlsl(const MaterialFn& material) {
    gfx::KernelGraph g;
    std::vector<std::array<float, 4>> uniforms;
    gfx::KernelContext k(g, uniforms);
    MaterialContext m(k, false); // GL: textures filter as their sampler says; gamma maths
    Expr root = material(m);
    if (!root.graph) { root = k.Const(root.constant, root.constant, root.constant, root.constant); }
    const auto& nodes = g.Nodes();
    std::vector<bool> live(nodes.size(), false);
    live[root.id] = true;
    for (std::size_t i = nodes.size(); i-- > 0;) {
        if (!live[i]) { continue; }
        for (std::uint32_t o : {nodes[i].a, nodes[i].b, nodes[i].c, nodes[i].d, nodes[i].base}) {
            if (o != kNone) { live[o] = true; }
        }
    }
    static const char* kXyzw = "xyzw";
    std::string s = "// generated from a C++ material (macro/render/Material.hpp)\nvec4 Material() {\n";
    const gfx::LoopInfo loopInfo = gfx::AnalyseLoops(g);
    for (const gfx::EmitStep& step : gfx::EmissionOrder(g, live, loopInfo)) {
        if (step.kind != gfx::EmitStep::Node) { s += LoopText(nodes, loopInfo, step); continue; }
        const std::uint32_t i = step.id;
        const gfx::Node& n = nodes[i];
        auto a = [&] { return V(n.a); };
        auto b = [&] { return V(n.b); };
        auto c = [&] { return V(n.c); };
        auto fetch = [&](const std::string& xy) {
            const std::string t = Tex(n.input);
            return "texelFetch(" + t + ", clamp(" + xy + ", ivec2(0), textureSize(" + t + ", 0) - 1), 0)";
        };
        std::string e;
        switch (n.op) {
            case Op::Const: e = NeedsBits(n.value) ? "uintBitsToFloat(" + UintConst(n.value) + ")" : "vec4(" + Num(n.value[0]) + ", " + Num(n.value[1]) + ", " + Num(n.value[2]) + ", " + Num(n.value[3]) + ")"; break;
            case Op::Uniform: {
                const auto& u = uniforms[n.uniform];
                e = n.uniform == m.TimeUniform() ? std::string("vec4(uTime)") : "vec4(" + Num(u[0]) + ", " + Num(u[1]) + ", " + Num(u[2]) + ", " + Num(u[3]) + ")";
                break;
            }
            case Op::Pixel: e = "vec4(gl_FragCoord.xy, 0.0, 0.0)"; break;
            case Op::ClampCoord: e = "vec4(0.0)"; break;
            case Op::Sample: {
                const std::string at = n.base == kNone ? std::string("ivec2(gl_FragCoord.xy)") : "ivec2(" + V(n.base) + ".xy)";
                e = fetch(at + " + ivec2(" + std::to_string(n.dx) + ", " + std::to_string(n.dy) + ")");
                break;
            }
            case Op::SampleUV: e = "texture(" + Tex(n.input) + ", " + a() + ".xy)"; break;
            case Op::SampleNearest: e = fetch("ivec2(floor(" + a() + ".xy * vec2(textureSize(" + Tex(n.input) + ", 0))))"); break;
            case Op::Varying:
                e = n.input == 0 ? "vec4(vLocal, vUv)" : n.input == 1 ? "vec4(vWorld, vHalf)" : n.input == 2 ? "vColor" : n.input == 3 ? "vParams" : "vec4(0.0)";
                break;
            case Op::Add: e = a() + " + " + b(); break;
            case Op::Sub: e = a() + " - " + b(); break;
            case Op::Mul: e = a() + " * " + b(); break;
            case Op::Div: e = a() + " / " + b(); break;
            case Op::Min: e = "min(" + a() + ", " + b() + ")"; break;
            case Op::Max: e = "max(" + a() + ", " + b() + ")"; break;
            case Op::Pow: e = "pow(" + a() + ", " + b() + ")"; break;
            case Op::Neg: e = "-" + a(); break;
            case Op::Abs: e = "abs(" + a() + ")"; break;
            case Op::Floor: e = "floor(" + a() + ")"; break;
            case Op::Fract: e = "fract(" + a() + ")"; break;
            case Op::Sqrt: e = "sqrt(" + a() + ")"; break;
            case Op::Exp: e = "exp(" + a() + ")"; break;
            case Op::Log: e = "log(" + a() + ")"; break;
            case Op::Sin: e = "sin(" + a() + ")"; break;
            case Op::Cos: e = "cos(" + a() + ")"; break;
            case Op::Less: e = "vec4(lessThan(" + a() + ", " + b() + "))"; break;
            case Op::Select: e = "mix(" + c() + ", " + b() + ", greaterThan(" + a() + ", vec4(0.0)))"; break;
            case Op::Mix: e = a() + " + (" + b() + " - " + a() + ") * " + c(); break;
            case Op::Dot3: e = "vec4(dot(" + a() + ".xyz, " + b() + ".xyz))"; break;
            case Op::Dot4: e = "vec4(dot(" + a() + ", " + b() + "))"; break;
            case Op::Swizzle: e = a() + "." + std::string{kXyzw[n.swz[0]], kXyzw[n.swz[1]], kXyzw[n.swz[2]], kXyzw[n.swz[3]]}; break;
            case Op::Combine: e = "vec4(" + a() + ".x, " + b() + ".x, " + c() + ".x, " + V(n.d) + ".x)"; break;
            case Op::Atan2: e = "atan(" + a() + ", " + b() + ")"; break;
            case Op::IAdd: case Op::ISub: case Op::IMul: case Op::IAnd: case Op::IOr: case Op::IXor: case Op::IShl: case Op::IShr: case Op::IDiv: case Op::IMod:
            case Op::ToInt: case Op::ToFloat: e = IntExpr(nodes, n); break;
            case Op::PackHalf2: e = "vec4(uintBitsToFloat(packHalf2x16(" + V(n.a) + ".xy)), 0.0, 0.0, 0.0)"; break;
            case Op::UnpackHalf2: e = "vec4(unpackHalf2x16(floatBitsToUint(" + V(n.a) + ".x)), 0.0, 0.0)"; break;
            case Op::LoopStart: e = "acc" + std::to_string(i); break;
            case Op::LoopIndex: e = "vec4(float(i" + std::to_string(n.a) + "))"; break;
            case Op::LoopEnd: e = "acc" + std::to_string(n.a); break;
            case Op::Then: e = V(n.a); break;
            case Op::BufLoad: case Op::BufStore: case Op::BufAtomic: case Op::MatMulAcc: e = "vec4(0.0)"; break; // (storage: Vulkan / software so far; Renderer skips such frames elsewhere)
            case Op::Fwidth: e = "fwidth(" + a() + ")"; break;
            case Op::Count: e = "vec4(0.0)"; break;
        }
        s += "    vec4 " + V(i) + " = " + e + ";\n";
    }
    s += "    return " + V(root.id) + ";\n}\n";
    return s;
}

} // namespace macro
