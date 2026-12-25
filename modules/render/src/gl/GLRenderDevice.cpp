// OpenGL 3.3 core / OpenGL ES 3.0 / WebGL2 implementation of IRenderDevice.
//
// Frame execution (Execute):
//   1. apply queued resource operations (texture uploads, material compiles, deletions);
//   2. upload the frame's three linear arrays - instances, mesh vertices, mesh indices - with one
//      buffer upload each (orphaning, so the driver never stalls on last frame's buffer);
//   3. walk the sorted commands, changing program / textures / blend only when they differ.
// Instanced quads need no vertex buffer at all: the vertex shader builds the corners from gl_VertexID
// and reads one 64-byte Instance2D record per quad (attribute divisor 1). GL 3.3 / WebGL2 have no
// base-instance draws, so a command's first instance is selected by re-pointing the instance
// attributes (5 cheap calls) - the moral equivalent of passing a GPU pointer to the draw.
#include <functional>
#include <cmath>
#include <array>
#include <algorithm>
#include <bit>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>
#include "macro/core/Accessibility.hpp"
#include "GLLoader.hpp"
#include "macro/core/SpinLock.hpp"
#include "macro/core/render/IRenderDevice.hpp"
#include "GlslMaterial.hpp"
#include "GLScene3D.hpp"
#include <memory>

namespace macro {
namespace {

using namespace gl;

// ---------------------------------------------------------------- shaders
constexpr const char* kInstanceVertex = R"(
layout(location = 0) in vec4 aCenterHalf;  // center.xy, halfSize.xy
layout(location = 1) in vec2 aRotShape;    // rotation (rad), shape (+8 = isotropic canvas)
layout(location = 2) in vec4 aColor;       // RGBA8, normalised
layout(location = 3) in vec4 aUv;          // min.xy, max.xy
layout(location = 4) in vec4 aParams;
uniform mat3 uViewProjection;
uniform vec2 uAspect;
out vec2 vLocal;
out vec2 vUv;
out vec2 vWorld;
out vec4 vColor;
out vec4 vParams;
flat out float vShape;
flat out vec2 vHalf;
const vec2 kCorners[6] = vec2[6](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(1.0, 1.0),
                                 vec2(-1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, 1.0));
void main() {
    vec2 l = kCorners[gl_VertexID];
    float s = sin(aRotShape.x), c = cos(aRotShape.x);
    vec2 p = l * aCenterHalf.zw;
    p = vec2(c * p.x - s * p.y, s * p.x + c * p.y);
    float shape = aRotShape.y;
    if (shape >= 7.5) { p.x *= uAspect.x; shape -= 8.0; }
    vec2 world = aCenterHalf.xy + p;
    vec3 clip = uViewProjection * vec3(world, 1.0);
    gl_Position = vec4(clip.xy, 0.0, 1.0);
    vec2 t = l * 0.5 + 0.5;
    vLocal = l;
    vUv = mix(aUv.xy, aUv.zw, vec2(t.x, 1.0 - t.y)); // image rows are stored top-down
    vWorld = world;
    vColor = aColor;
    vParams = aParams;
    vShape = shape;
    vHalf = abs(aCenterHalf.zw);
}
)";

// Shared fragment prologue for the built-in shapes and for user materials.
constexpr const char* kFragmentPrologue = R"(
in vec2 vLocal;
in vec2 vUv;
in vec2 vWorld;
in vec4 vColor;
in vec4 vParams;
flat in float vShape;
flat in vec2 vHalf;
uniform sampler2D uTexture0;
uniform sampler2D uTexture1;
uniform sampler2D uTexture2;
uniform float uTime;
out vec4 FragColor;
// Anti-aliased coverage of a signed distance (negative inside), one pixel wide.
float Coverage(float d) { return clamp(0.5 - d / max(fwidth(d), 1e-6), 0.0, 1.0); }
)";

// Built-in "material": textured quad, or a circle / ring / capsule evaluated as a distance field.
constexpr const char* kShapeMaterial = R"(
vec4 Material() {
    if (vShape > 2.5 && vShape < 3.5) {                    // MTSDF glyph: median of rgb = distance, 0.5 = the outline
        vec3 t = texture(uTexture0, vUv).rgb;
        float a = max(min(t.r, t.g), min(max(t.r, t.g), t.b));
        float w = vParams.x > 0.0 ? vParams.x * 0.5 * (fwidth(vUv.x) + fwidth(vUv.y)) : fwidth(a); // alpha per screen pixel
        return vec4(vColor.rgb, vColor.a * clamp((a - 0.5) / max(w, 1e-6) + 0.5, 0.0, 1.0));
    }
    vec4 c = texture(uTexture0, vUv) * vColor;
    if (vShape > 0.5) {
        vec2 p = vLocal * vHalf;
        float d;
        if (vShape < 1.5) {                                // circle; vParams.x > 0 = ring width
            d = length(p) - vHalf.x;
            if (vParams.x > 0.0) { d = abs(d + vParams.x * 0.5) - vParams.x * 0.5; }
        } else if (vShape < 2.5) {                         // capsule (thick line with round caps)
            float r = vHalf.y;
            d = length(vec2(max(abs(p.x) - (vHalf.x - r), 0.0), p.y)) - r;
        } else {                                           // rounded rectangle; radius vParams.y, outline vParams.x
            vec2 q = abs(p) - (vHalf - vec2(vParams.y));
            d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - vParams.y;
            if (vParams.x > 0.0) { d = abs(d + vParams.x * 0.5) - vParams.x * 0.5; }
        }
        c.a *= Coverage(d);
    }
    return c;
}
)";

constexpr const char* kFragmentEpilogue = R"(
void main() {
    vec4 c = Material();
    if (c.a <= 0.0) { discard; }
    FragColor = c;
}
)";

constexpr const char* kMeshVertex = R"(
layout(location = 0) in vec2 aPosition;
layout(location = 1) in vec2 aUv;
layout(location = 2) in vec4 aColor;
uniform mat3 uViewProjection;
out vec2 vUv;
out vec4 vColor;
void main() {
    vUv = aUv;
    vColor = aColor;
    vec3 p = uViewProjection * vec3(aPosition, 1.0);
    gl_Position = vec4(p.xy, 0.0, 1.0);
}
)";

