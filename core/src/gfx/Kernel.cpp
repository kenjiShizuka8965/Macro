#include "macro/core/gfx/Kernel.hpp"
#include <bit>
#include <cmath>
#include <cstring>

namespace macro::gfx {

namespace {
constexpr const char* kOpNames[] = {"const", "uniform", "pixel", "sample", "sampleUV", "clampCoord", "add", "sub", "mul", "div",
                                    "min", "max", "pow", "neg", "abs", "floor", "fract", "sqrt", "exp", "log", "sin", "cos",
                                    "less", "select", "mix", "dot3", "dot4", "swizzle", "combine", "atan2", "fwidth", "varying",
                                    "sampleNearest", "instance", "corner", "attribute", "clip", "iadd", "isub", "imul", "iand",
                                    "ior", "ixor", "ishl", "ishr", "idiv", "imod", "toInt", "toFloat", "packHalf2", "unpackHalf2", "matMulAcc", "loopStart", "loopIndex", "loopEnd",
                                    "bufLoad", "bufStore", "bufAtomic", "then", "instanceId", "rayQuery", "fma", "loopCarry", "loopCarryNext", "loopCarryResult", "matMulTile", "tensorMatMul", "subgroupAdd", "interlock"};
static_assert(sizeof(kOpNames) / sizeof(kOpNames[0]) == static_cast<std::size_t>(Op::Count));

std::uint64_t Mix64(std::uint64_t h, std::uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h * 0x100000001b3ull;
}

std::uint64_t NodeKey(const Node& n) {
    std::uint64_t h = 0xcbf29ce484222325ull;
    h = Mix64(h, static_cast<std::uint64_t>(n.op) | (std::uint64_t(n.input) << 8) | (std::uint64_t(std::uint16_t(n.dx)) << 16) |
                     (std::uint64_t(std::uint16_t(n.dy)) << 32));
    h = Mix64(h, std::uint64_t(n.swz[0]) | (std::uint64_t(n.swz[1]) << 8) | (std::uint64_t(n.swz[2]) << 16) | (std::uint64_t(n.swz[3]) << 24));
    h = Mix64(h, (std::uint64_t(n.a) << 32) | n.b);
    h = Mix64(h, (std::uint64_t(n.c) << 32) | n.d);
    h = Mix64(h, (std::uint64_t(n.base) << 32) | n.uniform);
    for (float v : n.value) { h = Mix64(h, std::bit_cast<std::uint32_t>(v)); }
    return h;
}

bool SameNode(const Node& x, const Node& y) {
    return x.op == y.op && x.input == y.input && x.swz == y.swz && x.dx == y.dx && x.dy == y.dy && x.a == y.a && x.b == y.b &&
           x.c == y.c && x.d == y.d && x.base == y.base && x.uniform == y.uniform &&
           std::memcmp(x.value.data(), y.value.data(), sizeof(x.value)) == 0;
}

KernelGraph* GraphOf(const Expr& a, const Expr& b, const Expr* c = nullptr) {
    if (a.graph) { return a.graph; }
    if (b.graph) { return b.graph; }
    return c ? c->graph : nullptr;
}

std::uint32_t Materialise(KernelGraph* g, const Expr& e) {
    if (e.graph) { return e.id; }
    Node n;
    n.op = Op::Const;
    n.value = e.Literal();
    return g->Add(n);
}

float FoldBinary(Op op, float a, float b) {
    if (IsIntOp(op)) { return IntOp(op, a, b); }
    switch (op) {
        case Op::Add: return a + b;
        case Op::Sub: return a - b;
        case Op::Mul: return a * b;
        case Op::Div: return a / b;
        case Op::Min: return a < b ? a : b;
        case Op::Max: return a > b ? a : b;
        case Op::Pow: return std::pow(a, b);
        case Op::Less: return a < b ? 1.0f : 0.0f;
        case Op::Atan2: return std::atan2(a, b);
        default: return 0.0f;
    }
}

Expr Binary(Op op, Expr a, Expr b);

/// A splatted integer constant's bits (a literal, or a Const node with four equal lanes).
bool ConstBits(const Expr& e, std::uint32_t& out) {
    if (!e.graph) {
        if (e.vec) { return false; }
        out = std::bit_cast<std::uint32_t>(e.constant);
        return true;
    }
    const Node& n = e.graph->Nodes()[e.id];
    if (n.op != Op::Const || n.value[0] != n.value[1] || n.value[0] != n.value[2] || n.value[0] != n.value[3]) { return false; }
    out = std::bit_cast<std::uint32_t>(n.value[0]);
    return std::bit_cast<std::uint32_t>(n.value[1]) == out; // (bitwise: -0 / NaN lanes)
}
Expr IntLiteral(std::uint32_t bits) { Expr r; r.constant = std::bit_cast<float>(bits); return r; }

/// Known trailing zero bits of an integer value in every lane (0 = unknown). Exact under 32-bit wraparound: a
/// product or shift that wraps keeps its low zero bits.
int TrailingZeros(const KernelGraph& g, std::uint32_t id, int depth = 0) {
    const Node& n = g.Nodes()[id];
    if (depth > 16) { return 0; }
    std::uint32_t c = 0;
    switch (n.op) {
        case Op::Const: {
            if (!ConstBits(Expr{const_cast<KernelGraph*>(&g), id}, c)) { return 0; }
            return c == 0 ? 32 : std::countr_zero(c);
        }
        case Op::IMul: return std::min(32, TrailingZeros(g, n.a, depth + 1) + TrailingZeros(g, n.b, depth + 1));
        case Op::IShl: {
            const Node& k = g.Nodes()[n.b];
            if (k.op != Op::Const || !ConstBits(Expr{const_cast<KernelGraph*>(&g), n.b}, c)) { return 0; }
            return std::min(32, TrailingZeros(g, n.a, depth + 1) + int(c & 31u));
        }
        case Op::IAdd: case Op::ISub: case Op::IOr: return std::min(TrailingZeros(g, n.a, depth + 1), TrailingZeros(g, n.b, depth + 1));
        case Op::IAnd: return std::max(TrailingZeros(g, n.a, depth + 1), TrailingZeros(g, n.b, depth + 1));
        default: return 0;
    }
}

/// Index algebra for integer ops, applied as nodes are made (tinygrad-style symbolic rewrites, all exact in 32-bit
/// wraparound arithmetic): constants to the right, x + 0, x * 1, shifts by 0, (x + c1) + c2 = x + (c1 + c2), and with
/// a known multiple of 2^s (low s bits zero): (a + c) & (2^s - 1) = c & (2^s - 1), and (a + c) >> s = (a >> s) + (c >> s)
/// - exact unless a + c wraps past 2^32, which buffer indices never do. So the word of element 4i + e is one node
/// for every e (8-bit data), or two (16-bit): neighbouring loads share them (CSE).
bool SimplifyInt(Op op, Expr& a, Expr& b, Expr& out) {
    std::uint32_t ca = 0, cb = 0;
    const bool aConst = ConstBits(a, ca), bConst = ConstBits(b, cb);
    const bool commutative = op == Op::IAdd || op == Op::IMul || op == Op::IAnd || op == Op::IOr || op == Op::IXor;
    if (commutative && aConst && !bConst) { std::swap(a, b), std::swap(ca, cb); return SimplifyInt(op, a, b, out); }
    if (!bConst || !a.graph) { return false; }
    KernelGraph& g = *a.graph;
    const Node an = g.Nodes()[a.id];
    switch (op) {
        case Op::IAdd: case Op::ISub: case Op::IOr: case Op::IXor: case Op::IShl: case Op::IShr:
            if (cb == 0) { out = a; return true; }
            break;
        case Op::IMul: if (cb == 1) { out = a; return true; } break;
        case Op::IAnd: if (cb == 0xFFFFFFFFu) { out = a; return true; } break;
        default: break;
    }
    if (op == Op::IAdd && an.op == Op::IAdd) { // (x + c1) + c2
        std::uint32_t c1 = 0;
        if (ConstBits(Expr{&g, an.b}, c1)) {
            out = Binary(Op::IAdd, Expr{&g, an.a}, IntLiteral(c1 + cb));
            return true;
        }
    }
    if ((op == Op::IShr || op == Op::IAnd) && an.op == Op::IAdd) {
        std::uint32_t c = 0;
        if (ConstBits(Expr{&g, an.b}, c)) {
            const int tz = TrailingZeros(g, an.a);
            if (op == Op::IShr) {
                const std::uint32_t s = cb & 31u;
                if (s > 0 && int(s) <= tz) { // (a + c) >> s = (a >> s) + (c >> s): the low bits of c never carry
                    out = Binary(Op::IAdd, Binary(Op::IShr, Expr{&g, an.a}, b), IntLiteral(c >> s)); // (assumes a + c does not
                    return true;                                                                     //  wrap past 2^32: indices)
                }
            } else if (cb != 0 && ((cb + 1) & cb) == 0) { // mask 2^s - 1
                const int s = std::popcount(cb);
                if (s <= tz) { out = IntLiteral(c & cb); return true; }
            }
        }
    }
    if (op == Op::IAnd && cb != 0 && ((cb + 1) & cb) == 0 && std::popcount(cb) <= TrailingZeros(g, a.id)) { out = IntLiteral(0); return true; }
    return false;
}

Expr Binary(Op op, Expr a, Expr b) {
    KernelGraph* g = GraphOf(a, b);
    if (g && IsIntOp(op) && op != Op::ToInt && op != Op::ToFloat) {
        Expr simplified;
        if (SimplifyInt(op, a, b, simplified)) { return simplified; }
    }
    if (!g) { // both literals: fold (per component when either has different components)
        Expr r;
        if (op == Op::Dot3 || op == Op::Dot4) { // (across lanes, splatted: not a per-lane op)
            const auto x = a.Literal(), y = b.Literal();
            r.constant = x[0] * y[0] + x[1] * y[1] + x[2] * y[2] + (op == Op::Dot4 ? x[3] * y[3] : 0.0f);
            return r;
        }
        if (a.vec || b.vec) {
            const auto x = a.Literal(), y = b.Literal();
            r.vec = true;
            for (int i = 0; i < 4; ++i) { r.lanes[i] = FoldBinary(op, x[i], y[i]); }
            r.constant = r.lanes[0];
            return r;
        }
        r.constant = FoldBinary(op, a.constant, b.constant);
        return r;
    }
    Node n;
    n.op = op;
    n.a = Materialise(g, a);
    n.b = Materialise(g, b);
    return {g, g->Add(n)};
}

Expr Unary(Op op, Expr a) {
    if (!a.graph && a.vec) { // per component
        Expr r;
        r.vec = true;
        for (int i = 0; i < 4; ++i) {
            Expr one;
            one.constant = a.lanes[i];
            r.lanes[i] = Unary(op, one).constant;
        }
        r.constant = r.lanes[0];
        return r;
    }
    if (!a.graph) {
        Expr r;
        const float v = a.constant;
        switch (op) {
            case Op::Neg: r.constant = -v; break;
            case Op::Abs: r.constant = std::fabs(v); break;
            case Op::Floor: r.constant = std::floor(v); break;
            case Op::Fract: r.constant = v - std::floor(v); break;
            case Op::Sqrt: r.constant = std::sqrt(v); break;
            case Op::Exp: r.constant = std::exp(v); break;
            case Op::Log: r.constant = std::log(v); break;
            case Op::Sin: r.constant = std::sin(v); break;
            case Op::Cos: r.constant = std::cos(v); break;
            case Op::ToInt: case Op::ToFloat: r.constant = IntOp(op, v, 0.0f); break;
            default: break;
        }
        return r;
    }
    Node n;
    n.op = op;
    n.a = a.id;
    return {a.graph, a.graph->Add(n)};
}

Expr Ternary(Op op, Expr a, Expr b, Expr c) {
    KernelGraph* g = GraphOf(a, b, &c);
    if (!g && (a.vec || b.vec || c.vec)) {
        Expr r;
        r.vec = true;
        const auto x = a.Literal(), y = b.Literal(), z = c.Literal();
        for (int i = 0; i < 4; ++i) { r.lanes[i] = op == Op::Select ? (x[i] > 0 ? y[i] : z[i]) : x[i] + (y[i] - x[i]) * z[i]; }
        r.constant = r.lanes[0];
        return r;
    }
    if (!g) {
        Expr r;
        r.constant = op == Op::Select ? (a.constant > 0 ? b.constant : c.constant) : a.constant + (b.constant - a.constant) * c.constant;
        return r;
    }
    Node n;
    n.op = op;
    n.a = Materialise(g, a);
    n.b = Materialise(g, b);
    n.c = Materialise(g, c);
    return {g, g->Add(n)};
}

} // namespace

const char* OpName(Op op) { return kOpNames[static_cast<std::size_t>(op)]; }
bool IsUnary(Op op) { return (op >= Op::Neg && op <= Op::Cos) || op == Op::ToInt || op == Op::ToFloat; }
bool IsBinary(Op op) {
    return (op >= Op::Add && op <= Op::Pow) || op == Op::Less || op == Op::Dot3 || op == Op::Dot4 || op == Op::Atan2 || (op >= Op::IAdd && op <= Op::IMod);
}
bool IsIntOp(Op op) { return op >= Op::IAdd && op <= Op::ToFloat; }

float IntOp(Op op, float a, float b) {
    const std::uint32_t x = std::bit_cast<std::uint32_t>(a), y = std::bit_cast<std::uint32_t>(b);
    std::uint32_t r = 0;
    switch (op) {
        case Op::IAdd: r = x + y; break;
        case Op::ISub: r = x - y; break;
        case Op::IMul: r = x * y; break;
        case Op::IAnd: r = x & y; break;
        case Op::IOr: r = x | y; break;
        case Op::IXor: r = x ^ y; break;
        case Op::IShl: r = x << (y & 31u); break;
        case Op::IShr: r = x >> (y & 31u); break;
        case Op::IDiv: r = y ? x / y : 0u; break;
        case Op::IMod: r = y ? x % y : 0u; break;
        case Op::ToInt: // towards zero; out of range as x86 cvttps2dq (0x80000000) - GPUs differ there (documented)
            r = (a > -2147483648.0f && a < 2147483648.0f) ? std::uint32_t(std::int32_t(a)) : 0x80000000u;
            break;
        case Op::ToFloat: return float(std::int32_t(x));
        default: break;
    }
    return std::bit_cast<float>(r);
}

std::uint32_t KernelGraph::Find(const Node& n, std::uint64_t h) const {
    if (m_index.v.empty()) { return kNone; }
    const std::size_t mask = m_index.v.size() - 1;
    for (std::size_t i = h & mask;; i = (i + 1) & mask) {
        const auto& [key, id] = m_index.v[i];
        if (id == kNone) { return kNone; }
        if (key == h && SameNode(m_nodes[id], n)) { return id; }
    }
}

// Simplification at construction, so every path that builds graphs (the Expr operators, fusion's CopyNode, vertex
// programs) produces the same small graph and every backend emits less code:
//   - constant folding: ops whose operands are all Const nodes become one Const (Swizzle/Combine/Dot/Fwidth too);
//   - identities: x+0, x-0, x*1, x/1, -(-x), min/max(x,x), mix(a,b,0|1), mix(a,a,t), select on a constant or with
//     equal branches, swizzle.xyzw, swizzle of a swizzle, combine(v.x, v.y, ...) of one source -> one swizzle.
// Not folded: x*0 (NaN/inf semantics), x/c -> x*(1/c) (last-bit differences between backends), uniforms (values
// change without recompiling).
std::uint32_t KernelGraph::Simplify(Node& n) {
    const auto isConst = [&](std::uint32_t id) { return id != kNone && m_nodes[id].op == Op::Const; };
    const auto allEqual = [&](std::uint32_t id, float v) {
        if (!isConst(id)) { return false; }
        for (float x : m_nodes[id].value) {
            if (x != v) { return false; }
        }
        return true;
    };
    const auto constant = [&](const std::array<float, 4>& v) {
        Node k;
        k.op = Op::Const;
        k.value = v;
        return Add(k);
    };
    const auto val = [&](std::uint32_t id) { return m_nodes[id].value; };
    const Op op = n.op;
    // ---- constant folding
    if (IsUnary(op) && isConst(n.a)) {
        std::array<float, 4> r = val(n.a);
        for (float& v : r) {
            switch (op) {
                case Op::Neg: v = -v; break;
                case Op::Abs: v = std::fabs(v); break;
                case Op::Floor: v = std::floor(v); break;
                case Op::Fract: v = v - std::floor(v); break;
                case Op::Sqrt: v = std::sqrt(v); break;
                case Op::Exp: v = std::exp(v); break;
                case Op::Log: v = std::log(v); break;
                case Op::Sin: v = std::sin(v); break;
                case Op::Cos: v = std::cos(v); break;
                case Op::ToInt: case Op::ToFloat: v = IntOp(op, v, 0.0f); break;
                default: break;
            }
        }
        return constant(r);
    }
    if (IsBinary(op) && isConst(n.a) && isConst(n.b)) {
        const auto a = val(n.a), b = val(n.b);
        std::array<float, 4> r{};
        if (op == Op::Dot3 || op == Op::Dot4) {
            float d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + (op == Op::Dot4 ? a[3] * b[3] : 0.0f);
            r = {d, d, d, d};
        } else {
            for (int k = 0; k < 4; ++k) { r[std::size_t(k)] = FoldBinary(op, a[std::size_t(k)], b[std::size_t(k)]); }
        }
        return constant(r);
    }
    if ((op == Op::Select || op == Op::Mix) && isConst(n.a) && isConst(n.b) && isConst(n.c)) {
        const auto a = val(n.a), b = val(n.b), c = val(n.c);
        std::array<float, 4> r{};
        for (std::size_t k = 0; k < 4; ++k) { r[k] = op == Op::Select ? (a[k] > 0.0f ? b[k] : c[k]) : a[k] + (b[k] - a[k]) * c[k]; }
        return constant(r);
    }
    if (op == Op::Fwidth && isConst(n.a)) { return constant({0, 0, 0, 0}); }
    if (op == Op::Swizzle && isConst(n.a)) {
        const auto a = val(n.a);
        return constant({a[n.swz[0]], a[n.swz[1]], a[n.swz[2]], a[n.swz[3]]});
    }
    if (op == Op::Combine && isConst(n.a) && isConst(n.b) && isConst(n.c) && isConst(n.d)) {
        return constant({val(n.a)[0], val(n.b)[0], val(n.c)[0], val(n.d)[0]});
    }
    // ---- identities
    switch (op) {
        case Op::Add:
            if (allEqual(n.b, 0.0f)) { return n.a; }
            if (allEqual(n.a, 0.0f)) { return n.b; }
            break;
        case Op::Sub:
            if (allEqual(n.b, 0.0f)) { return n.a; }
            break;
        case Op::Mul:
            if (allEqual(n.b, 1.0f)) { return n.a; }
            if (allEqual(n.a, 1.0f)) { return n.b; }
            break;
        case Op::Div:
            if (allEqual(n.b, 1.0f)) { return n.a; }
            break;
        case Op::Neg:
            if (m_nodes[n.a].op == Op::Neg) { return m_nodes[n.a].a; }
            break;
        case Op::Min: case Op::Max:
            if (n.a == n.b) { return n.a; }
            break;
        case Op::Mix:
            if (allEqual(n.c, 0.0f) || n.a == n.b) { return n.a; }
            if (allEqual(n.c, 1.0f)) { return n.b; }
            break;
        case Op::Clip:
            if (isConst(n.a) && val(n.a)[0] >= 0.0f) { return n.b; } // never discards
            break;
        case Op::Select:
            if (n.b == n.c) { return n.b; }
            if (isConst(n.a)) {
                const auto a = val(n.a);
                if (a[0] > 0 && a[1] > 0 && a[2] > 0 && a[3] > 0) { return n.b; }
                if (a[0] <= 0 && a[1] <= 0 && a[2] <= 0 && a[3] <= 0) { return n.c; }
            }
            break;
        case Op::Swizzle: {
            if (m_nodes[n.a].op == Op::Swizzle) { // .zyx of .wzyx -> one swizzle of the source
                const Node& inner = m_nodes[n.a];
                n.a = inner.a;
                n.swz = {inner.swz[n.swz[0]], inner.swz[n.swz[1]], inner.swz[n.swz[2]], inner.swz[n.swz[3]]};
            }
            if (m_nodes[n.a].op == Op::Combine && n.swz[0] == n.swz[1] && n.swz[0] == n.swz[2] && n.swz[0] == n.swz[3]) {
                // (a, b, c, d).yyyy = b.xxxx: skips the Combine, so maths on one component stays independent of the
                // others (the software backend hoists uv.y out of the row when uv.x varies per pixel)
                const Node& comb = m_nodes[n.a];
                const std::uint32_t parts[4] = {comb.a, comb.b, comb.c, comb.d};
                const std::uint32_t part = parts[n.swz[0]];
                if (m_nodes[part].op == Op::Swizzle && m_nodes[part].swz[0] == m_nodes[part].swz[1] && m_nodes[part].swz[0] == m_nodes[part].swz[2] &&
                    m_nodes[part].swz[0] == m_nodes[part].swz[3]) {
                    return part; // already a splat
                }
                n.a = part;
                n.swz = {0, 0, 0, 0};
                if (const std::uint32_t r = Simplify(n); r != kNone) { return r; }
                break;
            }
            if (n.swz == std::array<std::uint8_t, 4>{0, 1, 2, 3}) { return n.a; }
            break;
        }
        case Op::Combine: { // (v.x, v.y, v.z, v.w) or any components of one source -> a swizzle of it
            const std::uint32_t parts[4] = {n.a, n.b, n.c, n.d};
            std::uint32_t source = kNone;
            std::array<std::uint8_t, 4> swz{};
            bool one = true;
            for (int k = 0; k < 4 && one; ++k) {
                const Node& p = m_nodes[parts[k]];
                const std::uint32_t src = p.op == Op::Swizzle ? p.a : parts[k];
                const std::uint8_t comp = p.op == Op::Swizzle ? p.swz[0] : 0;
                if (source == kNone) { source = src; }
                one = src == source;
                swz[std::size_t(k)] = comp;
            }
            if (one && source != kNone && m_nodes[source].op != Op::Const) {
                Node s;
                s.op = Op::Swizzle;
                s.a = source;
                s.swz = swz;
                return Add(s);
            }
            break;
        }
        default: break;
    }
    return kNone;
}

std::uint32_t KernelGraph::Add(const Node& in) {
    if (m_index.v.empty() && !m_nodes.empty()) { RebuildIndex(); } // a copy: its table was not copied
    Node n = in;
    const bool shared = n.op != Op::LoopStart && n.op != Op::LoopCarry && n.op != Op::LoopCarryNext; // every loop (and carry) is its own (copies of a graph get their own loops too)
    if (n.op != Op::Const && shared) {
        if (const std::uint32_t same = Simplify(n); same != kNone) { return same; }
    }
    const std::uint64_t h = NodeKey(n);
    if (shared) {
        if (const std::uint32_t existing = Find(n, h); existing != kNone) { return existing; }
    }
    const auto id = static_cast<std::uint32_t>(m_nodes.size());
    m_nodes.push_back(n);
    if ((m_nodes.size() + 1) * 2 > m_index.v.size()) { // keep the table at most half full
        std::vector<std::pair<std::uint64_t, std::uint32_t>> old(std::max<std::size_t>(64, m_index.v.size() * 2), {0, kNone});
        old.swap(m_index.v);
        const std::size_t mask = m_index.v.size() - 1;
        for (std::uint32_t i = 0; i < m_nodes.size(); ++i) {
            const std::uint64_t k = NodeKey(m_nodes[i]);
            std::size_t s = k & mask;
            while (m_index.v[s].second != kNone) { s = (s + 1) & mask; }
            m_index.v[s] = {k, i};
        }
        return id;
    }
    const std::size_t mask = m_index.v.size() - 1;
    std::size_t s = h & mask;
    while (m_index.v[s].second != kNone) { s = (s + 1) & mask; }
    m_index.v[s] = {h, id};
    return id;
}

std::uint32_t KernelGraph::OpKinds() const {
    if (m_opKindsFor != m_nodes.size()) {
        std::uint32_t k = 0;
        for (const Node& n : m_nodes) {
            k |= (n.op == Op::LoopStart ? 1u : 0u) | (n.op == Op::BufLoad || n.op == Op::BufStore || n.op == Op::BufAtomic ? 2u : 0u) |
                 (n.op == Op::BufStore || n.op == Op::BufAtomic ? 4u : 0u); // 4: writes
        }
        m_opKinds = k, m_opKindsFor = m_nodes.size();
    }
    return m_opKinds;
}

void KernelGraph::RebuildIndex() {
    std::size_t size = 64;
    while ((m_nodes.size() + 1) * 2 > size) { size *= 2; }
    m_index.v.assign(size, {0, kNone});
    const std::size_t mask = size - 1;
    for (std::uint32_t i = 0; i < m_nodes.size(); ++i) {
        const std::uint64_t k = NodeKey(m_nodes[i]);
        std::size_t slot = k & mask;
        while (m_index.v[slot].second != kNone) { slot = (slot + 1) & mask; }
        m_index.v[slot] = {k, i};
    }
}

void KernelGraph::SetInRange(std::uint32_t node, bool inRange) {
    if (node >= m_nodes.size()) { return; }
    const std::uint32_t want = inRange ? 0u : kNone;
    if (m_nodes[node].base == want) { return; }
    m_nodes.mut()[node].base = want;
    m_nodesHashed = ~std::size_t(0); // (the cached node hash is stale)
}

std::uint64_t KernelGraph::Hash() const {
    std::uint64_t h = Mix64(0x84222325cbf29ce4ull, (std::uint64_t(root) << 8) | inputCount | (std::uint64_t(sharedWords) << 40));
    for (std::uint32_t o : outputs) { h = Mix64(h, 0x6f7574ull ^ (std::uint64_t(o) << 24)); }
    if (flatFrom != ~0u) { h = Mix64(h, 0x666c6174ull ^ (std::uint64_t(flatFrom) << 32)); }
    // The nodes' part, cached: nodes only change through Add (which clears it). Prebuilt graphs (materials) are
    // hashed every frame by FrameShape - thousands of nodes per pass.
    if (m_nodesHashed != m_nodes.size()) {
        std::uint64_t nh = 0x9ae16a3b2f90404full;
        for (const Node& n : m_nodes) {
            Node s = n;
            if (s.op == Op::Uniform) { s.value = {}; } // values are data, not shape (uniform *index* stays)
            nh = Mix64(nh, NodeKey(s));
        }
        m_nodesHash = nh, m_nodesHashed = m_nodes.size();
    }
    return Mix64(h, m_nodesHash);
}

std::uint32_t KernelGraph::Cost() const {
    bool loops = false;
    for (const Node& n : m_nodes) { loops = loops || n.op == Op::LoopStart; }
    const LoopInfo info = loops ? AnalyseLoops(*this) : LoopInfo{};
    std::uint64_t c = 0;
    for (std::uint32_t i = 0; i < m_nodes.size(); ++i) {
        const Node& n = m_nodes[i];
        std::uint64_t w = (n.op == Op::Const || n.op == Op::Uniform || n.op == Op::Swizzle) ? 0 : (n.op == Op::Sample || n.op == Op::SampleUV || n.op == Op::SampleNearest) ? 2 : 1;
        for (std::uint32_t l = loops ? info.inner[i] : kNone; l != kNone && w; l = m_nodes[l].b) { w *= std::uint64_t(std::max<int>(1, m_nodes[l].dx)); }
        c += w;
    }
    return std::uint32_t(std::min<std::uint64_t>(c, 0xffffffffu));
}

bool LoopWritesShared(const KernelGraph& graph, const LoopInfo& loops, std::uint32_t start) {
    const auto& nodes = graph.Nodes();
    for (std::uint32_t i = 0; i < nodes.size() && i < loops.inner.size(); ++i) {
        const Node& n = nodes[i];
        if ((n.op != Op::BufStore && n.op != Op::BufAtomic) || n.input != std::uint8_t(KernelContext::kShared)) { continue; }
        for (std::uint32_t l = loops.inner[i], guard = 0; l != kNone && l < loops.inner.size() && guard < 64; l = loops.inner[l], ++guard) {
            if (l == start) { return true; }
        }
    }
    return false;
}

LoopInfo AnalyseLoops(const KernelGraph& graph) {
    const auto& nodes = graph.Nodes();
    const std::uint32_t count = std::uint32_t(nodes.size());
    LoopInfo info;
    info.inner.assign(count, kNone);
    info.end.assign(count, kNone);
    info.number.assign(count, kNone);
    std::vector<int> depth(count, 0);
    // Is loop `outer` (kNone = the top) `inner` itself or one that encloses it?
    const auto encloses = [&](std::uint32_t outer, std::uint32_t in) {
        for (std::uint32_t l = in;; l = nodes[l].b) {
            if (l == outer) { return true; }
            if (l == kNone) { return false; }
        }
    };
    const auto innerOf = [&](std::uint32_t o) { return o == kNone ? kNone : info.inner[o]; };
    for (std::uint32_t i = 0; i < count; ++i) {
        const Node& n = nodes[i];
        if (n.op == Op::LoopStart) {
            info.inner[i] = i;
            info.number[i] = info.loops++;
            depth[i] = n.b == kNone ? 1 : depth[n.b] + 1;
            const bool parentOk = n.b == kNone || (n.b < i && nodes[n.b].op == Op::LoopStart);
            info.valid = info.valid && parentOk && n.dx >= 1 && n.dx <= kMaxLoopCount && depth[i] <= kMaxLoopDepth && info.loops <= std::uint32_t(kMaxLoops) &&
                         (!parentOk || (encloses(innerOf(n.a), n.b) && encloses(innerOf(n.c), n.b)));
            continue;
        }
        if (n.op == Op::LoopEnd) {
            const std::uint32_t s = n.a;
            const bool ok = s != kNone && nodes[s].op == Op::LoopStart && info.end[s] == kNone;
            info.valid = info.valid && ok && (innerOf(n.b) == s || encloses(innerOf(n.b), nodes[s].b)) &&
                         (n.c == kNone || innerOf(n.c) == s || encloses(innerOf(n.c), nodes[s].b));
            if (ok) { info.end[s] = i, info.inner[i] = nodes[s].b; }
            continue;
        }
        if (n.op == Op::LoopCarryResult) { // after the loop: where its LoopEnd is
            const bool ok = n.a != kNone && n.a < i && nodes[n.a].op == Op::LoopCarry && n.b != kNone && n.b < i && nodes[n.b].op == Op::LoopEnd && nodes[n.b].a == nodes[n.a].a;
            info.valid = info.valid && ok;
            info.inner[i] = ok ? info.inner[n.b] : kNone;
            continue;
        }
        if ((n.op == Op::LoopCarry && (n.a == kNone || nodes[n.a].op != Op::LoopStart)) || (n.op == Op::LoopCarryNext && (n.a == kNone || nodes[n.a].op != Op::LoopCarry))) {
            info.valid = false;
        }
        std::uint32_t deepest = kNone;
        for (std::uint32_t o : {n.a, n.b, n.c, n.d, n.base}) {
            const std::uint32_t l = innerOf(o);
            if (encloses(deepest, l)) {
                deepest = l;
            } else if (!encloses(l, deepest)) {
                info.valid = false; // operands from two loops that are not nested
            }
        }
        info.inner[i] = deepest;
        if (n.op == Op::Clip && deepest != kNone) { info.valid = false; }
    }
    for (std::uint32_t i = 0; i < count; ++i) { // used after its loop ended (or the loop never ended)
        for (std::uint32_t l = info.inner[i]; l != kNone; l = nodes[l].b) {
            if (info.end[l] == kNone || i > info.end[l]) { info.valid = false; }
        }
    }
    return info;
}

TileCarries AnalyseTileCarries(const KernelGraph& graph, std::uint32_t eligibleK, bool halfOnly) {
    const auto& nodes = graph.Nodes();
    const std::uint32_t count = std::uint32_t(nodes.size());
    TileCarries t;
    t.matrix.assign(count, false), t.owner.assign(count, kNone);
    auto eligible = [&](std::uint32_t i) {
        return i != kNone && nodes[i].op == Op::MatMulTile && nodes[i].dx % std::int16_t(eligibleK) == 0 && (!halfOnly || nodes[i].dy == 1);
    };
    std::vector<std::uint32_t> nextOf(count, kNone);
    for (std::uint32_t i = 0; i < count; ++i) { if (nodes[i].op == Op::LoopCarryNext && nodes[i].a != kNone) { nextOf[nodes[i].a] = i; } }
    for (std::uint32_t i = 0; i < count; ++i) { t.matrix[i] = eligible(i); }
    for (std::uint32_t c = 0; c < count; ++c) { // a carry: its next value is a tile, and only tiles (as their C) read it
        if (nodes[c].op != Op::LoopCarry || nextOf[c] == kNone || !eligible(nodes[nextOf[c]].b)) { continue; }
        bool ok = true;
        for (std::uint32_t u = 0; u < count && ok; ++u) {
            const Node& un = nodes[u];
            for (std::uint32_t o : {un.a, un.b, un.c, un.d, un.base}) {
                if (o == c) { ok = ok && ((un.op == Op::LoopCarryNext && un.a == c) || (un.op == Op::LoopCarryResult && un.a == c) || (eligible(u) && un.a == c && un.b != c)); }
            }
        }
        t.matrix[c] = ok;
    }
    std::uint32_t next = 0;
    for (std::uint32_t i = 0; i < count; ++i) { if (nodes[i].op == Op::LoopCarry && t.matrix[i]) { t.owner[i] = next++; } }
    for (std::uint32_t i = 0; i < count; ++i) {
        if (!eligible(i)) { continue; }
        const std::uint32_t a = nodes[i].a;
        t.owner[i] = a != kNone && t.matrix[a] && t.owner[a] != kNone ? t.owner[a] : next++;
    }
    for (std::uint32_t c = 0; c < count; ++c) { // the next value must be the same chain's (else: a plain float4 carry)
        if (nodes[c].op == Op::LoopCarry && t.matrix[c] && t.owner[nodes[nextOf[c]].b] != t.owner[c]) { t.matrix[c] = false; }
    }
    return t;
}

std::vector<EmitStep> EmissionOrder(const KernelGraph& graph, const std::vector<bool>& live, const LoopInfo& loops) {
    const auto& nodes = graph.Nodes();
    std::vector<EmitStep> steps;
    if (loops.loops == 0) {
        for (std::uint32_t i = 0; i < nodes.size(); ++i) {
            if (live[i]) { steps.push_back({EmitStep::Node, i}); }
        }
        return steps;
    }
    // members[k]: live nodes whose innermost loop is loop number k (the top level is the last list), in index order
    std::vector<std::vector<std::uint32_t>> members(loops.loops + 1);
    for (std::uint32_t i = 0; i < nodes.size(); ++i) {
        if (!live[i]) { continue; }
        const std::uint32_t l = loops.inner[i];
        members[l == kNone ? loops.loops : loops.number[l]].push_back(i);
    }
    const auto emit = [&](const auto& self, std::uint32_t list) -> void {
        for (std::uint32_t i : members[list]) {
            if (nodes[i].op == Op::LoopEnd) {
                const std::uint32_t s = nodes[i].a;
                steps.push_back({EmitStep::Open, s});
                self(self, loops.number[s]);
                steps.push_back({EmitStep::Close, s});
            }
            steps.push_back({EmitStep::Node, i});
        }
    };
    emit(emit, loops.loops);
    return steps;
}

Expr::Expr(float v) { constant = v; }

Expr Expr::Swz(int i, int j, int k, int l) const {
    if (!graph) {
        if (!vec) { return *this; }
        Expr r;
        r.vec = true, r.lanes = {lanes[std::size_t(i)], lanes[std::size_t(j)], lanes[std::size_t(k)], lanes[std::size_t(l)]};
        r.constant = r.lanes[0];
        return r;
    }
    Node n;
    n.op = Op::Swizzle;
    n.a = id;
    n.swz = {std::uint8_t(i), std::uint8_t(j), std::uint8_t(k), std::uint8_t(l)};
    return {graph, graph->Add(n)};
}

Expr operator+(Expr a, Expr b) { return Binary(Op::Add, a, b); }
Expr operator-(Expr a, Expr b) { return Binary(Op::Sub, a, b); }
Expr operator*(Expr a, Expr b) { return Binary(Op::Mul, a, b); }
Expr operator/(Expr a, Expr b) { return Binary(Op::Div, a, b); }
Expr operator-(Expr a) { return Unary(Op::Neg, a); }
Expr Min(Expr a, Expr b) { return Binary(Op::Min, a, b); }
Expr Max(Expr a, Expr b) { return Binary(Op::Max, a, b); }
Expr Pow(Expr a, Expr b) { return Binary(Op::Pow, a, b); }
Expr Clamp(Expr v, Expr lo, Expr hi) { return Min(Max(v, lo), hi); }
Expr Saturate(Expr v) { return Clamp(v, 0.0f, 1.0f); }
Expr Abs(Expr a) { return Unary(Op::Abs, a); }
Expr Floor(Expr a) { return Unary(Op::Floor, a); }
Expr Fract(Expr a) { return Unary(Op::Fract, a); }
Expr Sqrt(Expr a) { return Unary(Op::Sqrt, a); }
Expr Exp(Expr a) { return Unary(Op::Exp, a); }
Expr Log(Expr a) { return Unary(Op::Log, a); }
Expr Sin(Expr a) { return Unary(Op::Sin, a); }
Expr Cos(Expr a) { return Unary(Op::Cos, a); }
Expr Less(Expr a, Expr b) { return Binary(Op::Less, a, b); }
Expr Select(Expr cond, Expr whenPositive, Expr otherwise) { return Ternary(Op::Select, cond, whenPositive, otherwise); }
Expr Mix(Expr a, Expr b, Expr t) { return Ternary(Op::Mix, a, b, t); }
Expr Dot3(Expr a, Expr b) { return Binary(Op::Dot3, a, b); }
Expr Dot4(Expr a, Expr b) { return Binary(Op::Dot4, a, b); }
Expr Atan2(Expr y, Expr x) { return Binary(Op::Atan2, y, x); }
Expr Bits(std::uint32_t v) {
    Expr r;
    r.constant = std::bit_cast<float>(v);
    return r;
}
Expr IAdd(Expr a, Expr b) { return Binary(Op::IAdd, a, b); }
Expr ISub(Expr a, Expr b) { return Binary(Op::ISub, a, b); }
Expr IMul(Expr a, Expr b) { return Binary(Op::IMul, a, b); }
Expr IAnd(Expr a, Expr b) { return Binary(Op::IAnd, a, b); }
Expr IOr(Expr a, Expr b) { return Binary(Op::IOr, a, b); }
Expr IXor(Expr a, Expr b) { return Binary(Op::IXor, a, b); }
Expr IShl(Expr a, Expr b) { return Binary(Op::IShl, a, b); }
Expr IShr(Expr a, Expr b) { return Binary(Op::IShr, a, b); }
namespace {
/// b's bits when b is a constant with the same power of two in every component (0 otherwise).
std::uint32_t PowerOfTwo(Expr b) {
    std::array<float, 4> lanes{b.constant, b.constant, b.constant, b.constant}; // (a graph-less literal: Bits(8))
    if (b.graph) {
        const Node& n = b.graph->Nodes()[b.id];
        if (n.op != Op::Const) { return 0; }
        lanes = n.value;
    } else if (b.vec) {
        lanes = b.lanes;
    }
    const std::uint32_t v = std::bit_cast<std::uint32_t>(lanes[0]);
    for (float c : lanes) { if (std::bit_cast<std::uint32_t>(c) != v) { return 0; } }
    return v != 0 && (v & (v - 1)) == 0 ? v : 0;
}
} // namespace
Expr IDiv(Expr a, Expr b) {
    if (const std::uint32_t p = PowerOfTwo(b)) { return p == 1 ? a : IShr(a, Bits(std::uint32_t(std::countr_zero(p)))); }
    return Binary(Op::IDiv, a, b);
}
Expr IMod(Expr a, Expr b) {
    if (const std::uint32_t p = PowerOfTwo(b)) { return IAnd(a, Bits(p - 1)); }
    return Binary(Op::IMod, a, b);
}
Expr ToInt(Expr a) { return Unary(Op::ToInt, a); }
Expr ToFloat(Expr a) { return Unary(Op::ToFloat, a); }
Expr PackHalf2(Expr ab) {
    if (!ab.graph) { return Bits(0); } // (literals: not supported - pack on the CPU)
    Node n;
    n.op = Op::PackHalf2, n.a = ab.id;
    return Expr(ab.graph, ab.graph->Add(n));
}
Expr UnpackHalf2(Expr word) {
    if (!word.graph) { return Expr(0.0f); }
    Node n;
    n.op = Op::UnpackHalf2, n.a = word.id;
    return Expr(word.graph, word.graph->Add(n));
}
Expr Fwidth(Expr a) {
    if (!a.graph) { return Expr(0.0f); } // a constant does not change across pixels
    Node n;
    n.op = Op::Fwidth;
    n.a = a.id;
    return {a.graph, a.graph->Add(n)};
}

Expr ClipIfNegative(Expr test, Expr value) {
    if (!test.graph && test.constant >= 0.0f) { return value; } // never discards
    KernelGraph* g = GraphOf(test, value);
    if (!g) { return value; } // no graph to put a discard in: literals only (callers always have one)
    Node n;
    n.op = Op::Clip;
    n.a = Materialise(g, test), n.b = Materialise(g, value);
    return {g, g->Add(n)};
}

Expr Combine(Expr x, Expr y, Expr z, Expr w) {
    KernelGraph* g = x.graph ? x.graph : y.graph ? y.graph : z.graph ? z.graph : w.graph;
    if (!g) { // all literals: a vector literal (made a Const node when it meets an expression)
        Expr r;
        r.vec = true, r.lanes = {x.Literal()[0], y.Literal()[0], z.Literal()[0], w.Literal()[0]};
        r.constant = r.lanes[0];
        return r;
    }
    Node n;
    n.op = Op::Combine;
    n.a = Materialise(g, x);
    n.b = Materialise(g, y);
    n.c = Materialise(g, z);
    n.d = Materialise(g, w);
    return {g, g->Add(n)};
}

Expr Luma(Expr rgb) {
    if (!rgb.graph) { return rgb; }
    Node k;
    k.op = Op::Const;
    k.value = {0.2126f, 0.7152f, 0.0722f, 0.0f};
    return Dot3(rgb, Expr(rgb.graph, rgb.graph->Add(k)));
}

Expr KernelContext::Sample(int input, int dx, int dy) {
    Node n;
    n.op = Op::Sample;
    n.input = static_cast<std::uint8_t>(input);
    n.dx = static_cast<std::int16_t>(dx);
    n.dy = static_cast<std::int16_t>(dy);
    return {&m_graph, m_graph.Add(n)};
}

Expr KernelContext::SampleUV(int input, Expr uv) {
    Node n;
    n.op = Op::SampleUV;
    n.input = static_cast<std::uint8_t>(input);
    n.a = Materialise(&m_graph, uv);
    return {&m_graph, m_graph.Add(n)};
}

Expr KernelContext::Pixel() {
    Node n;
    n.op = Op::Pixel;
    return {&m_graph, m_graph.Add(n)};
}

Expr KernelContext::Varying(int i) {
    Node n;
    n.op = Op::Varying;
    n.input = static_cast<std::uint8_t>(i);
    return {&m_graph, m_graph.Add(n)};
}

Expr KernelContext::Instance(int i) {
    Node n;
    n.op = Op::Instance;
    n.input = static_cast<std::uint8_t>(i);
    return {&m_graph, m_graph.Add(n)};
}

Expr KernelContext::InstanceIndex() {
    Node n;
    n.op = Op::InstanceId;
    return {&m_graph, m_graph.Add(n)};
}

Expr KernelContext::Attribute(int i) {
    Node n;
    n.op = Op::Attribute;
    n.input = static_cast<std::uint8_t>(i);
    return {&m_graph, m_graph.Add(n)};
}

Expr KernelContext::Corner() {
    Node n;
    n.op = Op::Corner;
    return {&m_graph, m_graph.Add(n)};
}

void EvaluateVertex(const KernelGraph& graph, const float* instance, float cornerX, float cornerY, std::array<float, 4>* outputs) {
    const float corner[1][2] = {{cornerX, cornerY}};
    VertexScratch scratch;
    EvaluateVertices(graph, instance, corner, 1, outputs, scratch);
}

void EvaluateVertices(const KernelGraph& graph, const float* instance, const float (*corners)[2], int cornerCount,
                      std::array<float, 4>* outputs, VertexScratch& scratch, const float* attributes, std::size_t attributeStride) {
    const auto& nodes = graph.Nodes();
    auto& v = scratch.values;
    auto& perCorner = scratch.perCorner;
    v.resize(nodes.size());
    perCorner.assign(nodes.size(), 0);
    float cornerX = corners ? corners[0][0] : 0.0f, cornerY = corners ? corners[0][1] : 0.0f;
    const float* attr = attributes;
    auto map1 = [&](std::uint32_t a, float (*f)(float)) {
        std::array<float, 4> r;
        for (int k = 0; k < 4; ++k) { r[k] = f(v[a][k]); }
        return r;
    };
    auto map2 = [&](std::uint32_t a, std::uint32_t b, auto f) {
        std::array<float, 4> r;
        for (int k = 0; k < 4; ++k) { r[k] = f(v[a][k], v[b][k]); }
        return r;
    };
    auto eval = [&](std::size_t i) {
        const Node& n = nodes[i];
        std::array<float, 4> r{};
        switch (n.op) {
            case Op::Const: r = n.value; break;
            case Op::Instance: r.fill(instance[n.input]); break;
            case Op::Corner: r = {cornerX, cornerY, 0.0f, 0.0f}; break;
            case Op::Attribute: r.fill(attr ? attr[n.input] : 0.0f); break;
            case Op::InstanceId: r.fill(scratch.instanceId); break;
            case Op::BufLoad: { // the pass's storage buffers, read only (out of range: 0)
                const std::uint32_t idx = std::bit_cast<std::uint32_t>(v[n.a][0]);
                const auto buf = n.input < scratch.buffers.size() ? scratch.buffers[n.input] : std::span<const std::uint32_t>();
                for (int k = 0; k < 4; ++k) {
                    const std::uint32_t at = n.dx == 1 ? 0u : std::uint32_t(k);
                    r[std::size_t(k)] = std::bit_cast<float>(idx < buf.size() && buf.size() - idx > at ? buf[idx + at] : 0u);
                }
                break;
            }
            case Op::Add: r = map2(n.a, n.b, [](float x, float y) { return x + y; }); break;
            case Op::Sub: r = map2(n.a, n.b, [](float x, float y) { return x - y; }); break;
            case Op::Mul: r = map2(n.a, n.b, [](float x, float y) { return x * y; }); break;
            case Op::Div: r = map2(n.a, n.b, [](float x, float y) { return x / y; }); break;
            case Op::Min: r = map2(n.a, n.b, [](float x, float y) { return std::fmin(x, y); }); break;
            case Op::Max: r = map2(n.a, n.b, [](float x, float y) { return std::fmax(x, y); }); break;
            case Op::Pow: r = map2(n.a, n.b, [](float x, float y) { return std::pow(x, y); }); break;
            case Op::Atan2: r = map2(n.a, n.b, [](float y, float x) { return std::atan2(y, x); }); break;
            case Op::Less: r = map2(n.a, n.b, [](float x, float y) { return x < y ? 1.0f : 0.0f; }); break;
            case Op::Neg: r = map1(n.a, [](float x) { return -x; }); break;
            case Op::Abs: r = map1(n.a, [](float x) { return std::fabs(x); }); break;
            case Op::Floor: r = map1(n.a, [](float x) { return std::floor(x); }); break;
            case Op::Fract: r = map1(n.a, [](float x) { return x - std::floor(x); }); break;
            case Op::Sqrt: r = map1(n.a, [](float x) { return std::sqrt(x); }); break;
            case Op::Exp: r = map1(n.a, [](float x) { return std::exp(x); }); break;
            case Op::Log: r = map1(n.a, [](float x) { return std::log(x); }); break;
            case Op::Sin: r = map1(n.a, [](float x) { return std::sin(x); }); break;
            case Op::Cos: r = map1(n.a, [](float x) { return std::cos(x); }); break;
            case Op::Select:
                for (int k = 0; k < 4; ++k) { r[k] = v[n.a][k] > 0.0f ? v[n.b][k] : v[n.c][k]; }
                break;
            case Op::Clip: r = v[n.b]; break; // the reference evaluator has no pixels to drop
            case Op::Mix:
                for (int k = 0; k < 4; ++k) { r[k] = v[n.a][k] + (v[n.b][k] - v[n.a][k]) * v[n.c][k]; }
                break;
            case Op::Dot3: r.fill(v[n.a][0] * v[n.b][0] + v[n.a][1] * v[n.b][1] + v[n.a][2] * v[n.b][2]); break;
            case Op::Dot4: r.fill(v[n.a][0] * v[n.b][0] + v[n.a][1] * v[n.b][1] + v[n.a][2] * v[n.b][2] + v[n.a][3] * v[n.b][3]); break;
            case Op::Swizzle:
                for (int k = 0; k < 4; ++k) { r[k] = v[n.a][n.swz[static_cast<std::size_t>(k)]]; }
                break;
            case Op::Combine: r = {v[n.a][0], v[n.b][0], v[n.c][0], v[n.d][0]}; break;
            case Op::IAdd: case Op::ISub: case Op::IMul: case Op::IAnd: case Op::IOr: case Op::IXor: case Op::IShl: case Op::IShr: case Op::IDiv: case Op::IMod:
                for (int k = 0; k < 4; ++k) { r[k] = IntOp(n.op, v[n.a][k], v[n.b][k]); }
                break;
            case Op::ToInt: case Op::ToFloat:
                for (int k = 0; k < 4; ++k) { r[k] = IntOp(n.op, v[n.a][k], 0.0f); }
                break;
            default: break; // pixels, textures, varyings, uniforms: not available to vertex programs
        }
        v[i] = r;
    };
    bool hasLoops = false;
    for (const Node& n : nodes) { hasLoops = hasLoops || n.op == Op::LoopStart; }
    if (hasLoops) { // in emission order, jumping back at each LoopEnd; every loop node counts as per corner
        const LoopInfo info = AnalyseLoops(graph);
        const std::size_t outs = graph.outputs.size();
        if (!info.valid) {
            for (std::size_t k = 0; k < outs * std::size_t(cornerCount); ++k) { outputs[k] = {}; }
            return;
        }
        std::vector<std::uint32_t> order;
        for (const EmitStep& st : EmissionOrder(graph, std::vector<bool>(nodes.size(), true), info)) {
            if (st.kind == EmitStep::Node) { order.push_back(st.id); }
        }
        std::vector<std::uint32_t> counter(info.loops, 0), startAt(info.loops, 0);
        std::vector<std::array<float, 4>> carried(nodes.size());
        for (std::uint32_t i : order) {
            const Node& n = nodes[i];
            const auto dep = [&](std::uint32_t o) { return o != kNone && perCorner[o]; };
            perCorner[i] = n.op == Op::Corner || n.op == Op::Attribute || info.inner[i] != kNone || n.op == Op::LoopEnd || dep(n.a) || dep(n.b) ||
                           dep(n.c) || dep(n.d);
        }
        const auto run = [&](bool all) {
            for (std::size_t at = 0; at < order.size(); ++at) {
                const std::uint32_t i = order[at];
                const Node& n = nodes[i];
                if (!all && !perCorner[i]) { continue; }
                if (n.op == Op::LoopStart) {
                    v[i] = v[n.a], counter[info.number[i]] = 0, startAt[info.number[i]] = std::uint32_t(at);
                } else if (n.op == Op::LoopIndex) {
                    v[i].fill(float(counter[info.number[n.a]]));
                } else if (n.op == Op::LoopCarry) { // the state lives in carried[i] (LoopCarryNext writes it, not v[i])
                    v[i] = counter[info.number[n.a]] == 0 ? v[n.b] : carried[i];
                    if (counter[info.number[n.a]] == 0) { carried[i] = v[n.b]; }
                } else if (n.op == Op::LoopCarryNext) {
                    carried[n.a] = v[n.b];
                } else if (n.op == Op::LoopCarryResult) {
                    v[i] = carried[n.a];
                } else if (n.op == Op::LoopEnd) {
                    const std::uint32_t k = info.number[n.a];
                    if (++counter[k] < std::uint32_t(nodes[n.a].dx)) {
                        v[n.a] = v[n.b];
                        at = startAt[k]; // the body again (from the node after the LoopStart)
                    } else {
                        v[i] = v[n.b];
                    }
                } else {
                    eval(i);
                }
            }
        };
        run(true);
        for (std::size_t k = 0; k < outs; ++k) { outputs[k] = v[graph.outputs[k]]; }
        for (int c = 1; c < cornerCount; ++c) {
            if (corners) { cornerX = corners[c][0], cornerY = corners[c][1]; }
            if (attributes) { attr = attributes + std::size_t(c) * attributeStride; }
            run(false);
            for (std::size_t k = 0; k < outs; ++k) { outputs[std::size_t(c) * outs + k] = v[graph.outputs[k]]; }
        }
        return;
    }
    // First corner: every node, noting which ones depend on the corner (operands always come before their users).
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const Node& n = nodes[i];
        const auto dep = [&](std::uint32_t o) { return o < i && perCorner[o]; };
        perCorner[i] = n.op == Op::Corner || n.op == Op::Attribute || dep(n.a) || dep(n.b) || dep(n.c) || dep(n.d);
        eval(i);
    }
    const std::size_t outs = graph.outputs.size();
    for (std::size_t k = 0; k < outs; ++k) { outputs[k] = v[graph.outputs[k]]; }
    // Other corners: only the corner-dependent nodes (a quad's 6 corners share all the per-instance maths).
    for (int c = 1; c < cornerCount; ++c) {
        if (corners) { cornerX = corners[c][0], cornerY = corners[c][1]; }
        if (attributes) { attr = attributes + std::size_t(c) * attributeStride; }
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            if (perCorner[i]) { eval(i); }
        }
        for (std::size_t k = 0; k < outs; ++k) { outputs[std::size_t(c) * outs + k] = v[graph.outputs[k]]; }
    }
}

