// OpenGL 3.3 core / OpenGL ES 3.0 / WebGL2 implementation of IRenderDevice.
#include <string>
#include <unordered_map>
#include "GLLoader.hpp"
#include "macro/render/IRenderDevice.hpp"

namespace macro {
namespace {

using namespace gl;

class GLRenderDevice final : public IRenderDevice {
public:
    bool Initialize(IGraphicsContext& context) override {
        m_api = context.Api();
        context.MakeCurrent();
        const char* missing = nullptr;
        if (!LoadFunctions(context, &missing)) {
            m_error = std::string("missing GL entry point ") + (missing ? missing : "?");
            return false;
        }
        GenVertexArrays(1, &m_vao);
        GenBuffers(1, &m_vbo);
        GenBuffers(1, &m_ibo);
        BindVertexArray(m_vao);
        BindBuffer(ARRAY_BUFFER, m_vbo);
        BindBuffer(ELEMENT_ARRAY_BUFFER, m_ibo);
        VertexAttribPointer(0, 2, FLOAT, 0, sizeof(Vertex2D), reinterpret_cast<const void*>(offsetof(Vertex2D, position)));
        VertexAttribPointer(1, 2, FLOAT, 0, sizeof(Vertex2D), reinterpret_cast<const void*>(offsetof(Vertex2D, uv)));
        VertexAttribPointer(2, 4, UNSIGNED_BYTE, 1, sizeof(Vertex2D), reinterpret_cast<const void*>(offsetof(Vertex2D, color)));
        EnableVertexAttribArray(0);
        EnableVertexAttribArray(1);
        EnableVertexAttribArray(2);
        Disable(DEPTH_TEST);
        Disable(CULL_FACE);
        return true;
    }

    void Shutdown() override {
        for (auto& [id, tex] : m_textures) { DeleteTextures(1, &tex); }
        for (auto& [id, prog] : m_programs) { DeleteProgram(prog.program); }
        m_textures.clear();
        m_programs.clear();
        if (m_vbo) { DeleteBuffers(1, &m_vbo); DeleteBuffers(1, &m_ibo); DeleteVertexArrays(1, &m_vao); }
        m_vbo = m_ibo = m_vao = 0;
    }

    GraphicsApi Api() const override { return m_api; }

    TextureId CreateTexture(const TextureDesc& desc, const void* pixels) override {
        GLuint tex = 0;
        GenTextures(1, &tex);
        const TextureId id{m_nextId++};
        m_textures[id.value] = tex;
        UpdateTexture(id, desc, pixels);
        return id;
    }

    void UpdateTexture(TextureId id, const TextureDesc& desc, const void* pixels) override {
        auto it = m_textures.find(id.value);
        if (it == m_textures.end()) { return; }
        BindTexture(TEXTURE_2D, it->second);
        PixelStorei(UNPACK_ALIGNMENT, 1);
        const bool single = desc.format == PixelFormat::R8;
        TexImage2D(TEXTURE_2D, 0, single ? static_cast<GLint>(R8) : static_cast<GLint>(RGBA8), desc.width, desc.height, 0,
                   single ? RED : RGBA, UNSIGNED_BYTE, pixels);
        const GLint filter = desc.filter == TextureFilter::Nearest ? NEAREST : LINEAR;
        const GLint wrap = desc.wrap == TextureWrap::Repeat ? REPEAT : CLAMP_TO_EDGE;
        TexParameteri(TEXTURE_2D, TEXTURE_MIN_FILTER, filter);
        TexParameteri(TEXTURE_2D, TEXTURE_MAG_FILTER, filter);
        TexParameteri(TEXTURE_2D, TEXTURE_WRAP_S, wrap);
        TexParameteri(TEXTURE_2D, TEXTURE_WRAP_T, wrap);
    }

    void DestroyTexture(TextureId id) override {
        if (auto it = m_textures.find(id.value); it != m_textures.end()) {
            DeleteTextures(1, &it->second);
            m_textures.erase(it);
        }
    }

    ShaderId CreateShader(const ShaderDesc& desc) override {
        const bool es = m_api == GraphicsApi::OpenGLES3 || m_api == GraphicsApi::WebGL2;
        const std::string header = es ? "#version 300 es\nprecision mediump float;\n" : "#version 330 core\n";
        const GLuint vs = Compile(VERTEX_SHADER, header + desc.glslVertex);
        const GLuint fs = Compile(FRAGMENT_SHADER, header + desc.glslFragment);
        if (!vs || !fs) { return {}; }
        const GLuint program = CreateProgram();
        AttachShader(program, vs);
        AttachShader(program, fs);
        BindAttribLocation(program, 0, "aPosition");
        BindAttribLocation(program, 1, "aUv");
        BindAttribLocation(program, 2, "aColor");
        LinkProgram(program);
        DeleteShader(vs);
        DeleteShader(fs);
        GLint ok = 0;
        GetProgramiv(program, LINK_STATUS, &ok);
        if (!ok) {
            char log[1024]{};
            GetProgramInfoLog(program, sizeof(log), nullptr, log);
            m_error = log;
            DeleteProgram(program);
            return {};
        }
        const ShaderId id{m_nextId++};
        m_programs[id.value] = Program{program, GetUniformLocation(program, "uViewProjection"), GetUniformLocation(program, "uTexture")};
        return id;
    }