constexpr const char* kMeshFragment = R"(
in vec2 vUv;
in vec4 vColor;
uniform sampler2D uTexture0;
out vec4 FragColor;
void main() { FragColor = texture(uTexture0, vUv) * vColor; }
)";

struct Program {
    GLuint id = 0;
    GLint viewProjection = -1, aspect = -1, time = -1, texture0 = -1, texture1 = -1, texture2 = -1;
};

struct TextureObject {
    GLuint id = 0;
    GLScene3D::Target target; ///< renderTarget textures: framebuffer + depth
};

class GLRenderDevice final : public IRenderDevice {
public:
    void SetJobSystem(IJobSystem* jobs) override { m_scene.SetJobSystem(jobs); } // splat sorts
    void SetColorVisionFilter(std::uint8_t vision, float severity, bool simulate) override {
        const access::ColorVision cv = access::ColorVision(std::min<int>(vision, 4));
        m_vision = vision != 0 && severity > 0.0f;
        if (m_vision) { m_visionMatrix = simulate ? access::SimulationMatrix(cv, severity) : access::CorrectionMatrix(cv, severity); }
    }
    std::uint64_t NativeTexture(TextureId id) const override {
        const auto it = m_textures.find(id.value);
        return it == m_textures.end() ? 0 : it->second.id;
    }
    bool Initialize(IGraphicsContext& context) override {
        m_api = context.Api();
        context.MakeCurrent();
        const char* missing = nullptr;
        if (!LoadFunctions(context, &missing)) {
            SetError(std::string("missing GL entry point ") + (missing ? missing : "?"));
            return false;
        }
        if (const GLubyte* name = GetString(RENDERER)) {
            const GLubyte* version = GetString(VERSION);
            m_description = std::string("OpenGL: ") + reinterpret_cast<const char*>(name) + (version ? std::string(" (") + reinterpret_cast<const char*>(version) + ")" : "");
        }
        Disable(DEPTH_TEST);
        Disable(CULL_FACE);

        // Instance VAO: attributes come from the per-frame instance buffer, one record per quad.
        GenVertexArrays(1, &m_instanceVao);
        GenBuffers(1, &m_instanceBuffer);
        BindVertexArray(m_instanceVao);
        BindBuffer(ARRAY_BUFFER, m_instanceBuffer);
        for (GLuint a = 0; a < 5; ++a) {
            EnableVertexAttribArray(a);
            VertexAttribDivisor(a, 1);
        }
        PointInstances(0);

        // Mesh VAO: classic indexed triangles (dynamic polygons, user meshes).
        GenVertexArrays(1, &m_meshVao);
        GenBuffers(1, &m_meshVbo);
        GenBuffers(1, &m_meshIbo);
        BindVertexArray(m_meshVao);
        BindBuffer(ARRAY_BUFFER, m_meshVbo);
        BindBuffer(ELEMENT_ARRAY_BUFFER, m_meshIbo);
        VertexAttribPointer(0, 2, FLOAT, 0, sizeof(Vertex2D), reinterpret_cast<const void*>(offsetof(Vertex2D, position)));
        VertexAttribPointer(1, 2, FLOAT, 0, sizeof(Vertex2D), reinterpret_cast<const void*>(offsetof(Vertex2D, uv)));
        VertexAttribPointer(2, 4, UNSIGNED_BYTE, 1, sizeof(Vertex2D), reinterpret_cast<const void*>(offsetof(Vertex2D, color)));
        EnableVertexAttribArray(0);
        EnableVertexAttribArray(1);
        EnableVertexAttribArray(2);
        BindVertexArray(0);

        m_shapeProgram = Link(kInstanceVertex, std::string(kFragmentPrologue) + kShapeMaterial + kFragmentEpilogue);
        m_meshProgram = Link(kMeshVertex, kMeshFragment);
        m_has3D = m_scene.Initialize(m_api);
        if (!m_has3D) { m_error = m_scene.Error(); } // 2D still works
        return m_shapeProgram.id != 0 && m_meshProgram.id != 0;
    }

    void Shutdown() override {
        ApplyPending(); // deletions queued at shutdown still have to happen
        if (m_nv12Program.id) {
            DeleteProgram(m_nv12Program.id), DeleteTextures(2, m_nv12Planes), DeleteFramebuffers(1, &m_nv12Fbo), DeleteVertexArrays(1, &m_nv12Vao);
            m_nv12Program = {};
        }
        for (auto& [id, tex] : m_textures) {
            GLScene3D::DestroyTarget(tex.target);
            if (tex.id) { DeleteTextures(1, &tex.id); }
        }
        m_scene.Shutdown();
        m_has3D = false;
        m_textures.clear();
        for (auto& [id, program] : m_materials) { if (program.id) { DeleteProgram(program.id); } }
        m_materials.clear();
        if (m_shapeProgram.id) { DeleteProgram(m_shapeProgram.id); }
        if (m_visionProgram.id) { DeleteProgram(m_visionProgram.id), DeleteVertexArrays(1, &m_visionVao); }
        if (m_visionTexture) { DeleteTextures(1, &m_visionTexture); }
        if (m_meshProgram.id) { DeleteProgram(m_meshProgram.id); }
        m_shapeProgram = m_meshProgram = {};
        const GLuint buffers[3] = {m_instanceBuffer, m_meshVbo, m_meshIbo};
        if (m_instanceBuffer) { DeleteBuffers(3, buffers); }
        const GLuint vaos[2] = {m_instanceVao, m_meshVao};
        if (m_instanceVao) { DeleteVertexArrays(2, vaos); }
        m_instanceBuffer = m_meshVbo = m_meshIbo = m_instanceVao = m_meshVao = 0;
        m_instanceCapacity = m_meshVertexCapacity = m_meshIndexCapacity = 0;
    }

    GraphicsApi Api() const override { return m_api; }