Expr KernelContext::SampleNearest(int input, Expr uv) {
    Node n;
    n.op = Op::SampleNearest;
    n.input = static_cast<std::uint8_t>(input);
    n.a = Materialise(&m_graph, uv);
    return {&m_graph, m_graph.Add(n)};
}

Expr KernelContext::Texel(int input, Expr xy) {
    Node n;
    n.op = Op::Sample;
    n.input = static_cast<std::uint8_t>(input);
    n.base = Materialise(&m_graph, xy);
    return {&m_graph, m_graph.Add(n)};
}

std::uint32_t KernelContext::BeginLoop(int count, Expr init) {
    Node n;
    n.op = Op::LoopStart;
    n.a = Materialise(&m_graph, init);
    n.b = m_graph.openLoops.empty() ? kNone : m_graph.openLoops.back();
    n.dx = std::int16_t(std::min(count, kMaxLoopCount + 1)); // > kMaxLoopCount: AnalyseLoops refuses it
    n.c = m_graph.memory; // memory ops before the loop come first
    const std::uint32_t s = m_graph.Add(n);
    m_graph.openLoops.push_back(s);
    m_loopMemory.push_back(m_graph.memory);
    m_graph.memory = s; // memory ops in the body follow the start of each iteration (and so run in the loop)
    return s;
}