    void DestroyShader(ShaderId id) override {
        if (auto it = m_programs.find(id.value); it != m_programs.end()) {
            DeleteProgram(it->second.program);
            m_programs.erase(it);
        }
    }

    void BeginFrame(Vec2 framebufferSize, Color clear) override {
        Viewport(0, 0, static_cast<GLsizei>(framebufferSize.x), static_cast<GLsizei>(framebufferSize.y));
        ClearColor(clear.r, clear.g, clear.b, clear.a);
        Clear(COLOR_BUFFER_BIT);
        BindVertexArray(m_vao);
    }

    void SetViewport(const Rect& pixels) override {
        const Vec2 size = pixels.Size();
        Viewport(static_cast<GLint>(pixels.min.x), static_cast<GLint>(pixels.min.y), static_cast<GLsizei>(size.x), static_cast<GLsizei>(size.y));
    }

    void DrawIndexed(ShaderId shader, TextureId texture, BlendMode blend, const Mat3& viewProjection,
                     std::span<const Vertex2D> vertices, std::span<const std::uint32_t> indices) override {
        auto prog = m_programs.find(shader.value);
        auto tex = m_textures.find(texture.value);
        if (prog == m_programs.end() || tex == m_textures.end() || indices.empty()) { return; }
        switch (blend) {
            case BlendMode::Opaque: Disable(BLEND); break;
            case BlendMode::Alpha: Enable(BLEND); BlendFunc(SRC_ALPHA, ONE_MINUS_SRC_ALPHA); break;
            case BlendMode::Additive: Enable(BLEND); BlendFunc(SRC_ALPHA, ONE); break;
        }
        UseProgram(prog->second.program);
        UniformMatrix3fv(prog->second.viewProjection, 1, 0, viewProjection.Data());
        Uniform1i(prog->second.texture, 0);
        ActiveTexture(TEXTURE0);
        BindTexture(TEXTURE_2D, tex->second);
        BindVertexArray(m_vao);
        BindBuffer(ARRAY_BUFFER, m_vbo);
        BufferData(ARRAY_BUFFER, static_cast<GLsizeiptr>(vertices.size_bytes()), vertices.data(), STREAM_DRAW);
        BindBuffer(ELEMENT_ARRAY_BUFFER, m_ibo);
        BufferData(ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(indices.size_bytes()), indices.data(), STREAM_DRAW);
        DrawElements(TRIANGLES, static_cast<GLsizei>(indices.size()), UNSIGNED_INT, nullptr);
    }

    void EndFrame() override {}

private:
    GLuint Compile(GLenum stage, const std::string& source) {
        const GLuint shader = gl::CreateShader(stage);
        const char* src = source.c_str();
        ShaderSource(shader, 1, &src, nullptr);
        CompileShader(shader);
        GLint ok = 0;
        GetShaderiv(shader, COMPILE_STATUS, &ok);
        if (!ok) {
            char log[1024]{};
            GetShaderInfoLog(shader, sizeof(log), nullptr, log);
            m_error = log;
            DeleteShader(shader);
            return 0;
        }
        return shader;
    }

    struct Program { GLuint program; GLint viewProjection; GLint texture; };
    GraphicsApi m_api = GraphicsApi::OpenGL33;
    GLuint m_vao = 0, m_vbo = 0, m_ibo = 0;
    std::unordered_map<std::uint32_t, GLuint> m_textures;
    std::unordered_map<std::uint32_t, Program> m_programs;
    std::uint32_t m_nextId = 1;
    std::string m_error;
};

} // namespace

std::unique_ptr<IRenderDevice> CreateRenderDevice(GraphicsApi api) {
    switch (api) {
        case GraphicsApi::OpenGL33:
        case GraphicsApi::OpenGLES3:
        case GraphicsApi::WebGL2: return std::make_unique<GLRenderDevice>();
        case GraphicsApi::None: return std::make_unique<NullRenderDevice>();
        default: return nullptr; // Vulkan / Metal / D3D / WebGPU devices would plug in here
    }
}

} // namespace macro