    // ---------------------------------------------------------------- resources (any thread)
    TextureId CreateTexture(const TextureDesc& desc, const void* pixels) override {
        LockGuard lock(m_pendingMutex);
        const TextureId id{++m_nextId};
        m_pending.push_back(PendingOp{PendingOp::Type::CreateTexture, id.value, desc, CopyPixels(desc, pixels), {}});
        return id;
    }
    void UpdateTexture(TextureId id, const TextureDesc& desc, const void* pixels) override {
        if (!id.IsValid()) { return; }
        LockGuard lock(m_pendingMutex);
        m_pending.push_back(PendingOp{PendingOp::Type::UpdateTexture, id.value, desc, CopyPixels(desc, pixels), {}});
    }
    void DestroyTexture(TextureId id) override {
        if (!id.IsValid()) { return; }
        LockGuard lock(m_pendingMutex);
        m_pending.push_back(PendingOp{PendingOp::Type::DestroyTexture, id.value, {}, {}, {}});
    }
    bool Supports3D() const override { return m_has3D; }
    MeshId CreateMesh(const MeshData& mesh) override {
        LockGuard lock(m_pendingMutex);
        const MeshId id{++m_nextId};
        PendingOp op{PendingOp::Type::CreateMesh, id.value, {}, {}, {}};
        op.mesh = std::make_shared<MeshData>(mesh);
        m_pending.push_back(std::move(op));
        return id;
    }
    void UpdateMeshVertices(MeshId id, std::span<const Vertex3D> vertices) override {
        if (!id.IsValid()) { return; }
        LockGuard lock(m_pendingMutex);
        PendingOp op{PendingOp::Type::UpdateMesh, id.value, {}, {}, {}};
        op.mesh = std::make_shared<MeshData>();
        op.mesh->vertices.assign(vertices.begin(), vertices.end());
        m_pending.push_back(std::move(op));
    }
    void DestroyMesh(MeshId id) override {
        if (!id.IsValid()) { return; }
        LockGuard lock(m_pendingMutex);
        m_pending.push_back(PendingOp{PendingOp::Type::DestroyMesh, id.value, {}, {}, {}});
    }
    SplatsId CreateSplats(const GaussianCloud& cloud) override {
        LockGuard lock(m_pendingMutex);
        const SplatsId id{++m_nextId};
        PendingOp op{PendingOp::Type::CreateSplats, id.value, {}, {}, {}};
        op.splats = std::make_shared<GaussianCloud>(cloud);
        m_pending.push_back(std::move(op));
        return id;
    }
    void DestroySplats(SplatsId id) override {
        if (!id.IsValid()) { return; }
        LockGuard lock(m_pendingMutex);
        m_pending.push_back(PendingOp{PendingOp::Type::DestroySplats, id.value, {}, {}, {}});
    }
    ShaderId CreateShader(const ShaderDesc& desc) override {
        LockGuard lock(m_pendingMutex);
        const ShaderId id{++m_nextId};
        // C++-op materials become GLSL here (generated once, compiled on the context thread like any material).
        m_pending.push_back(PendingOp{PendingOp::Type::CreateShader, id.value, {}, {}, desc.program ? EmitMaterialGlsl(desc.program) : std::string(desc.glslMaterial)});
        return id;
    }
    void DestroyShader(ShaderId id) override {
        if (!id.IsValid()) { return; }
        LockGuard lock(m_pendingMutex);
        m_pending.push_back(PendingOp{PendingOp::Type::DestroyShader, id.value, {}, {}, {}});
    }