std::uint32_t KernelContext::LoopIndexOf(std::uint32_t start) {
    Node n;
    n.op = Op::LoopIndex;
    n.a = start;
    return m_graph.Add(n);
}

Expr KernelContext::EndLoop(std::uint32_t start, Expr next) { return EndLoop(start, next, Expr(&m_graph, kNone)); }

Expr KernelContext::EndLoop(std::uint32_t start, Expr next, Expr keepGoing) {
    if (!m_graph.openLoops.empty()) { m_graph.openLoops.pop_back(); }
    const std::uint32_t before = m_loopMemory.empty() ? kNone : m_loopMemory.back();
    if (!m_loopMemory.empty()) { m_loopMemory.pop_back(); }
    Node n;
    n.op = Op::LoopEnd;
    n.a = start;
    n.b = Materialise(&m_graph, next);
    n.d = keepGoing.id == kNone ? kNone : Materialise(&m_graph, keepGoing); // LoopWhile's condition
    n.c = m_graph.memory == start ? kNone : m_graph.memory; // the body's last store / atomic: kept, and ordered before what follows
    const std::uint32_t end = m_graph.Add(n);
    m_graph.memory = n.c == kNone ? before : end;
    return {&m_graph, end};
}

Expr KernelContext::LoopCarryOf(std::uint32_t start, Expr init) {
    Node n;
    n.op = Op::LoopCarry;
    n.a = start;
    n.b = Materialise(&m_graph, init);
    return {&m_graph, m_graph.Add(n)};
}

