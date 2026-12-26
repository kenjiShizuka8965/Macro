#pragma once
// Kernel ops: per-pixel programs written in C++ as an expression graph (tinygrad-style UOps for images).
//
// A kernel is a function from pixel position + input images to one float4 per pixel. Every value is a float4;
// scalars are splatted. Building an expression records nodes; nothing is evaluated until the frame runs, so
// the frame compiler can see inside kernels: fuse them, remove dead maths, and lower them to any backend
// (the software backend interprets them, the GPU backends get Slang generated from them).
//
//   Expr Scanlines(KernelContext& k) {
//       Expr c = k.Sample(0);                                    // input 0 at this pixel
//       Expr line = 0.5f + 0.5f * Cos(k.Pixel().y() * k.Uniform({kTau / 3.0f}));
//       return c * Mix(line, Expr(1.0f), Luma(c) * 0.6f);
//   }
//
// Access patterns are inferred: Sample(i, dx, dy) with constant offsets is a neighbourhood read (fusable),
// SampleUV(i, uv) with a computed coordinate is a gather (never fused into).
#include <memory>
#include <array>
#include <span>
#include <cstdint>
#include <string>
#include <vector>

namespace macro::gfx {

enum class Op : std::uint8_t {
    Const,      ///< value
    Uniform,    ///< per-frame value (changes do not trigger recompilation)
    Pixel,      ///< (x + 0.5, y + 0.5, width, height) of the pixel being computed (or of `base`)
    Sample,     ///< input image at integer pixel (current pixel or `base`) + (dx, dy), clamped to the edge
    SampleUV,   ///< input image at normalised uv = a.xy, bilinear, clamped
    ClampCoord, ///< integer coordinate a.xy + (dx, dy) clamped to the kernel's output size (produced by fusion)
    Add, Sub, Mul, Div, Min, Max, Pow,
    Neg, Abs, Floor, Fract, Sqrt, Exp, Log, Sin, Cos,
    Less,       ///< 1 where a < b, else 0 (per component)
    Select,     ///< where a > 0 then b else c (per component)
    Mix,        ///< a + (b - a) * c
    Dot3, Dot4, ///< splatted dot product
    Swizzle,    ///< components of a chosen by swz
    Combine,    ///< (a.x, b.x, c.x, d.x)
    Atan2,      ///< atan2(a, b) per component: the angle of (x = b, y = a), in (-pi, pi]
    Fwidth,     ///< |d a/dx| + |d a/dy| across neighbouring pixels (raster programs; 0 in kernels): anti-aliasing widths
    Varying,    ///< raster programs: vertex value `input`, interpolated across the triangle
    SampleNearest, ///< input image at normalised uv = a.xy, nearest texel, clamped
    Instance,   ///< vertex programs: float `input` of this quad's instance record (splatted); mesh passes: of the draw's record
    Corner,     ///< vertex programs: (x, y, 0, 0) of this corner, x and y each -1 or +1
    Attribute,  ///< mesh vertex programs: float `input` of this vertex's record in the mesh buffer (splatted)
    Clip,       ///< raster programs: the pixel is discarded (no colour, no depth) where a.x < 0; the value is b
    // Integer ops: each component is read as the 32 bits of its float (a uint32), the result's bits are stored the
    // same way (GLSL floatBitsToUint / uintBitsToFloat). Exact on every backend; see Bits / ToInt / ToFloat.
    IAdd, ISub, IMul, ///< wrapping (mod 2^32)
    IAnd, IOr, IXor,
    IShl, IShr, ///< shift left / logical shift right by (b & 31)
    IDiv, IMod, ///< unsigned divide / remainder; by 0: 0 (defined on every backend). Constant powers of two become shifts / masks
    ToInt,      ///< float value -> int32 bits, rounded towards zero (|a| < 2^31; others are backend-defined)
    ToFloat,    ///< int32 bits -> float value
    PackHalf2,  ///< x = the bits of (half(a.x) | half(a.y) << 16), yzw 0 (round to nearest even)
    UnpackHalf2, ///< (float(low half of a.x bits), float(high half), 0, 0)
    MatMulAcc,  ///< workgroup op: C[16x16] += A[16xK] B[Kx16] in workgroup memory; value bits = (A, B, C word offsets), dx = K, dy = 1: A and B may be rounded to fp16 (matrix units)
    // Loops (KernelContext::Loop): acc = init; repeat `dx` times: acc = body; result = acc.
    LoopStart,  ///< a = init, b = the enclosing loop's LoopStart (kNone at the top), dx = count; value = acc in the body. Never shared.
    LoopIndex,  ///< a = LoopStart: the iteration (0, 1, 2 ...) as a float, splatted
    LoopEnd,    ///< a = LoopStart, b = the body's new acc, c = the body's last memory op (or kNone), d = keep going
                ///< (LoopWhile: after acc = b, the loop stops where d.x <= 0; kNone = run all dx): the final acc
    // Storage buffers (KernelContext::Load / Store / Atomic): `input` = the buffer (the step's storage list), a = word
    // index (x, as int bits), c = the previous memory op (orders loads and stores; kNone = none yet).
    BufLoad,    ///< dx = 1: word a.x splatted; dx = 4: words a.x .. a.x + 3. Out of range: 0
    BufStore,   ///< b = value (dx = 1: b.x; dx = 4: b.xyzw); out of range: dropped. The value of the node is 0.
    BufAtomic,  ///< dy = AtomicOp, b.x = operand, d.x = comparand (CompareExchange): the old word, splatted
    Then,       ///< a's value, after memory op c (keeps a kernel's stores when it returns an image value)
    InstanceId, ///< mesh vertex programs: this instance of the draw (0 .. MeshDraw::instances - 1), splatted
    /// Hardware ray query (KernelContext::RayQueryHit; only emitted where GpuCapabilities::rayQuery): c.xy = the
    /// acceleration structure's 64-bit address as bits, a.xyz = origin, b.xyz = direction, value.x = tMax, value.y =
    /// tMin, dx = 1: any hit (stop at the first). Value: (t or tMax, primitive index or -1, barycentric u, v).
    RayQuery,
    /// a * b + c per component. Not made by KernelContext: the software backend fuses a Mul into its single Add user
    /// (half the register traffic of the two instructions); other backends' compilers fuse on their own.
    Fma,
    // More values carried by a loop (KernelContext::Loop with several accs; the first is the LoopStart's own acc).
    LoopCarry,       ///< a = LoopStart, b = init: value = the carried value in this iteration (b in the first). Never shared.
    LoopCarryNext,   ///< a = LoopCarry, b = its next value; c = the previous memory op (a memory op, so the loop keeps it). Value 0
    LoopCarryResult, ///< a = LoopCarry, b = the loop's LoopEnd: the carried value after the loop
    /// Workgroup op with a value (KernelContext::MatMulTile): a 16x16 tile of C spread over the group's 64 threads,
    /// thread l holding C[l / 4][4 (l % 4) .. + 3] in a; value bits = (A, B word offsets in workgroup memory: A 16 x K
    /// row-major, B K x 16), dx = K, dy = 1: A and B may be rounded to fp16; c = the previous memory op. Value: C + A B,
    /// same layout. Carried by a loop, matrix units keep the tile in their registers (no round trip per K chunk).
    MatMulTile,
    /// Whole-dispatch matrix multiply on Metal 4 tensor ops (KernelContext::TensorMatMul; backends with
    /// GpuCapabilities::tensorOps only): value bits = (m, n, k, buffers a | b << 8 | c << 16), dy bit 0: C += A B
    /// (else C = A B), bit 1: relaxed precision (the fp16 input contract), bit 2: A and B hold packed fp16 (2 per word).
    /// c = the previous memory op.
    TensorMatMul,
    /// Subgroup arithmetic (KernelContext::SubgroupAdd): a = the value; dx = 1: integer (bits) else float;
    /// dy = 1: inclusive prefix sum over the subgroup's lanes, else the sum over all of them (every lane gets it).
    SubgroupAdd,
    /// Fragment programs: the start (dx = 1) / end (dx = 0) of the critical section in which memory ops of fragments
    /// covering the same pixel run one at a time, in primitive order (KernelContext::Interlock). c = the previous
    /// memory op. Only where GpuCapabilities::fragmentInterlock; elsewhere backends emit nothing for it.
    Interlock,
    Count
};

constexpr std::uint32_t kNone = 0xffffffffu;
enum class AtomicOp : std::uint8_t { Add, Min, Max, And, Or, Xor, Exchange, CompareExchange }; ///< Min / Max: unsigned

struct Node {
    Op op = Op::Const;
    std::uint8_t input = 0;            ///< Sample / SampleUV: which input image
    std::array<std::uint8_t, 4> swz{0, 1, 2, 3};
    std::int16_t dx = 0, dy = 0;       ///< Sample / ClampCoord offsets
    std::uint32_t a = kNone, b = kNone, c = kNone, d = kNone;
    std::uint32_t base = kNone;        ///< Sample / Pixel: coordinate node instead of the current pixel
    std::array<float, 4> value{};      ///< Const value
    std::uint32_t uniform = kNone;     ///< Uniform: index into the frame's uniform table
};

const char* OpName(Op op);
bool IsUnary(Op op);
bool IsBinary(Op op);
bool IsIntOp(Op op); ///< IAdd .. ToFloat
/// The reference for one component of an integer op (folding, the CPU vertex evaluator, the software backend's
/// scalar fallback): bits in, bits out, carried in floats. `b` is ignored by ToInt / ToFloat.
float IntOp(Op op, float a, float b);

/// The nodes of one kernel, in creation order (every node only refers to earlier nodes). Identical nodes are
/// shared (hash-consing), so sampling the same tap twice costs one node.
class KernelGraph {
public:
    std::uint32_t Add(const Node& n);
    const std::vector<Node>& Nodes() const noexcept { return m_nodes.get(); }
    /// Marks a BufLoad / BufStore / BufAtomic as proven in range (`base` = 0; emitters then skip its bounds check),
    /// or not (`base` = kNone). Part of Hash(), so programs are compiled per proof. (The frame compiler's range analysis.)
    void SetInRange(std::uint32_t node, bool inRange);
    /// Which kinds of ops the graph has (bits: 1 loops, 2 storage buffer ops, 4 stores / atomics), cached like Hash().
    std::uint32_t OpKinds() const;
    std::uint32_t root = kNone;
    std::uint8_t inputCount = 0;
    std::vector<std::uint32_t> openLoops; ///< recording only: LoopStarts of the loops whose bodies are being recorded
    /// Workgroup memory words (KernelContext::Shared; 0 = none). Kernels with it run in groups of 64 threads along x.
    std::uint32_t sharedWords = 0;
    std::uint32_t memory = kNone;         ///< recording only: the last memory op (BufStore / BufAtomic / a LoopStart or LoopEnd carrying them)
    /// Vertex programs: the results, [position (.xy in target pixels), varying 0, varying 1, ...]; `root` unused.
    std::vector<std::uint32_t> outputs;
    /// Vertex programs: varyings from this index on are flat (one value per triangle, no interpolation): per-draw
    /// constants (material factors) every vertex of a draw gives the same value. ~0 = all interpolated.
    std::uint32_t flatFrom = ~0u;
    /// Bit b: storage buffer b's plain stores are disjoint by construction (KernelContext::DisjointWrites).
    std::uint64_t disjointBuffers = 0;
    /// Structural hash: ops, wiring, constants and offsets; not uniform *values*.
    std::uint64_t Hash() const;
    /// Number of arithmetic/sample nodes (a rough cost used by the fusion rules).
    std::uint32_t Cost() const;

private:
    /// The nodes, copy-on-write: copying a graph shares them (prebuilt materials are copied into every frame and
    /// never changed); the first Add to a copy makes its own.
    struct CowNodes {
        std::shared_ptr<std::vector<Node>> p;
        const std::vector<Node>& get() const noexcept {
            static const std::vector<Node> none;
            return p ? *p : none;
        }
        std::vector<Node>& mut() {
            if (!p) {
                p = std::make_shared<std::vector<Node>>();
            } else if (p.use_count() > 1) {
                p = std::make_shared<std::vector<Node>>(*p);
            }
            return *p;
        }
        std::size_t size() const noexcept { return get().size(); }
        bool empty() const noexcept { return get().empty(); }
        const Node& operator[](std::size_t i) const noexcept { return get()[i]; }
        auto begin() const noexcept { return get().begin(); }
        auto end() const noexcept { return get().end(); }
        void push_back(const Node& n) { mut().push_back(n); }
    } m_nodes;
    mutable std::uint32_t m_opKinds = 0;
    mutable std::size_t m_opKindsFor = ~std::size_t(0);
    /// The hash-consing table. Copies of a graph start without it (Add rebuilds it when needed): graphs are copied
    /// into every frame (prebuilt materials) and the copies are never added to - copying the table was a third of
    /// the 3D frame's CPU time.
    struct LazyIndex {
        std::vector<std::pair<std::uint64_t, std::uint32_t>> v; ///< open-addressed (key hash -> node)
        LazyIndex() = default;
        LazyIndex(const LazyIndex&) {}
        LazyIndex& operator=(const LazyIndex&) { v.clear(); return *this; }
        LazyIndex(LazyIndex&&) noexcept = default;
        LazyIndex& operator=(LazyIndex&&) noexcept = default;
    } m_index;
    void RebuildIndex();
    mutable std::uint64_t m_nodesHash = 0;  ///< Hash(): the nodes' part, valid while m_nodesHashed == m_nodes.size()
    mutable std::size_t m_nodesHashed = ~std::size_t(0);
    std::uint32_t Find(const Node& n, std::uint64_t h) const;
    /// Algebraic simplification at construction (see Kernel.cpp): an existing node the new one equals, or kNone.
    std::uint32_t Simplify(Node& n);
};

class KernelContext;

/// A float4-valued expression in a kernel.
class Expr {
public:
    Expr() = default;
    Expr(float v);  // NOLINT: scalars convert implicitly (splatted)
    Expr(KernelGraph* g, std::uint32_t id) : graph(g), id(id) {}
    Expr x() const { return Swz(0, 0, 0, 0); }
    Expr y() const { return Swz(1, 1, 1, 1); }
    Expr z() const { return Swz(2, 2, 2, 2); }
    Expr w() const { return Swz(3, 3, 3, 3); }
    Expr Swz(int i, int j, int k, int l) const;
    KernelGraph* graph = nullptr;
    std::uint32_t id = kNone;
    float constant = 0.0f; ///< for a graph-less scalar literal (resolved when combined with a real expression)
    /// A graph-less literal with different components (Combine of literals: Combine(1.0f, 0.0f, 0.0f, 0.0f)); maths
    /// on literals folds per component. `constant` is lanes[0] then.
    bool vec = false;
    std::array<float, 4> lanes{};
    /// The literal's four components (scalars splatted).
    std::array<float, 4> Literal() const { return vec ? lanes : std::array<float, 4>{constant, constant, constant, constant}; }
};

Expr operator+(Expr a, Expr b);
Expr operator-(Expr a, Expr b);
Expr operator*(Expr a, Expr b);
Expr operator/(Expr a, Expr b);
Expr operator-(Expr a);
Expr Min(Expr a, Expr b);
Expr Max(Expr a, Expr b);
Expr Pow(Expr a, Expr b);
Expr Clamp(Expr v, Expr lo, Expr hi);
Expr Saturate(Expr v);
Expr Abs(Expr a);
Expr Floor(Expr a);
Expr Fract(Expr a);
Expr Sqrt(Expr a);
Expr Exp(Expr a);
Expr Log(Expr a);
Expr Sin(Expr a);
Expr Cos(Expr a);
Expr Less(Expr a, Expr b);
Expr Select(Expr cond, Expr whenPositive, Expr otherwise);
Expr Mix(Expr a, Expr b, Expr t);
Expr Dot3(Expr a, Expr b);
Expr Dot4(Expr a, Expr b);
Expr Combine(Expr x, Expr y, Expr z, Expr w);
Expr Luma(Expr rgb); ///< Rec. 709 luminance, splatted
Expr Atan2(Expr y, Expr x);
/// Integer maths on the bits of float4 values (hashing, bit packing, grid lookups). A value made by these ops is a
/// bit pattern, not a number: use it only with other integer ops, Swizzle / Combine / Select (which move bits as
/// they are) or ToFloat, and write it to RGBA32F images only (other formats convert). Example: a hash in [0, 1):
///   Expr h = IMul(IXor(ToInt(p.x()), IShr(ToInt(p.y()), Bits(16))), Bits(0x9e3779b9u));
///   Expr u = ToFloat(IShr(h, Bits(8))) * (1.0f / 16777216.0f);
Expr Bits(std::uint32_t v); ///< an integer constant (splatted)
Expr IAdd(Expr a, Expr b);
Expr ISub(Expr a, Expr b);
Expr IMul(Expr a, Expr b);
Expr IAnd(Expr a, Expr b);
Expr IOr(Expr a, Expr b);
Expr IXor(Expr a, Expr b);
Expr IShl(Expr a, Expr bits); ///< by bits & 31
Expr IShr(Expr a, Expr bits); ///< logical, by bits & 31
/// Half floats, two to a word (fp16 storage: half the memory traffic of float weights / activations). Graph values only.
Expr PackHalf2(Expr ab);   ///< x = half(ab.x) | half(ab.y) << 16, as bits
Expr UnpackHalf2(Expr word); ///< (low half, high half, 0, 0) of word.x
Expr IDiv(Expr a, Expr b);     ///< unsigned a / b (b = 0: 0); b a constant power of two: a shift
Expr IMod(Expr a, Expr b);     ///< unsigned a % b (b = 0: 0); b a constant power of two: a mask
Expr ToInt(Expr a);   ///< float -> int32 bits, towards zero
Expr ToFloat(Expr a); ///< int32 bits -> float
/// How much `a` changes from one pixel to the next (|ddx| + |ddy|), for edges that stay one pixel soft at any
/// zoom: Saturate(0.5 - d / Fwidth(d)) is the coverage of a distance d. Only meaningful in raster programs.
Expr Fwidth(Expr a);
/// Alpha-tested materials (foliage, fences, hair cards): `value`, but the pixel is dropped - neither colour nor depth
/// written - where test.x < 0 (HLSL's clip). Kernels ignore it. The discard happens after the whole program ran, so
/// derivatives (Fwidth, texture filtering) stay valid. Example: ClipIfNegative(colour.w() - cutoff, colour).
Expr ClipIfNegative(Expr test, Expr value);

/// Loops, for backends. A node runs inside loop L when it depends on L's LoopStart (the start's own `b` is its
/// enclosing loop); everything else made while a body was recorded is loop invariant and runs before the loop.
struct LoopInfo {
    std::vector<std::uint32_t> inner; ///< per node: the LoopStart of the innermost loop it runs in, kNone = none
    std::vector<std::uint32_t> end;   ///< per LoopStart node: its LoopEnd (kNone otherwise)
    std::vector<std::uint32_t> number; ///< per LoopStart node: 0, 1, 2 ... in creation order (kNone otherwise)
    std::uint32_t loops = 0;
    /// False: a value made in a loop body is used after the loop, a Clip runs inside a loop, the count is outside
    /// 1..kMaxLoopCount, or there are more than kMaxLoops loops / deeper nesting than kMaxLoopDepth.
    bool valid = true;
};
constexpr int kMaxLoopCount = 4096, kMaxLoops = 64, kMaxLoopDepth = 8;
LoopInfo AnalyseLoops(const KernelGraph& graph);
/// True when LoopStart `start` (or a loop inside it) writes workgroup memory (KernelContext::kShared): only such loops
/// need a barrier every iteration (a loop that only reads shared memory needs none).
bool LoopWritesShared(const KernelGraph& graph, const LoopInfo& loops, std::uint32_t start);
/// Live nodes in an order every backend can emit: dependencies first; each loop's nodes between Open and Close
/// steps, placed where its LoopEnd is (so loop-invariant values made in the body come before the loop).
struct EmitStep {
    enum Kind : std::uint8_t { Node, Open, Close } kind = Node;
    std::uint32_t id = 0; ///< the node, or the LoopStart for Open / Close
};
/// MatMulTile chains for backends with matrix units: `matrix[i]` = node i (a MatMulTile, or a LoopCarry whose next value
/// is a MatMulTile of the same chain and which only MatMulTiles read) can be held as a matrix owned by one subgroup,
/// `owner[i]` (tile chains numbered 0, 1, 2 ...; the subgroup is owner % subgroups). `eligibleK`: K must be a multiple;
/// `halfOnly`: only tiles that allow fp16 inputs.
struct TileCarries {
    std::vector<bool> matrix;
    std::vector<std::uint32_t> owner;
};
TileCarries AnalyseTileCarries(const KernelGraph& graph, std::uint32_t eligibleK, bool halfOnly);
std::vector<EmitStep> EmissionOrder(const KernelGraph& graph, const std::vector<bool>& live, const LoopInfo& loops);

/// Handed to a kernel function while it is recorded.
class KernelContext {
public:
    explicit KernelContext(KernelGraph& g, std::vector<std::array<float, 4>>& uniforms) : m_graph(g), m_uniforms(uniforms) {}
    Expr Sample(int input, int dx = 0, int dy = 0);
    Expr SampleUV(int input, Expr uv);
    Expr Pixel();
    /// Raster programs: vertex value i (each vertex carries `varyings` float4s after x, y), interpolated.
    Expr Varying(int i);
    /// Vertex programs (Raster with instances): float i of the quad's instance record, and the corner being placed,
    /// (x, y) each -1 or +1 (two triangles: (-1,-1) (1,-1) (1,1) / (-1,-1) (1,1) (-1,1)).
    Expr Instance(int i);
    Expr Corner();
    /// Mesh passes (FrameBuilder::RasterMeshes): float i of the current vertex's record in the mesh buffer. The draw's
    /// own values (model matrix, material) are Instance(i); the program returns a clip-space position (depth 0..1).
    Expr Attribute(int i);
    /// Mesh vertex programs: which instance of the draw this vertex belongs to (MeshDraw::instances; 0 .. n - 1, as
    /// a float). With storage buffers (MeshPass::buffers) each instance finds its own data: crowds, particles.
    Expr InstanceIndex();
    /// Input image at normalised uv, nearest texel (pixel art); SampleUV is the bilinear one.
    Expr SampleNearest(int input, Expr uv);
    /// Input image at integer texel (xy.x, xy.y), clamped - data textures (constants, lookup tables).
    Expr Texel(int input, Expr xy);
    Expr Const(float x, float y, float z, float w);
    Expr Uniform(std::array<float, 4> value);
    Expr Uniform(float v) { return Uniform({v, v, v, v}); }
    /// A loop with one float4 carried across iterations: acc = init; for i = 0 .. count - 1: acc = body(i, acc);
    /// returns acc. `index` is i as a float. GPUs run a real loop (count 1..4096, fixed when the kernel is built);
    /// count <= 0 returns `init`. Values made inside `body` that depend on `index` or `acc` belong to the loop: use
    /// them only there (the frame is skipped otherwise); the rest is computed once, before the loop. Example, a
    /// 31-tap horizontal blur:
    ///   k.Loop(31, 0.0f, [&](Expr i, Expr acc) { return acc + k.Texel(0, k.Pixel() + Combine(i - 15.0f, 0, 0, 0)) * (1.0f / 31); })
    template <typename F>
    Expr Loop(int count, Expr init, F&& body) {
        if (count <= 0) { return init; }
        const std::uint32_t start = BeginLoop(count, init);
        const Expr next = body(Expr(&m_graph, LoopIndexOf(start)), Expr(&m_graph, start));
        return EndLoop(start, next);
    }
    /// The same with an early exit (a while loop; GPUs really stop): `body` returns {next acc, keep going}; after
    /// acc = next, the loop ends where keepGoing.x <= 0, or after maxCount iterations. Stores and atomics in the body
    /// happen only in iterations that run. Example, walk a linked list in a storage buffer:
    ///   k.LoopWhile(256, start, [&](Expr i, Expr node) { Expr next = k.LoadWord(0, node); return std::pair{next, next}; })
    /// A loop carrying several float4s (register blocks: a 4x4 matmul tile is four accs, kept in registers across
    /// iterations rather than in memory): `body(i, accs)` returns the next accs, same count. Returns the final accs.
    ///   auto [lo, hi] = ... k.Loop(64, {Expr(0.0f), Expr(0.0f)}, [&](Expr i, const std::vector<Expr>& acc) {
    ///       return std::vector<Expr>{acc[0] + a(i) * b(i), acc[1] + a(i) * c(i)}; });
    template <typename F>
    std::vector<Expr> Loop(int count, const std::vector<Expr>& init, F&& body) {
        if (count <= 0 || init.empty()) { return init; }
        // (every acc is a LoopCarry - the LoopStart's own acc stays 0 - so each can be held as a matrix tile)
        const std::uint32_t start = BeginLoop(count, Expr(0.0f));
        std::vector<Expr> acc{Expr(&m_graph, start)};
        for (const Expr& e : init) { acc.push_back(LoopCarryOf(start, e)); }
        const std::vector<Expr> carries(acc.begin() + 1, acc.end());
        std::vector<Expr> next = body(Expr(&m_graph, LoopIndexOf(start)), carries);
        next.insert(next.begin(), acc[0]);
        std::vector<Expr> out = EndLoopCarries(start, acc, next);
        out.erase(out.begin());
        return out;
    }
    /// LoopWhile carrying several float4s: `body(i, accs)` returns {next accs (same count), keep going}.
    template <typename F>
    std::vector<Expr> LoopWhile(int maxCount, const std::vector<Expr>& init, F&& body) {
        if (maxCount <= 0 || init.empty()) { return init; }
        const std::uint32_t start = BeginLoop(maxCount, Expr(0.0f));
        std::vector<Expr> acc{Expr(&m_graph, start)};
        for (const Expr& e : init) { acc.push_back(LoopCarryOf(start, e)); }
        const std::vector<Expr> carries(acc.begin() + 1, acc.end());
        auto [next, keepGoing] = body(Expr(&m_graph, LoopIndexOf(start)), carries);
        next.insert(next.begin(), acc[0]);
        std::vector<Expr> out = EndLoopCarries(start, acc, next, keepGoing);
        out.erase(out.begin());
        return out;
    }
    template <typename F>
    Expr LoopWhile(int maxCount, Expr init, F&& body) {
        if (maxCount <= 0) { return init; }
        const std::uint32_t start = BeginLoop(maxCount, init);
        const auto [next, keepGoing] = body(Expr(&m_graph, LoopIndexOf(start)), Expr(&m_graph, start));
        return EndLoop(start, next, keepGoing);
    }
    /// Storage buffers (FrameBuilder::Compute / Kernel with buffers): `buffer` indexes the step's buffer list;
    /// indices are words (int bits: ToInt(x) or Bits(n)). Loads see earlier stores of the same invocation; between
    /// invocations there is no order (atomics excepted). Out-of-range loads give 0, stores are dropped.
    /// Workgroup memory: `words` (at most 4096 = 16 KB, WebGPU's default limit) shared by the 64 threads of a group -
    /// threads x = 64g .. 64g + 63 of one row (local index = IAnd(x, 63), group = IShr(x, 6)); threadsX must be a
    /// multiple of 64. Load / Store / LoadWord / StoreWord / Atomic with buffer kShared use it. Barriers are inserted by
    /// the backends wherever a shared read follows a write (or a write a read) and at each fixed Loop's iteration -
    /// so do not touch shared memory inside LoopWhile (its threads leave at different times). Out of range: 0 / dropped.
    static constexpr int kShared = 255;
    void Shared(std::uint32_t words);
    /// Promise for the memory checker (lib/gfx/src/MemoryCheck.cpp): no two threads of this step write the same word
    /// of storage buffer `buffer`, and none reads a word another writes - true by construction in a way the checker
    /// cannot see (a graph colouring, a list of distinct indices). It then lists the buffer as declared instead of
    /// flagging it. Say why next to the call.
    void DisjointWrites(int buffer) { if (buffer >= 0 && buffer < 64) { m_graph.disjointBuffers |= std::uint64_t(1) << buffer; } }
    /// The whole group (all 64 threads, uniform control flow - not in LoopWhile) multiplies matrices in workgroup
    /// memory: C[16x16] += A[16xK] * B[Kx16], row-major floats at word offsets a, b, c (K a multiple of 8, <= 256).
    /// Native matrix units where the backend has them (Metal: simdgroup matrices), else each thread computes 4 of C.
    /// Barriers around it are inserted like other shared accesses.
    void MatMulAcc(std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t k, bool halfInputs = false);
    /// Hardware ray tracing: traces one ray against the acceleration structure whose address is in `handle`.xy (the
    /// words lib/RayTracing.cpp's RtUpload gets from FrameBuilder::AccelerationStructure). Opaque triangles, both
    /// faces. Returns (t, primitive index in build order or -1, u, v); t = tMax on a miss. Only where the backend
    /// supports ray queries (HardwareRayQuery()): RtTrace falls back to a BVH walk elsewhere.
    Expr RayQueryHit(Expr handle, Expr origin, Expr direction, float tMin, float tMax, bool anyHit);
    /// C + A B for a 16x16 tile of C held by the group's 64 threads (thread l: C[l / 4][4 (l % 4) .. + 3]); A (16 x k,
    /// row-major) and B (k x 16) are in workgroup memory at word offsets a and b; k a multiple of 8 (16 for matrix
    /// units). Carry the tile through a Loop (KernelContext::Loop with several accs) and GPUs with matrix units keep it
    /// in their registers across iterations: see lib::MatMul for a 64x64 tile per group (16 of these).
    Expr MatMulTile(Expr c, std::uint32_t a, std::uint32_t b, std::uint32_t k, bool halfInputs);
    /// The whole compute step is one matrix multiply on Metal 4 tensor ops (mpp::tensor_ops::matmul2d, the M5's neural
    /// accelerators): C (m x n) = / += A (m x k) B (k x n), row-major fp32 in storage buffers a, b, c. Only on backends
    /// with GpuCapabilities::tensorOps; the step must be threadsX = n / 32 * 64, threadsY = m / 64 with Shared(1)
    /// (groups of 64 threads = 2 simdgroups, a 64 x 32 tile of C each). lib::MatMul picks it.
    Expr TensorMatMul(int a, int b, int c, std::uint32_t m, std::uint32_t n, std::uint32_t k, bool add, bool relaxed, bool halfInputs = false);
    /// Sum over the subgroup's lanes (component-wise; every lane gets the total), or with `inclusiveScan` each lane the
    /// sum of the lanes up to and including itself. `integer`: the components are 32-bit integer bits (counts,
    /// offsets). Compute steps only, uniform control flow (not inside LoopWhile); only where
    /// GpuCapabilities::subgroupSize > 0 (the subgroup is that many lanes of consecutive ThreadIndex values).
    Expr SubgroupAdd(Expr v, bool integer = false, bool inclusiveScan = false);
    /// Fragment programs, where GpuCapabilities::fragmentInterlock: the memory ops `body` makes run for one fragment of
    /// a pixel at a time, in the order the primitives were drawn (Vulkan fragment shader interlock, Metal raster order
    /// groups; the software rasteriser is ordered already). Per-pixel read-modify-write without atomics: e.g. keep the
    /// K nearest transparent layers. Keep it short: fragments of one pixel wait for each other here.
    template <class F> void Interlock(F&& body) { InterlockMark(true); body(); InterlockMark(false); }
    void InterlockMark(bool begin);
    /// Set by FrameBuilder: whether this frame's backend runs ray queries (RtTrace picks its lowering from it).
    bool HardwareRayQuery() const noexcept { return m_rayQuery; }
    void SetHardwareRayQuery(bool on) noexcept { m_rayQuery = on; }
    Expr Load(int buffer, Expr wordIndex);     ///< 4 words (x = word i, y = i + 1 ...) as float bits
    Expr LoadWord(int buffer, Expr wordIndex); ///< one word, splatted
    Expr Store(int buffer, Expr wordIndex, Expr value);     ///< 4 words; returns a value to ignore
    Expr StoreWord(int buffer, Expr wordIndex, Expr value); ///< value.x
    /// Atomic read-modify-write of one word (value.x; comparand.x for CompareExchange: store only if the word equals
    /// it). Returns the word before, splatted. Min / Max compare unsigned.
    Expr Atomic(AtomicOp op, int buffer, Expr wordIndex, Expr value, Expr comparand = Expr(0.0f));
    /// Compute steps: this invocation's (x, y) as ints (bits), and x + y * width.
    Expr ThreadId();
    Expr ThreadIndex();
    /// `value`, kept after this kernel's stores (FrameBuilder calls it on the result; no-op without stores).
    Expr Finish(Expr value);
    KernelGraph& Graph() noexcept { return m_graph; }

private:
    Expr Memory(Node n, bool effect);
    std::uint32_t BeginLoop(int count, Expr init);
    std::uint32_t LoopIndexOf(std::uint32_t start);
    std::vector<std::uint32_t> m_loopMemory; ///< per open loop: the memory op before it
    Expr EndLoop(std::uint32_t start, Expr next);
    Expr EndLoop(std::uint32_t start, Expr next, Expr keepGoing);
    Expr LoopCarryOf(std::uint32_t start, Expr init);
    std::vector<Expr> EndLoopCarries(std::uint32_t start, const std::vector<Expr>& acc, const std::vector<Expr>& next, Expr keepGoing = Expr());
public:

private:
    bool m_rayQuery = false;
    KernelGraph& m_graph;
    std::vector<std::array<float, 4>>& m_uniforms;
};

/// Runs a vertex program on the CPU for one corner: outputs[k] = graph.outputs[k]. The software backend expands
/// instanced rasters with it, and tests use it as the reference for the GPU vertex stages. Ops that need pixels,
/// textures or uniforms give 0 (vertex programs read only the instance record and the corner).
void EvaluateVertex(const KernelGraph& graph, const float* instance, float cornerX, float cornerY, std::array<float, 4>* outputs);
/// Reused buffers for EvaluateVertices (no allocation per vertex once warm).
struct VertexScratch {
    std::vector<std::array<float, 4>> values;
    std::vector<std::uint8_t> perCorner;
    float instanceId = 0.0f;                          ///< InstanceIndex() for this call
    std::vector<std::span<const std::uint32_t>> buffers; ///< Load / LoadWord: the pass's storage buffers (read only)
};
/// EvaluateVertex for `cornerCount` corners of one instance; outputs[c * graph.outputs.size() + k]. Nodes that do not depend on
/// the corner run once.
/// Mesh passes: `attributes` (cornerCount records of `attributeStride` floats) feed Attribute(i); `corners` may then be
/// null. Nodes that depend on neither the corner nor the attributes run once.
void EvaluateVertices(const KernelGraph& graph, const float* instance, const float (*corners)[2], int cornerCount,
                      std::array<float, 4>* outputs, VertexScratch& scratch, const float* attributes = nullptr,
                      std::size_t attributeStride = 0);

} // namespace macro::gfx