    // ---------------------------------------------------------------- frame execution (context thread)
    void Execute(const RenderFrame& frame) override {
        ApplyPending();
        BeginGpuTimer();
        m_stats = {};
        const int w = static_cast<int>(frame.framebufferSize.x), h = static_cast<int>(frame.framebufferSize.y);
        // 3D views first: the 2D commands below may draw their targets.
        std::uint32_t drawCalls3D = 0;
        for (const View3D& view : frame.views3D) {
            const auto it = m_textures.find(view.target.value);
            if (!m_has3D || it == m_textures.end() || !it->second.target.framebuffer) { continue; }
            m_scene.Render(view, it->second.target, [this](TextureId t) { return Native(t); }, w, h);
            drawCalls3D += m_scene.DrawCalls();
        }
        Viewport(0, 0, w > 0 ? w : 1, h > 0 ? h : 1);
        ClearColor(frame.clear[0], frame.clear[1], frame.clear[2], frame.clear[3]);
        Clear(COLOR_BUFFER_BIT);
        Enable(BLEND);

        // One upload per array, into buffers of a fixed (grow-only) capacity: the storage is orphaned with
        // the *same* size every frame and filled with BufferSubData. Orphaning with the exact, varying size
        // made drivers allocate fresh blocks of a new size each frame, which fragmented memory (RSS crept up).
        if (!frame.instances.empty()) {
            BindBuffer(ARRAY_BUFFER, m_instanceBuffer);
            Upload(ARRAY_BUFFER, m_instanceCapacity, frame.instances.data(), frame.instances.size() * sizeof(Instance2D));
        }
        if (!frame.meshIndices.empty()) {
            BindVertexArray(m_meshVao);
            BindBuffer(ARRAY_BUFFER, m_meshVbo);
            Upload(ARRAY_BUFFER, m_meshVertexCapacity, frame.meshVertices.data(), frame.meshVertices.size() * sizeof(Vertex2D));
            BindBuffer(ELEMENT_ARRAY_BUFFER, m_meshIbo);
            Upload(ELEMENT_ARRAY_BUFFER, m_meshIndexCapacity, frame.meshIndices.data(), frame.meshIndices.size() * sizeof(std::uint32_t));
        }
        m_stats.instances = static_cast<std::uint32_t>(frame.instances.size());
        m_stats.vertices = static_cast<std::uint32_t>(frame.meshVertices.size());

        const Program* bound = nullptr;
        GLuint boundTex[3] = {~0u, ~0u, ~0u};
        int boundBlend = -1, boundView = -1;
        GLuint boundVao = ~0u;
        bool scissorOn = false;
        for (const DrawCommand& cmd : frame.commands) {
            if (cmd.count == 0) { continue; }
            const bool clip = cmd.scissor[2] > cmd.scissor[0];
            if (clip) { // window pixels, origin bottom-left: what glScissor takes
                if (!scissorOn) { Enable(SCISSOR_TEST), scissorOn = true; }
                Scissor(cmd.scissor[0], cmd.scissor[1], std::max(cmd.scissor[2] - cmd.scissor[0], 0), std::max(cmd.scissor[3] - cmd.scissor[1], 0));
            } else if (scissorOn) {
                Disable(SCISSOR_TEST), scissorOn = false;
            }
            const Program* program = cmd.kind == DrawCommand::Kind::Mesh ? &m_meshProgram : &m_shapeProgram;
            if (cmd.kind == DrawCommand::Kind::Instances && cmd.shader.IsValid()) {
                const auto it = m_materials.find(cmd.shader.value);
                if (it == m_materials.end() || !it->second.id) { continue; } // failed to compile: skip
                program = &it->second;
            }
            if (program != bound) {
                UseProgram(program->id);
                bound = program;
                boundView = -1; // uniforms are per program
                if (program->texture0 >= 0) { Uniform1i(program->texture0, 0); }
                if (program->texture1 >= 0) { Uniform1i(program->texture1, 1); }
                if (program->texture2 >= 0) { Uniform1i(program->texture2, 2); }
                if (program->time >= 0) { Uniform1f(program->time, frame.time); }
            }
            if (cmd.view != boundView) {
                const std::uint8_t v = cmd.view < 2 + kMaxViewports2D ? cmd.view : 0;
                UniformMatrix3fv(program->viewProjection, 1, 0, &frame.views[v].m[0][0]);
                if (program->aspect >= 0) { Uniform2f(program->aspect, frame.aspect[v].x, frame.aspect[v].y); }
                boundView = cmd.view;
            }
            const GLuint t0 = Native(cmd.texture0), t1 = Native(cmd.texture1);
            if (t0 != boundTex[0]) { ActiveTexture(TEXTURE0); BindTexture(TEXTURE_2D, t0); boundTex[0] = t0; }
            if (t1 != boundTex[1]) { ActiveTexture(TEXTURE0 + 1); BindTexture(TEXTURE_2D, t1); boundTex[1] = t1; ActiveTexture(TEXTURE0); }
            if (program->texture2 >= 0) {
                const GLuint t2 = Native(cmd.texture2);
                if (t2 != boundTex[2]) { ActiveTexture(TEXTURE0 + 2); BindTexture(TEXTURE_2D, t2); boundTex[2] = t2; ActiveTexture(TEXTURE0); }
            }
            if (static_cast<int>(cmd.blend) != boundBlend) {
                switch (cmd.blend) {
                    case BlendMode::Opaque: Disable(BLEND); break;
                    case BlendMode::Alpha: Enable(BLEND); BlendFunc(SRC_ALPHA, ONE_MINUS_SRC_ALPHA); break;
                    case BlendMode::Additive: Enable(BLEND); BlendFunc(SRC_ALPHA, ONE); break;
                    case BlendMode::Multiply: Enable(BLEND); BlendFunc(DST_COLOR, ONE_MINUS_SRC_ALPHA); break;
                }
                boundBlend = static_cast<int>(cmd.blend);
            }
            if (cmd.kind == DrawCommand::Kind::Instances) {
                if (boundVao != m_instanceVao) { BindVertexArray(m_instanceVao); BindBuffer(ARRAY_BUFFER, m_instanceBuffer); boundVao = m_instanceVao; }
                PointInstances(cmd.first);
                DrawArraysInstanced(TRIANGLES, 0, 6, static_cast<GLsizei>(cmd.count));
            } else {
                if (boundVao != m_meshVao) { BindVertexArray(m_meshVao); boundVao = m_meshVao; }
                DrawElements(TRIANGLES, static_cast<GLsizei>(cmd.count), UNSIGNED_INT,
                             reinterpret_cast<const void*>(static_cast<std::uintptr_t>(cmd.first) * sizeof(std::uint32_t)));
            }
            ++m_stats.drawCalls;
        }
        if (scissorOn) { Disable(SCISSOR_TEST); }
        BindVertexArray(0);
        if (m_vision) { ColorVisionPass(w, h); }
        m_stats.drawCalls += drawCalls3D;
        EndGpuTimer();
        if (frame.capture) { // the back buffer holds the finished frame until the swap: read it now
            gfx::ImageData img;
            img.desc = {std::uint32_t(w), std::uint32_t(h), gfx::Format::RGBA8};
            std::vector<std::uint8_t> bytes(std::size_t(w) * std::size_t(h) * 4);
            PixelStorei(PACK_ALIGNMENT, 1);
            ReadPixels(0, 0, w, h, RGBA, UNSIGNED_BYTE, bytes.data()); // bottom row first, like ImageData
            static const auto decode = [] { // sRGB byte -> linear (EncodePng re-encodes to the same bytes)
                std::array<float, 256> t{};
                for (int i = 0; i < 256; ++i) {
                    const float c = float(i) / 255.0f;
                    t[std::size_t(i)] = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
                }
                return t;
            }();
            img.rgba.resize(bytes.size());
            for (std::size_t i = 0; i < bytes.size(); ++i) { img.rgba[i] = (i % 4 == 3) ? 1.0f : decode[bytes[i]]; }
            frame.capture(std::move(img));
        }
    }

    bool CanCapture() const override { return true; }

    std::vector<std::pair<std::string, double>> TakeTimings() override {
        LockGuard lock(m_timingMutex);
        return std::exchange(m_timings, {});
    }

