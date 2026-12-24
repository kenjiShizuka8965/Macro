#include <algorithm>
#include <bit>
#include "Plan.hpp"

namespace macro::gfx {

namespace {
std::uint64_t Mix(std::uint64_t h, std::uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h * 0x100000001b3ull;
}
std::uint64_t HashText(std::uint64_t h, std::string_view s) {
    for (char c : s) { h = Mix(h, static_cast<unsigned char>(c)); }
    return h;
}
std::uint64_t HashDesc(std::uint64_t h, const ImageDesc& d) {
    return Mix(h, (std::uint64_t(d.width) << 32) | (std::uint64_t(d.height) << 8) | static_cast<std::uint64_t>(d.format));
}
} // namespace

std::uint32_t FrameBuilder::Push(FrameNode node) {
    m_nodes.push_back(std::move(node));
    return static_cast<std::uint32_t>(m_nodes.size() - 1);
}

void FrameBuilder::Reset() {
    m_nodes.clear();
    m_uniforms.clear();
}

Image FrameBuilder::Upload(std::string_view name, ImageDesc desc, std::span<const float> rgba) {
    FrameNode n;
    n.kind = NodeKind::Upload;
    n.name = name;
    n.desc = desc;
    // Past the image limit (16384) the frame is refused at EndFrame: don't allocate width x height x 4 floats here
    // first (a huge descriptor threw std::bad_alloc at the call site instead of skipping the frame).
    if (desc.width <= kMaxImageSide && desc.height <= kMaxImageSide) {
        n.pixels.assign(rgba.begin(), rgba.end());
        n.pixels.resize(std::size_t(desc.width) * desc.height * 4, 0.0f);
    }
    return {Push(std::move(n)), desc};
}

Image FrameBuilder::Texture(std::string_view name, ImageDesc desc, std::span<const float> rgba, std::uint64_t version, TextureMode mode) {
    FrameNode n;
    n.kind = NodeKind::Texture;
    n.name = "texture:" + std::string(name);
    n.history = name;
    n.desc = desc;
    n.texture = rgba;
    n.version = version;
    n.textureMode = mode;
    return {Push(std::move(n)), desc};
}

Image FrameBuilder::Texture(std::string_view name, ImageDesc desc, std::span<const std::uint32_t> packed, std::uint64_t version, TextureMode mode) {
    FrameNode n;
    n.kind = NodeKind::Texture;
    n.name = "texture:" + std::string(name);
    n.history = name;
    n.desc = desc;
    n.texturePacked = packed;
    n.version = version;
    n.textureMode = mode;
    return {Push(std::move(n)), desc};
}

Image FrameBuilder::Kernel(std::string_view name, std::span<const Image> inputs, ImageDesc out, const KernelFn& fn) {
    FrameNode n;
    n.kind = NodeKind::Kernel;
    n.name = name;
    n.desc = out;
    for (const Image& i : inputs) { n.inputs.push_back(i.node); }
    n.kernel.inputCount = static_cast<std::uint8_t>(inputs.size());
    KernelContext k(n.kernel, m_uniforms);
    k.SetHardwareRayQuery(m_rayQuery);
    Expr root = fn(k);
    if (!root.graph) { root = k.Const(root.Literal()[0], root.Literal()[1], root.Literal()[2], root.Literal()[3]); }
    n.kernel.root = k.Finish(root).id;
    return {Push(std::move(n)), out};
}

Image FrameBuilder::Kernel(std::string_view name, std::span<const Image> inputs, std::span<const StorageBuffer> buffers, ImageDesc out, const KernelFn& fn) {
    const Image img = Kernel(name, inputs, out, fn);
    for (const StorageBuffer& b : buffers) { m_nodes[img.node].storage.push_back(b.node); }
    return img;
}

StorageBuffer FrameBuilder::Storage(std::string_view name, std::uint32_t words, std::span<const std::uint32_t> data, std::uint64_t version) {
    FrameNode n;
    n.kind = NodeKind::Storage;
    n.name = "storage:" + std::string(name);
    n.history = name;
    n.words = words;
    n.desc = {words, 1, Format::RGBA8}; // (as a heap slot: one word per "pixel")
    n.storageData = data;
    n.version = version;
    return {Push(std::move(n)), words};
}

StorageBuffer FrameBuilder::AccelerationStructure(std::string_view name, std::span<const float> vertices, std::uint64_t version) {
    auto handle = std::make_shared<std::array<std::uint32_t, 4>>();
    const StorageBuffer b = Storage(name, 4, std::span<const std::uint32_t>(handle->data(), 4), version);
    m_nodes[b.node].accelVertices = vertices;
    m_nodes[b.node].accelHandle = std::move(handle);
    return b;
}

void FrameBuilder::Compute(std::string_view name, std::uint32_t threadsX, std::uint32_t threadsY, std::span<const Image> images,
                           std::span<const StorageBuffer> buffers, const KernelFn& fn) {
    FrameNode n;
    n.kind = NodeKind::Compute;
    n.name = name;
    n.desc = {threadsX, threadsY, Format::RGBA32F};
    for (const Image& i : images) { n.inputs.push_back(i.node); }
    for (const StorageBuffer& b : buffers) { n.storage.push_back(b.node); }
    n.kernel.inputCount = static_cast<std::uint8_t>(images.size());
    KernelContext k(n.kernel, m_uniforms);
    k.SetHardwareRayQuery(m_rayQuery);
    fn(k); // (the value is ignored: a compute step is its effects)
    n.kernel.root = n.kernel.memory != kNone ? n.kernel.memory : k.Const(0, 0, 0, 0).id; // the last effect: keeps the chain alive
    Push(std::move(n));
}

void FrameBuilder::CopyStorage(std::string_view name, StorageBuffer src, StorageBuffer dst, std::uint32_t words, bool driverCopy) {
    if (words == 0) { return; }
    const StorageBuffer bufs[] = {src, dst};
    const std::uint32_t vec4s = words / 4, tail = words % 4;
    // Workgroup-strided: group g covers 8 x 64 float4 in one run, thread t copies float4 g*512 + j*64 + t (j < 8) -
    // every load of a wave is one contiguous run, and 8 loads per thread are in flight together.
    const std::uint32_t groups = (vec4s + 511) / 512;
    Compute(name, std::max(groups, 1u) * 64, 1, {}, bufs, [vec4s, tail, words](KernelContext& k) {
        const Expr t = k.ThreadIndex(), base = IAdd(IMul(IShr(t, Bits(6u)), Bits(512u)), IAnd(t, Bits(63u)));
        Expr at[8], v[8], last;
        for (std::uint32_t j = 0; j < 8; ++j) {
            at[j] = IAdd(base, Bits(j * 64)); // (float4 index; past the end -> an out-of-range word index, dropped)
            at[j] = Select(Less(ToFloat(at[j]), Expr(float(vec4s) - 0.5f)), IMul(at[j], Bits(4u)), Bits(0xFFFFFFF0u));
            v[j] = k.Load(0, at[j]);
        }
        for (std::uint32_t j = 0; j < 8; ++j) { last = k.Store(1, at[j], v[j]); }
        for (std::uint32_t w = 0; w < tail; ++w) { // the last words (thread 0)
            const Expr at1 = Select(Less(ToFloat(t), Expr(0.5f)), Bits(words - tail + w), Bits(0xFFFFFFF0u));
            last = k.StoreWord(1, at1, k.LoadWord(0, at1));
        }
        return last;
    });
    if (driverCopy) { m_nodes.back().copyWords = words; }
}

void FrameBuilder::HostCompute(std::string_view name, std::span<const StorageBuffer> buffers, std::function<void(std::span<const HostBuffer>, IJobSystem*)> fn) {
    if (!m_hostCompute) { return; }
    FrameNode n;
    n.kind = NodeKind::Compute;
    n.name = name;
    n.desc = {64, 1, Format::RGBA32F}; // (no grid: the CPU code runs once)
    for (const StorageBuffer& b : buffers) { n.storage.push_back(b.node); }
    KernelContext k(n.kernel, m_uniforms);
    n.kernel.root = k.Const(0, 0, 0, 0).id;
    n.host = std::move(fn);
    Push(std::move(n));
}

Image FrameBuilder::Raster(std::string_view name, ImageDesc target, std::span<const Vertex> triangles, Image texture, Blend blend,
                           std::array<float, 4> clear, Sampler sampler) {
    FrameNode n;
    n.kind = NodeKind::Raster;
    n.scissor = m_scissor;
    n.name = name;
    n.desc = target;
    if (texture.IsValid()) { n.inputs.push_back(texture.node); }
    n.vertices.assign(triangles.begin(), triangles.end());
    n.blend = blend;
    n.sampler = sampler;
    n.clear = clear;
    return {Push(std::move(n)), target};
}

Image FrameBuilder::Raster(std::string_view name, ImageDesc target, std::span<const float> vertices, std::uint32_t varyings,
                           std::span<const Image> textures, const KernelFn& program, Blend blend, Image base, std::array<float, 4> clear) {
    FrameNode n;
    n.kind = NodeKind::Raster;
    n.scissor = m_scissor;
    n.name = name;
    n.desc = target;
    n.program = true;
    n.varyings = varyings;
    const std::size_t stride = 2 + 4 * std::size_t(varyings);
    n.vertexData.assign(vertices.begin(), vertices.begin() + std::ptrdiff_t(vertices.size() / (3 * stride) * (3 * stride))); // whole triangles
    for (const Image& t : textures) { n.inputs.push_back(t.node); }
    if (base.IsValid()) { n.inputs.push_back(base.node), n.hasBase = true; }
    n.kernel.inputCount = static_cast<std::uint8_t>(textures.size());
    KernelContext k(n.kernel, m_uniforms);
    k.SetHardwareRayQuery(m_rayQuery);
    Expr root = program(k);
    if (!root.graph) { root = k.Const(root.Literal()[0], root.Literal()[1], root.Literal()[2], root.Literal()[3]); }
    n.kernel.root = root.id;
    n.blend = blend;
    n.clear = clear;
    return {Push(std::move(n)), target};
}

KernelGraph BuildProgram(const KernelFn& program, std::uint8_t textures) {
    KernelGraph g;
    g.inputCount = textures;
    std::vector<std::array<float, 4>> uniforms;
    KernelContext k(g, uniforms);
    Expr root = program(k);
    if (!root.graph) { root = k.Const(root.Literal()[0], root.Literal()[1], root.Literal()[2], root.Literal()[3]); }
    g.root = root.id;
    return g;
}

KernelGraph BuildVertexProgram(const VertexFn& vertex, std::uint32_t varyings) {
    KernelGraph g; // its own graph: only the instance record and the corner (no uniforms or textures)
    std::vector<std::array<float, 4>> noUniforms;
    KernelContext k(g, noUniforms);
    VertexOutput out = vertex(k);
    auto resolve = [&](Expr e) { return e.graph ? e.id : k.Const(e.Literal()[0], e.Literal()[1], e.Literal()[2], e.Literal()[3]).id; };
    g.outputs.push_back(resolve(out.position));
    for (std::uint32_t i = 0; i < varyings; ++i) {
        g.outputs.push_back(i < out.varyings.size() ? resolve(out.varyings[i]) : k.Const(0, 0, 0, 0).id);
    }
    return g;
}

Image FrameBuilder::Raster(std::string_view name, ImageDesc target, std::span<const float> instances, std::uint32_t floatsPerInstance,
                           const KernelGraph& vertex, std::uint32_t varyings, std::span<const Image> textures, const KernelGraph& program,
                           Blend blend, Image base, std::array<float, 4> clear) {
    FrameNode n;
    n.kind = NodeKind::Raster;
    n.scissor = m_scissor;
    n.name = name;
    n.desc = target;
    n.program = true;
    n.instanced = true;
    n.varyings = varyings;
    n.instanceFloats = std::max<std::uint32_t>(1, floatsPerInstance);
    n.vertexData.assign(instances.begin(), instances.begin() + std::ptrdiff_t(instances.size() / n.instanceFloats * n.instanceFloats));
    for (const Image& t : textures) { n.inputs.push_back(t.node); }
    if (base.IsValid()) { n.inputs.push_back(base.node), n.hasBase = true; }
    (void)program.Hash(), (void)vertex.Hash(), (void)program.OpKinds(), (void)vertex.OpKinds(); // cache the nodes' hashes in the caller's graphs (copies inherit them)
    n.kernel = program;
    n.kernel.inputCount = static_cast<std::uint8_t>(textures.size());
    n.vertexProgram = vertex;
    n.blend = blend;
    n.clear = clear;
    return {Push(std::move(n)), target};
}

Image FrameBuilder::Raster(std::string_view name, ImageDesc target, std::span<const float> instances, std::uint32_t floatsPerInstance,
                           const VertexFn& vertex, std::uint32_t varyings, std::span<const Image> textures, const KernelFn& program,
                           Blend blend, Image base, std::array<float, 4> clear) {
    FrameNode n;
    n.kind = NodeKind::Raster;
    n.scissor = m_scissor;
    n.name = name;
    n.desc = target;
    n.program = true;
    n.instanced = true;
    n.varyings = varyings;
    n.instanceFloats = std::max<std::uint32_t>(1, floatsPerInstance);
    n.vertexData.assign(instances.begin(), instances.begin() + std::ptrdiff_t(instances.size() / n.instanceFloats * n.instanceFloats));
    for (const Image& t : textures) { n.inputs.push_back(t.node); }
    if (base.IsValid()) { n.inputs.push_back(base.node), n.hasBase = true; }
    n.kernel.inputCount = static_cast<std::uint8_t>(textures.size());
    KernelContext k(n.kernel, m_uniforms);
    k.SetHardwareRayQuery(m_rayQuery);
    Expr root = program(k);
    if (!root.graph) { root = k.Const(root.Literal()[0], root.Literal()[1], root.Literal()[2], root.Literal()[3]); }
    n.kernel.root = root.id;
    n.vertexProgram = BuildVertexProgram(vertex, varyings);
    n.blend = blend;
    n.clear = clear;
    return {Push(std::move(n)), target};
}

Image FrameBuilder::RasterMeshes(std::string_view name, ImageDesc target, const MeshPass& pass) {
    FrameNode n;
    n.kind = NodeKind::Raster;
    n.scissor = m_scissor;
    n.name = name;
    n.desc = target;
    n.program = true;
    n.mesh = true;
    n.varyings = pass.varyings;
    n.vertexFloats = std::max<std::uint32_t>(1, pass.vertexFloats);
    // GPU-driven counts: every record gets its count word appended, and the vertex program (below) collapses the
    // copies at or past the count to a point outside the clip volume - the same on every backend (GPUs that draw
    // indirectly also skip their vertex work; software skips them outright).
    const bool counted = pass.vertex && pass.countBuffer >= 0 && std::size_t(pass.countBuffer) < pass.buffers.size() && pass.instanceFloats < 255;
    n.instanceFloats = pass.instanceFloats + (counted ? 1u : 0u);
    n.countBuffer = counted ? pass.countBuffer : -1;
    n.draws.reserve(pass.draws.size());
    n.vertexData.reserve(pass.draws.size() * pass.instanceFloats);
    for (MeshDraw d : pass.draws) {
        d.instances = std::clamp<std::uint32_t>(d.instances, 0u, 65535u);
        const std::uint32_t total = d.indices.empty() ? std::uint32_t(d.vertices.size() / n.vertexFloats) : std::uint32_t(d.indices.size());
        d.firstVertex = std::min(d.firstVertex, total);
        d.vertexCount = d.vertexCount == 0 ? total - d.firstVertex : std::min(d.vertexCount, total - d.firstVertex);
        const std::uint32_t per = pass.topology == Topology::Triangles ? 3u : pass.topology == Topology::Lines ? 2u : 1u;
        d.vertexCount -= d.vertexCount % per; // whole triangles / lines
        const std::size_t given = std::min<std::size_t>(d.record.size(), pass.instanceFloats);
        n.vertexData.insert(n.vertexData.end(), d.record.begin(), d.record.begin() + std::ptrdiff_t(given));
        n.vertexData.resize(n.vertexData.size() + (pass.instanceFloats - given), 0.0f);
        if (counted) { n.vertexData.push_back(std::bit_cast<float>(d.countWord)); } // the hidden last record float
        d.record = {};
        n.draws.push_back(d);
    }
    for (const Image& t : pass.textures) { n.inputs.push_back(t.node); }
    for (const StorageBuffer& b : pass.buffers) { n.storage.push_back(b.node); } // (after the textures, before the base: Compiler)
    if (pass.base.IsValid()) { n.inputs.push_back(pass.base.node), n.hasBase = true; }
    n.kernel.inputCount = static_cast<std::uint8_t>(pass.textures.size());
    if (pass.fragment) {
        (void)pass.fragment->Hash(), (void)pass.fragment->OpKinds(); // caches the nodes' hash in the caller's graph: every frame's copy inherits it
        n.kernel = *pass.fragment;
        n.kernel.inputCount = static_cast<std::uint8_t>(pass.textures.size());
        n.uniformBase = static_cast<std::uint32_t>(m_uniforms.size()); // the pass's own values (not part of the shape)
        m_uniforms.insert(m_uniforms.end(), pass.uniforms.begin(), pass.uniforms.end());
    } else if (pass.fragmentFn) {
        KernelContext k(n.kernel, m_uniforms);
    k.SetHardwareRayQuery(m_rayQuery);
        Expr root = pass.fragmentFn(k);
        if (!root.graph) { root = k.Const(root.Literal()[0], root.Literal()[1], root.Literal()[2], root.Literal()[3]); }
        n.kernel.root = root.id;
    }
    if (pass.vertex) {
        (void)pass.vertex->Hash(), (void)pass.vertex->OpKinds();
        n.vertexProgram = *pass.vertex;
        if (counted && !n.vertexProgram.outputs.empty()) {
            std::vector<std::array<float, 4>> noUniforms;
            KernelContext k(n.vertexProgram, noUniforms);
            const Expr count = ToFloat(k.LoadWord(pass.countBuffer, k.Instance(int(pass.instanceFloats))));
            const Expr position{&n.vertexProgram, n.vertexProgram.outputs[0]};
            n.vertexProgram.outputs[0] = Select(count - k.InstanceIndex() - 0.5f, position, Combine(0.0f, 0.0f, 2.0f, 1.0f)).id; // z > w: clipped
        }
    }
    n.blend = pass.blend;
    n.clear = pass.clear;
    n.depthName = pass.depth;
    n.clearDepth = pass.clearDepth, n.depthTest = pass.depthTest, n.depthWrite = pass.depthWrite;
    n.cull = pass.cull;
    n.topology = pass.topology;
    return {Push(std::move(n)), target};
}

Image FrameBuilder::History(std::string_view name, ImageDesc desc) {
    FrameNode n;
    n.kind = NodeKind::HistoryLoad;
    n.name = "history:" + std::string(name);
    n.history = name;
    n.desc = desc;
    return {Push(std::move(n)), desc};
}

void FrameBuilder::StoreHistory(std::string_view name, Image image) {
    FrameNode n;
    n.kind = NodeKind::HistoryStore;
    n.name = "store:" + std::string(name);
    n.history = name;
    n.inputs = {image.node};
    Push(std::move(n));
}

ReadbackId FrameBuilder::Readback(Image image) {
    std::uint32_t index = 0;
    for (const FrameNode& n : m_nodes) { index += n.kind == NodeKind::Readback && !n.done; }
    FrameNode n;
    n.kind = NodeKind::Readback;
    n.name = "readback";
    n.inputs = {image.node};
    Push(std::move(n));
    return {index};
}

void FrameBuilder::ReadbackLater(Image image, std::function<void(ImageData&&)> done) {
    FrameNode n;
    n.kind = NodeKind::Readback;
    n.name = "readback later";
    n.inputs = {image.node};
    m_pendingLater->fetch_add(1, std::memory_order_acq_rel);
    n.done = [done = std::move(done), pending = m_pendingLater](ImageData&& image) {
        if (done) { done(std::move(image)); }
        pending->fetch_sub(1, std::memory_order_acq_rel);
    };
    Push(std::move(n));
}

void FrameBuilder::Export(Image image, const NativeImageTarget& target) {
    FrameNode n;
    n.kind = NodeKind::Readback;
    n.name = "export";
    n.inputs = {image.node};
    n.done = [](ImageData&&) {}; // backends that cannot export treat it as a dropped readback
    n.external = target;
    Push(std::move(n));
}

void FrameBuilder::Present(Image image) {
    FrameNode n;
    n.kind = NodeKind::Present;
    n.name = "present";
    n.inputs = {image.node};
    Push(std::move(n));
}

Image FrameBuilder::EncodeForDisplay(Image linear, const DisplayOutput& display) {
    if (display.encoding == DisplayEncoding::Sdr || !linear.IsValid()) { return linear; }
    const Image in[] = {linear};
    const ImageDesc out{linear.desc.width, linear.desc.height, Format::RGBA16F};
    if (display.encoding == DisplayEncoding::ExtendedLinear) {
        const float s = display.whiteScale;
        return Kernel("display extended linear", in, out, [s](KernelContext& k) {
            const Expr c = k.Sample(0);
            return Combine(c.x() * k.Uniform(s).x(), c.y() * k.Uniform(s).x(), c.z() * k.Uniform(s).x(), c.w());
        });
    }
    // HDR10: Rec.709 -> Rec.2020 (BT.2087), SDR white at paperWhiteNits, then the PQ curve (SMPTE ST 2084).
    const float scale = display.paperWhiteNits / 10000.0f;
    return Kernel("display hdr10", in, out, [scale](KernelContext& k) {
        const Expr c = Max(k.Sample(0), Expr(0.0f));
        const Expr r = c.x() * 0.6274040f + c.y() * 0.3292820f + c.z() * 0.0433136f;
        const Expr g = c.x() * 0.0690970f + c.y() * 0.9195400f + c.z() * 0.0113612f;
        const Expr b = c.x() * 0.0163916f + c.y() * 0.0880132f + c.z() * 0.8955950f;
        const Expr y = Min(Combine(r, g, b, 0.0f) * k.Uniform(scale).x(), Expr(1.0f));
        const Expr p = Pow(Max(y, Expr(1e-10f)), Expr(0.1593017578125f));
        const Expr e = Pow((p * 18.8515625f + 0.8359375f) / (p * 18.6875f + 1.0f), Expr(78.84375f));
        return Combine(e.x(), e.y(), e.z(), c.w());
    });
}

std::uint64_t FrameShape(const FrameBuilder& frame) {
    std::uint64_t h = 0xcbf29ce484222325ull;
    for (const FrameNode& n : frame.Nodes()) {
        h = Mix(h, static_cast<std::uint64_t>(n.kind) | (std::uint64_t(n.blend) << 8) | (std::uint64_t(n.sampler.mag) << 16) |
                       (std::uint64_t(n.sampler.min) << 24) | (std::uint64_t(n.textureMode) << 32));
        h = HashDesc(h, n.desc);
        h = HashText(h, n.history);
        for (std::uint32_t i : n.inputs) { h = Mix(h, i); }
        for (std::uint32_t i : n.storage) { h = Mix(h, 0x5000000000ull + i); }
        h = Mix(h, n.words);
        if (n.kind == NodeKind::Kernel || n.kind == NodeKind::Compute || n.program) { h = Mix(h, n.kernel.Hash()); }
        if (n.program) { h = Mix(h, (std::uint64_t(n.varyings) << 1) | (n.hasBase ? 1u : 0u)); }
        if (n.instanced) { h = Mix(h, n.vertexProgram.Hash() ^ (std::uint64_t(n.instanceFloats) << 40)); }
        if (n.mesh) {
            h = Mix(h, n.vertexProgram.Hash() ^ (std::uint64_t(n.instanceFloats) << 40) ^ (std::uint64_t(n.vertexFloats) << 48));
            h = Mix(h, std::uint64_t(n.cull) | (std::uint64_t(n.clearDepth) << 4) | (std::uint64_t(n.depthTest) << 5) | (std::uint64_t(n.depthWrite) << 6) | (std::uint64_t(n.topology) << 8));
            h = HashText(h, n.depthName);
        }
        if (n.kind == NodeKind::Readback) { h = Mix(Mix(h, n.done ? 1u : 0u), n.external.image ? 2u : 0u); }
    }
    return Mix(h, frame.Uniforms().size());
}

std::uint64_t FrameContent(const FrameBuilder& frame, std::uint64_t shape) {
    std::uint64_t h = shape;
    for (const auto& u : frame.Uniforms()) {
        for (float v : u) { h = Mix(h, std::bit_cast<std::uint32_t>(v)); }
    }
    for (const FrameNode& n : frame.Nodes()) {
        for (float v : n.pixels) { h = Mix(h, std::bit_cast<std::uint32_t>(v)); }
        for (const Vertex& v : n.vertices) {
            for (float f : {v.x, v.y, v.u, v.v, v.r, v.g, v.b, v.a}) { h = Mix(h, std::bit_cast<std::uint32_t>(f)); }
        }
        for (float v : n.clear) { h = Mix(h, std::bit_cast<std::uint32_t>(v)); }
        for (float v : n.vertexData) { h = Mix(h, std::bit_cast<std::uint32_t>(v)); }
        if (n.kind == NodeKind::Texture) { h = Mix(h, n.version); } // its content is its version
        for (const MeshDraw& d : n.draws) {
            h = Mix(Mix(Mix(h, d.key), d.version), (std::uint64_t(d.firstVertex) << 32) | d.vertexCount);
            h = Mix(h, (std::uint64_t(d.instances) << 32) | d.countWord); // (a culling result changes only these)
        }
        for (int v : n.scissor) { h = Mix(h, std::uint32_t(v)); } // (a scrolled list moves only its scissor)
    }
    return h;
}

} // namespace macro::gfx