std::vector<Expr> KernelContext::EndLoopCarries(std::uint32_t start, const std::vector<Expr>& acc, const std::vector<Expr>& next, Expr keepGoing) {
    std::vector<Expr> out(acc.size());
    for (std::size_t k = 1; k < acc.size(); ++k) { // (before the LoopEnd: it keeps them through the memory chain)
        Node n;
        n.op = Op::LoopCarryNext;
        n.a = acc[k].id;
        n.b = Materialise(&m_graph, k < next.size() ? next[k] : acc[k]);
        Memory(n, true);
    }
    out[0] = keepGoing.graph ? EndLoop(start, next.empty() ? acc[0] : next[0], keepGoing) : EndLoop(start, next.empty() ? acc[0] : next[0]);
    for (std::size_t k = 1; k < acc.size(); ++k) {
        Node n;
        n.op = Op::LoopCarryResult;
        n.a = acc[k].id, n.b = out[0].id;
        out[k] = {&m_graph, m_graph.Add(n)};
    }
    return out;
}

Expr KernelContext::Memory(Node n, bool effect) {
    n.c = m_graph.memory;
    const std::uint32_t id = m_graph.Add(n);
    if (effect) { m_graph.memory = id; }
    return {&m_graph, id};
}
void KernelContext::MatMulAcc(std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t k, bool halfInputs) {
    Node n;
    n.op = Op::MatMulAcc, n.input = std::uint8_t(kShared), n.dx = std::int16_t(std::min<std::uint32_t>(std::max<std::uint32_t>(k / 8 * 8, 8), 256));
    n.dy = halfInputs ? 1 : 0;
    n.value = {std::bit_cast<float>(a), std::bit_cast<float>(b), std::bit_cast<float>(c), 0.0f};
    Memory(n, true);
}
Expr KernelContext::SubgroupAdd(Expr v, bool integer, bool inclusiveScan) {
    Node node;
    node.op = Op::SubgroupAdd, node.a = Materialise(&m_graph, v), node.dx = integer ? 1 : 0, node.dy = inclusiveScan ? 1 : 0;
    return Memory(node, false); // (a node of its own: never folded or shared with a lane-local value)
}
Expr KernelContext::TensorMatMul(int a, int b, int c, std::uint32_t m, std::uint32_t n, std::uint32_t k, bool add, bool relaxed, bool halfInputs) {
    Node node;
    node.op = Op::TensorMatMul, node.dy = std::int16_t((add ? 1 : 0) | (relaxed ? 2 : 0) | (halfInputs ? 4 : 0));
    node.value = {std::bit_cast<float>(m), std::bit_cast<float>(n), std::bit_cast<float>(k), std::bit_cast<float>(std::uint32_t(a & 255) | std::uint32_t(b & 255) << 8 | std::uint32_t(c & 255) << 16)};
    return Memory(node, true);
}
Expr KernelContext::MatMulTile(Expr c, std::uint32_t a, std::uint32_t b, std::uint32_t k, bool halfInputs) {
    Node n;
    n.op = Op::MatMulTile, n.input = std::uint8_t(kShared);
    n.a = Materialise(&m_graph, c);
    n.dx = std::int16_t(std::min<std::uint32_t>(std::max<std::uint32_t>(k / 8 * 8, 8), 256)), n.dy = halfInputs ? 1 : 0;
    n.value = {std::bit_cast<float>(a), std::bit_cast<float>(b), 0.0f, 0.0f};
    return Memory(n, false); // (reads workgroup memory: after the stores before it)
}