    // GPU time of the whole frame: GL_TIME_ELAPSED queries in a ring of 4, read when ready (never waits). Missing on
    // WebGL without EXT_disjoint_timer_query_webgl2: then nothing is reported.
    static constexpr GLenum kTimeElapsed = 0x88BF, kQueryResult = 0x8866, kQueryResultAvailable = 0x8867;
    void BeginGpuTimer() {
        if (!GenQueries || !BeginQuery || !EndQuery || !GetQueryObjectiv || !GetQueryObjectui64v) { return; }
        if (!m_queries[0]) { GenQueries(4, m_queries); }
        BeginQuery(kTimeElapsed, m_queries[m_queryFrame % 4]);
    }
    void EndGpuTimer() {
        if (!m_queries[0]) { return; }
        EndQuery(kTimeElapsed);
        ++m_queryFrame;
        while (m_queryRead + 1 < m_queryFrame) { // oldest unread, but never the one just ended
            const GLuint q = m_queries[m_queryRead % 4];
            GLint ready = 0;
            GetQueryObjectiv(q, kQueryResultAvailable, &ready);
            if (!ready && m_queryFrame - m_queryRead < 4) { break; }
            GLuint64 ns = 0;
            if (ready) { GetQueryObjectui64v(q, kQueryResult, &ns); }
            ++m_queryRead;
            if (ready) {
                LockGuard lock(m_timingMutex);
                m_timings.assign(1, {"[gpu] whole frame (GL timer query)", double(ns) / 1e6});
            }
        }
    }

    RenderStats LastStats() const override { return m_stats; }
    std::string TakeError() override {
        LockGuard lock(m_pendingMutex);
        std::string e;
        e.swap(m_error);
        return e;
    }

private:
    struct PendingOp {
        enum class Type : std::uint8_t { CreateTexture, UpdateTexture, DestroyTexture, CreateShader, DestroyShader, CreateMesh, UpdateMesh, DestroyMesh, CreateSplats, DestroySplats } type;
        std::uint32_t id;
        TextureDesc desc;
        std::vector<std::uint8_t> pixels;
        std::string source;
        std::shared_ptr<MeshData> mesh;
        std::shared_ptr<GaussianCloud> splats;
    };

    static std::size_t BytesPerTexel(PixelFormat f) {
        return f == PixelFormat::R8 ? 1 : f == PixelFormat::RGBA16F ? 16 : 4;
    }
    static std::vector<std::uint8_t> CopyPixels(const TextureDesc& desc, const void* pixels) {
        if (!pixels || desc.width <= 0 || desc.height <= 0) { return {}; }
        const std::size_t bytes = desc.format == PixelFormat::NV12 ? Nv12Bytes(desc.width, desc.height)
                                                                   : static_cast<std::size_t>(desc.width) * static_cast<std::size_t>(desc.height) * BytesPerTexel(desc.format);
        const auto* p = static_cast<const std::uint8_t*>(pixels);
        return std::vector<std::uint8_t>(p, p + bytes);
    }

    void ApplyPending() {
        std::vector<PendingOp> ops;
        {
            LockGuard lock(m_pendingMutex);
            ops.swap(m_pending);
        }
        for (PendingOp& op : ops) {
            switch (op.type) {
                case PendingOp::Type::CreateTexture: {
                    TextureObject tex;
                    GenTextures(1, &tex.id);
                    Upload(tex.id, op.desc, op.pixels.empty() ? nullptr : op.pixels.data());
                    if (op.desc.renderTarget && m_has3D) { tex.target = m_scene.CreateTarget(tex.id, op.desc.width, op.desc.height); }
                    m_textures[op.id] = tex;
                    break;
                }
                case PendingOp::Type::UpdateMesh:
                    if (m_has3D && op.mesh) { m_scene.UpdateVertices(op.id, op.mesh->vertices); }
                    break;
                case PendingOp::Type::CreateMesh:
                    if (m_has3D && op.mesh) { m_scene.CreateMesh(op.id, *op.mesh); }
                    break;
                case PendingOp::Type::DestroyMesh:
                    if (m_has3D) { m_scene.DestroyMesh(op.id); }
                    break;
                case PendingOp::Type::CreateSplats:
                    if (m_has3D && op.splats) { m_scene.CreateSplats(op.id, std::move(*op.splats)); }
                    break;
                case PendingOp::Type::DestroySplats:
                    if (m_has3D) { m_scene.DestroySplats(op.id); }
                    break;
                case PendingOp::Type::DestroyTexture: {
                    const auto it = m_textures.find(op.id);
                    if (it != m_textures.end()) {
                        GLScene3D::DestroyTarget(it->second.target);
                        DeleteTextures(1, &it->second.id);
                        m_textures.erase(it);
                    }
                    break;
                }
                case PendingOp::Type::UpdateTexture: {
                    const auto it = m_textures.find(op.id);
                    if (it != m_textures.end()) { Upload(it->second.id, op.desc, op.pixels.empty() ? nullptr : op.pixels.data()); }
                    break;
                }

                case PendingOp::Type::CreateShader:
                    m_materials[op.id] = Link(kInstanceVertex, std::string(kFragmentPrologue) + op.source + kFragmentEpilogue);
                    break;
                case PendingOp::Type::DestroyShader: {
                    const auto it = m_materials.find(op.id);
                    if (it != m_materials.end()) {
                        if (it->second.id) { DeleteProgram(it->second.id); }
                        m_materials.erase(it);
                    }
                    break;
                }
            }
        }
    }

    /// NV12 to sRGB-encoded RGBA8 (nearest chroma; the fallback path).
    static void Nv12ToRgba8(const std::uint8_t* src, const TextureDesc& d, std::uint8_t* out) {
        const int w = d.width, h = d.height, pairs = (w + 1) / 2;
        const float ys = d.videoFullRange ? 1.0f : 255.0f / 219.0f, yo = d.videoFullRange ? 0.0f : 16.0f, cs = d.videoFullRange ? 1.0f : 255.0f / 224.0f;
        const float rCr = d.videoBt709 ? 1.5748f : 1.402f, gCb = d.videoBt709 ? -0.187324f : -0.344136f, gCr = d.videoBt709 ? -0.468124f : -0.714136f,
                    bCb = d.videoBt709 ? 1.8556f : 1.772f;
        const std::uint8_t* uv = src + std::size_t(w) * h;
        auto byte = [](float v) { return std::uint8_t(std::clamp(v, 0.0f, 255.0f) + 0.5f); };
        for (int y = 0; y < h; ++y) {
            const std::uint8_t* c = uv + std::size_t(y / 2) * pairs * 2;
            for (int x = 0; x < w; ++x) {
                const float Y = (float(src[std::size_t(y) * w + x]) - yo) * ys, cb = (float(c[(x / 2) * 2]) - 128.0f) * cs, cr = (float(c[(x / 2) * 2 + 1]) - 128.0f) * cs;
                std::uint8_t* o = out + (std::size_t(y) * w + x) * 4;
                o[0] = byte(Y + cr * rCr), o[1] = byte(Y + cb * gCb + cr * gCr), o[2] = byte(Y + cb * bCb), o[3] = 255;
            }
        }
    }

    /// NV12 -> RGBA8 (sRGB-encoded, as the CPU path) in a draw: the luma plane as R8, the chroma as RG8, one
    /// full-screen triangle into `id` through a framebuffer. GL state touched here is put back. False: not available.
    bool Nv12OnGpu(GLuint id, const TextureDesc& d, const std::uint8_t* src) {
        if (m_nv12Failed) { return false; }
        if (!m_nv12Program.id) {
            const std::string vs = "out vec2 uv;\nvoid main() { vec2 p = vec2(float((gl_VertexID & 1) << 2), float((gl_VertexID & 2) << 1)) - 1.0;\n"
                                              "    uv = p * 0.5 + 0.5; gl_Position = vec4(p, 0.0, 1.0); }\n";
            const std::string fs = "in vec2 uv;\nout vec4 colour;\nuniform sampler2D lumaPlane;\nuniform sampler2D chromaPlane;\n"
                                              "uniform vec4 levels; // y scale, y offset, chroma scale, 0\nuniform vec4 matrix; // r from cr, g from cb, g from cr, b from cb\n"
                                              "void main() {\n    float y = (texture(lumaPlane, uv).r * 255.0 - levels.y) * levels.x;\n"
                                              "    vec2 c = (texture(chromaPlane, uv).rg * 255.0 - 128.0) * levels.z;\n"
                                              "    colour = vec4(clamp(vec3(y + c.y * matrix.x, y + c.x * matrix.y + c.y * matrix.z, y + c.x * matrix.w) / 255.0, 0.0, 1.0), 1.0);\n}\n";
            m_nv12Program = Link(vs, fs);
            if (!m_nv12Program.id) { m_nv12Failed = true; return false; }
            GenTextures(2, m_nv12Planes);
            GenFramebuffers(1, &m_nv12Fbo);
            GenVertexArrays(1, &m_nv12Vao);
        }
        const int w = d.width, h = d.height, cw = (w + 1) / 2, ch = (h + 1) / 2;
        GLint fbo = 0, viewport[4] = {}, program = 0, vao = 0, active = 0, bound[2] = {};
        GetIntegerv(FRAMEBUFFER_BINDING, &fbo), GetIntegerv(VIEWPORT, viewport), GetIntegerv(CURRENT_PROGRAM, &program);
        GetIntegerv(VERTEX_ARRAY_BINDING, &vao), GetIntegerv(ACTIVE_TEXTURE, &active);
        const GLenum caps[] = {BLEND, SCISSOR_TEST, DEPTH_TEST, CULL_FACE};
        GLboolean enabled[4];
        for (int i = 0; i < 4; ++i) { enabled[i] = IsEnabled(caps[i]); Disable(caps[i]); }
        for (int unit = 0; unit < 2; ++unit) {
            ActiveTexture(TEXTURE0 + GLenum(unit));
            GetIntegerv(TEXTURE_BINDING_2D, &bound[unit]);
            BindTexture(TEXTURE_2D, m_nv12Planes[unit]);
            PixelStorei(UNPACK_ALIGNMENT, 1);
            if (unit == 0) {
                TexImage2D(TEXTURE_2D, 0, static_cast<GLint>(R8), w, h, 0, RED, UNSIGNED_BYTE, src);
            } else {
                TexImage2D(TEXTURE_2D, 0, static_cast<GLint>(RG8), cw, ch, 0, RG, UNSIGNED_BYTE, src + std::size_t(w) * h);
            }
            TexParameteri(TEXTURE_2D, TEXTURE_MIN_FILTER, static_cast<GLint>(unit == 0 ? NEAREST : LINEAR)); // (chroma: bilinear)
            TexParameteri(TEXTURE_2D, TEXTURE_MAG_FILTER, static_cast<GLint>(unit == 0 ? NEAREST : LINEAR));
            TexParameteri(TEXTURE_2D, TEXTURE_WRAP_S, static_cast<GLint>(CLAMP_TO_EDGE));
            TexParameteri(TEXTURE_2D, TEXTURE_WRAP_T, static_cast<GLint>(CLAMP_TO_EDGE));
        }
        ActiveTexture(TEXTURE0 + 2);
        GLint bound2 = 0;
        GetIntegerv(TEXTURE_BINDING_2D, &bound2);
        BindTexture(TEXTURE_2D, id);
        TexImage2D(TEXTURE_2D, 0, static_cast<GLint>(RGBA8), w, h, 0, RGBA, UNSIGNED_BYTE, nullptr);
        BindTexture(TEXTURE_2D, static_cast<GLuint>(bound2));
        BindFramebuffer(FRAMEBUFFER, m_nv12Fbo);
        FramebufferTexture2D(FRAMEBUFFER, COLOR_ATTACHMENT0, TEXTURE_2D, id, 0);
        const bool complete = CheckFramebufferStatus(FRAMEBUFFER) == FRAMEBUFFER_COMPLETE;
        if (complete) {
            Viewport(0, 0, w, h);
            UseProgram(m_nv12Program.id);
            Uniform1i(GetUniformLocation(m_nv12Program.id, "lumaPlane"), 0);
            Uniform1i(GetUniformLocation(m_nv12Program.id, "chromaPlane"), 1);
            const bool full = d.videoFullRange, hd = d.videoBt709;
            Uniform4f(GetUniformLocation(m_nv12Program.id, "levels"), full ? 1.0f : 255.0f / 219.0f, full ? 0.0f : 16.0f, full ? 1.0f : 255.0f / 224.0f, 0.0f);
            Uniform4f(GetUniformLocation(m_nv12Program.id, "matrix"), hd ? 1.5748f : 1.402f, hd ? -0.187324f : -0.344136f, hd ? -0.468124f : -0.714136f, hd ? 1.8556f : 1.772f);
            BindVertexArray(m_nv12Vao);
            DrawArraysInstanced(TRIANGLES, 0, 3, 1);
        }
        FramebufferTexture2D(FRAMEBUFFER, COLOR_ATTACHMENT0, TEXTURE_2D, 0, 0);
        BindFramebuffer(FRAMEBUFFER, static_cast<GLuint>(fbo));
        Viewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        UseProgram(static_cast<GLuint>(program));
        BindVertexArray(static_cast<GLuint>(vao));
        for (int unit = 0; unit < 2; ++unit) { ActiveTexture(TEXTURE0 + GLenum(unit)), BindTexture(TEXTURE_2D, static_cast<GLuint>(bound[unit])); }
        ActiveTexture(static_cast<GLenum>(active));
        for (int i = 0; i < 4; ++i) { if (enabled[i]) { Enable(caps[i]); } }
        if (!complete) { m_nv12Failed = true; }
        return complete;
    }