Expr KernelContext::RayQueryHit(Expr handle, Expr origin, Expr direction, float tMin, float tMax, bool anyHit) {
    Node n;
    n.op = Op::RayQuery, n.dx = anyHit ? 1 : 0;
    n.a = Materialise(&m_graph, origin), n.b = Materialise(&m_graph, direction), n.c = Materialise(&m_graph, handle);
    n.value = {tMax, tMin, 0.0f, 0.0f};
    return {&m_graph, m_graph.Add(n)};
}
void KernelContext::Shared(std::uint32_t words) { m_graph.sharedWords = std::min<std::uint32_t>(words, 4096); }
Expr KernelContext::Load(int buffer, Expr wordIndex) {
    Node n;
    n.op = Op::BufLoad, n.input = std::uint8_t(buffer), n.dx = 4, n.a = Materialise(&m_graph, wordIndex);
    return Memory(n, false);
}
Expr KernelContext::LoadWord(int buffer, Expr wordIndex) {
    Node n;
    n.op = Op::BufLoad, n.input = std::uint8_t(buffer), n.dx = 1, n.a = Materialise(&m_graph, wordIndex);
    return Memory(n, false);
}
Expr KernelContext::Store(int buffer, Expr wordIndex, Expr value) {
    Node n;
    n.op = Op::BufStore, n.input = std::uint8_t(buffer), n.dx = 4, n.a = Materialise(&m_graph, wordIndex), n.b = Materialise(&m_graph, value);
    return Memory(n, true);
}
Expr KernelContext::StoreWord(int buffer, Expr wordIndex, Expr value) {
    Node n;
    n.op = Op::BufStore, n.input = std::uint8_t(buffer), n.dx = 1, n.a = Materialise(&m_graph, wordIndex), n.b = Materialise(&m_graph, value);
    return Memory(n, true);
}
Expr KernelContext::Atomic(AtomicOp op, int buffer, Expr wordIndex, Expr value, Expr comparand) {
    Node n;
    n.op = Op::BufAtomic, n.input = std::uint8_t(buffer), n.dy = std::int16_t(op), n.a = Materialise(&m_graph, wordIndex),
    n.b = Materialise(&m_graph, value), n.d = op == AtomicOp::CompareExchange ? Materialise(&m_graph, comparand) : kNone;
    return Memory(n, true);
}
void KernelContext::InterlockMark(bool begin) {
    Node n;
    n.op = Op::Interlock, n.dx = begin ? 1 : 0;
    Memory(n, true);
}
Expr KernelContext::Finish(Expr value) {
    if (m_graph.memory == kNone) { return value; }
    Node n;
    n.op = Op::Then, n.a = Materialise(&m_graph, value), n.c = m_graph.memory;
    return {&m_graph, m_graph.Add(n)};
}
Expr KernelContext::ThreadId() {
    const Expr p = Pixel();
    return Combine(ToInt(p.x()), ToInt(p.y()), 0.0f, 0.0f);
}
Expr KernelContext::ThreadIndex() {
    const Expr p = Pixel();
    return IAdd(ToInt(p.x()), IMul(ToInt(p.y()), ToInt(p.z())));
}

Expr KernelContext::Const(float x, float y, float z, float w) {
    Node n;
    n.op = Op::Const;
    n.value = {x, y, z, w};
    return {&m_graph, m_graph.Add(n)};
}

Expr KernelContext::Uniform(std::array<float, 4> value) {
    Node n;
    n.op = Op::Uniform;
    n.uniform = static_cast<std::uint32_t>(m_uniforms.size());
    n.value = value; // kept for readability in debug output; the executed value comes from the frame's table
    m_uniforms.push_back(value);
    return {&m_graph, m_graph.Add(n)};
}

} // namespace macro::gfx