    void Upload(GLuint id, const TextureDesc& desc, const void* pixels) {
        BindTexture(TEXTURE_2D, id);
        PixelStorei(UNPACK_ALIGNMENT, 1);
        switch (desc.format) {
            case PixelFormat::R8:
                TexImage2D(TEXTURE_2D, 0, static_cast<GLint>(R8), desc.width, desc.height, 0, RED, UNSIGNED_BYTE, pixels);
                break;
            case PixelFormat::RGBA16F:
                TexImage2D(TEXTURE_2D, 0, static_cast<GLint>(RGBA16F), desc.width, desc.height, 0, RGBA, FLOAT, pixels);
                break;
            case PixelFormat::RGBA8:
                TexImage2D(TEXTURE_2D, 0, static_cast<GLint>(RGBA8), desc.width, desc.height, 0, RGBA, UNSIGNED_BYTE, pixels);
                break;
            case PixelFormat::NV12: { // the planes go up as they are (1.5 bytes a pixel); a draw makes the colour (CPU fallback)
                if (pixels && Nv12OnGpu(id, desc, static_cast<const std::uint8_t*>(pixels))) { BindTexture(TEXTURE_2D, id); break; }
                std::vector<std::uint8_t> rgba(std::size_t(desc.width) * std::size_t(desc.height) * 4);
                if (pixels) { Nv12ToRgba8(static_cast<const std::uint8_t*>(pixels), desc, rgba.data()); }
                BindTexture(TEXTURE_2D, id);
                TexImage2D(TEXTURE_2D, 0, static_cast<GLint>(RGBA8), desc.width, desc.height, 0, RGBA, UNSIGNED_BYTE, rgba.data());
                break;
            }
        }
        const GLint filter = desc.filter == TextureFilter::Linear ? static_cast<GLint>(LINEAR) : static_cast<GLint>(NEAREST);
        const GLint wrap = desc.wrap == TextureWrap::Repeat ? static_cast<GLint>(REPEAT) : static_cast<GLint>(CLAMP_TO_EDGE);
        const bool mips = desc.mipmaps && desc.format == PixelFormat::RGBA8 && pixels;
        if (mips) { GenerateMipmap(TEXTURE_2D); }
        TexParameteri(TEXTURE_2D, TEXTURE_MIN_FILTER, mips ? static_cast<GLint>(LINEAR_MIPMAP_LINEAR) : filter);
        TexParameteri(TEXTURE_2D, TEXTURE_MAG_FILTER, filter);
        TexParameteri(TEXTURE_2D, TEXTURE_WRAP_S, wrap);
        TexParameteri(TEXTURE_2D, TEXTURE_WRAP_T, wrap);
    }

    /// Uploads `bytes` into the bound buffer, keeping its storage size constant between frames.
    void Upload(GLenum target, std::size_t& capacity, const void* data, std::size_t bytes) {
        if (bytes > capacity) {
            capacity = std::max<std::size_t>(64 * 1024, std::bit_ceil(bytes));
        }
        BufferData(target, static_cast<GLsizeiptr>(capacity), nullptr, STREAM_DRAW); // orphan, same size each frame
        BufferSubData(target, 0, static_cast<GLsizeiptr>(bytes), data);
    }

    GLuint Native(TextureId id) const {
        const auto it = m_textures.find(id.value);
        return it == m_textures.end() ? 0 : it->second.id;
    }

    /// Points the 5 instance attributes at instance `first` of the bound instance buffer.
    void PointInstances(std::uint32_t first) {
        const auto base = static_cast<std::uintptr_t>(first) * sizeof(Instance2D);
        auto at = [&](std::size_t offset) { return reinterpret_cast<const void*>(base + offset); };
        constexpr GLsizei stride = sizeof(Instance2D);
        VertexAttribPointer(0, 4, FLOAT, 0, stride, at(offsetof(Instance2D, center)));
        VertexAttribPointer(1, 2, FLOAT, 0, stride, at(offsetof(Instance2D, rotation)));
        VertexAttribPointer(2, 4, UNSIGNED_BYTE, 1, stride, at(offsetof(Instance2D, color)));
        VertexAttribPointer(3, 4, FLOAT, 0, stride, at(offsetof(Instance2D, uv)));
        VertexAttribPointer(4, 4, FLOAT, 0, stride, at(offsetof(Instance2D, params)));
    }

    void SetError(const std::string& message) {
        LockGuard lock(m_pendingMutex);
        if (!m_error.empty()) { m_error += '\n'; }
        m_error += message;
    }

    /// The colour-vision filter over the finished frame (3D, 2D, UI): the back buffer is copied to a texture and drawn
    /// back through the matrix, in linear light. (Needs glCopyTexSubImage2D; skipped where it is missing.)
    void ColorVisionPass(int w, int h) {
        if (!gl::CopyTexSubImage2D || w <= 0 || h <= 0) { return; }
        if (!m_visionProgram.id) {
            static const char* kVertex = "out vec2 vUv;\nvoid main() { vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
                                         "  vUv = p; gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";
            static const char* kFragment = "in vec2 vUv;\nout vec4 oColor;\nuniform sampler2D uTexture0;\nuniform mat3 uViewProjection;\n"
                "vec3 toLinear(vec3 c) { return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c)); }\n"
                "vec3 toSrgb(vec3 l) { l = clamp(l, 0.0, 1.0); return mix(l * 12.92, 1.055 * pow(l, vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), l)); }\n"
                "void main() { vec4 c = texture(uTexture0, vUv); oColor = vec4(toSrgb(uViewProjection * toLinear(c.rgb)), 1.0); }\n";
            m_visionProgram = Link(kVertex, kFragment); // (the matrix travels in the shared uViewProjection slot)
            if (!m_visionProgram.id) { m_vision = false; return; }
            GenVertexArrays(1, &m_visionVao);
        }
        if (!m_visionTexture || m_visionSize[0] != w || m_visionSize[1] != h) {
            if (!m_visionTexture) { GenTextures(1, &m_visionTexture); }
            BindTexture(TEXTURE_2D, m_visionTexture);
            TexImage2D(TEXTURE_2D, 0, RGBA8, w, h, 0, RGBA, UNSIGNED_BYTE, nullptr);
            TexParameteri(TEXTURE_2D, TEXTURE_MIN_FILTER, NEAREST), TexParameteri(TEXTURE_2D, TEXTURE_MAG_FILTER, NEAREST);
            TexParameteri(TEXTURE_2D, TEXTURE_WRAP_S, CLAMP_TO_EDGE), TexParameteri(TEXTURE_2D, TEXTURE_WRAP_T, CLAMP_TO_EDGE);
            m_visionSize[0] = w, m_visionSize[1] = h;
        }
        ActiveTexture(TEXTURE0);
        BindTexture(TEXTURE_2D, m_visionTexture);
        gl::CopyTexSubImage2D(TEXTURE_2D, 0, 0, 0, 0, 0, w, h);
        Disable(BLEND);
        UseProgram(m_visionProgram.id);
        Uniform1i(m_visionProgram.texture0, 0);
        const auto& m = m_visionMatrix; // row-major -> GL's column-major
        const float cols[9] = {m[0], m[3], m[6], m[1], m[4], m[7], m[2], m[5], m[8]};
        UniformMatrix3fv(m_visionProgram.viewProjection, 1, 0, cols);
        BindVertexArray(m_visionVao);
        DrawArraysInstanced(TRIANGLES, 0, 3, 1);
        BindVertexArray(0);
        Enable(BLEND);
    }

    std::string Header() const {
        return m_api == GraphicsApi::OpenGL33 ? "#version 330 core\n" : "#version 300 es\nprecision highp float;\n";
    }

    GLuint Compile(GLenum type, const std::string& body) {
        const std::string source = Header() + body;
        const GLuint shader = gl::CreateShader(type);
        const char* src = source.c_str();
        ShaderSource(shader, 1, &src, nullptr);
        CompileShader(shader);
        GLint ok = 0;
        GetShaderiv(shader, COMPILE_STATUS, &ok);
        if (!ok) {
            char log[1024] = {};
            GetShaderInfoLog(shader, sizeof(log), nullptr, log);
            SetError(log);
            DeleteShader(shader);
            return 0;
        }
        return shader;
    }

    Program Link(const std::string& vertex, const std::string& fragment) {
        Program p;
        const GLuint vs = Compile(VERTEX_SHADER, vertex);
        const GLuint fs = Compile(FRAGMENT_SHADER, fragment);
        if (!vs || !fs) {
            if (vs) { DeleteShader(vs); }
            if (fs) { DeleteShader(fs); }
            return p;
        }
        p.id = gl::CreateProgram();
        AttachShader(p.id, vs);
        AttachShader(p.id, fs);
        LinkProgram(p.id);
        DeleteShader(vs);
        DeleteShader(fs);
        GLint ok = 0;
        GetProgramiv(p.id, LINK_STATUS, &ok);
        if (!ok) {
            char log[1024] = {};
            GetProgramInfoLog(p.id, sizeof(log), nullptr, log);
            SetError(log);
            DeleteProgram(p.id);
            return {};
        }
        // Uniform locations are looked up once (the Web shim allocates a handle per lookup).
        p.viewProjection = GetUniformLocation(p.id, "uViewProjection");
        p.aspect = GetUniformLocation(p.id, "uAspect");
        p.time = GetUniformLocation(p.id, "uTime");
        p.texture0 = GetUniformLocation(p.id, "uTexture0");
        p.texture1 = GetUniformLocation(p.id, "uTexture1");
        p.texture2 = GetUniformLocation(p.id, "uTexture2");
        return p;
    }

    GraphicsApi m_api = GraphicsApi::OpenGL33;
    bool m_vision = false;
    access::Matrix3 m_visionMatrix{};
    Program m_visionProgram;
    GLuint m_visionVao = 0, m_visionTexture = 0;
    int m_visionSize[2] = {0, 0};
    GLuint m_instanceVao = 0, m_instanceBuffer = 0, m_meshVao = 0, m_meshVbo = 0, m_meshIbo = 0;
    std::size_t m_instanceCapacity = 0, m_meshVertexCapacity = 0, m_meshIndexCapacity = 0; ///< bytes, grow-only
    Program m_shapeProgram, m_meshProgram;
    Program m_nv12Program;                     ///< NV12 -> RGBA8 conversion (Nv12OnGpu)
    GLuint m_nv12Planes[2] = {}, m_nv12Fbo = 0, m_nv12Vao = 0;
    bool m_nv12Failed = false;                 ///< the conversion pass cannot run here: the CPU path from now on
    GLScene3D m_scene;
    bool m_has3D = false;
    std::unordered_map<std::uint32_t, TextureObject> m_textures;
    std::unordered_map<std::uint32_t, Program> m_materials;
    SpinLock m_pendingMutex;
    GLuint m_queries[4] = {};
    std::uint64_t m_queryFrame = 0, m_queryRead = 0;
    SpinLock m_timingMutex;
    std::vector<std::pair<std::string, double>> m_timings;
    std::string m_description;

public:
    std::string Description() const override { return m_description; }

private:
    std::vector<PendingOp> m_pending;
    std::uint32_t m_nextId = 0;
    RenderStats m_stats{};
    std::string m_error;
};

} // namespace

std::unique_ptr<IRenderDevice> CreateGlRenderDevice() { return std::make_unique<GLRenderDevice>(); }

} // namespace macro
