#pragma once
// OpenGL 3.3 / WebGL 2 renderer for 3D views (Render3D.hpp): meshes in GPU buffers, one forward pass with
// metallic-roughness shading, hemisphere ambient, up to 8 lights and a PCF shadow map for the sun.
#include <span>
#include <functional>
#include <string>
#include <unordered_map>

#include "GLLoader.hpp"
#include "GLSplats.hpp"
#include "macro/core/PlatformEvents.hpp"
#include "macro/core/render/RenderTypes.hpp"

namespace macro::gl {

class GLScene3D {
public:
    struct Target { GLuint framebuffer = 0, color = 0, depth = 0; int width = 0, height = 0; };
    using TextureLookup = std::function<GLuint(TextureId)>;

    bool Initialize(GraphicsApi api);
    void Shutdown();
    const std::string& Error() const { return m_error; }

    void CreateMesh(std::uint32_t id, const MeshData& mesh);

    void UpdateVertices(std::uint32_t id, std::span<const Vertex3D> vertices);
    void DestroyMesh(std::uint32_t id);
    void CreateSplats(std::uint32_t id, GaussianCloud&& cloud) { m_splats.Create(id, std::move(cloud)); }
    void DestroySplats(std::uint32_t id) { m_splats.Destroy(id); }
    void SetJobSystem(IJobSystem* jobs) { m_splats.SetJobSystem(jobs); }
    /// Makes `color` (an RGBA8 texture already sized) renderable with its own depth buffer.
    Target CreateTarget(GLuint color, int width, int height);
    static void DestroyTarget(Target& target);

    /// Renders a view into its target. Leaves the 2D pipeline's state as it expects (default framebuffer bound,
    /// no depth test, no culling, alpha blending on).
    void Render(const View3D& view, const Target& target, const TextureLookup& texture, int windowWidth, int windowHeight);
    std::uint32_t DrawCalls() const { return m_drawCalls; }

private:
    struct Mesh { GLuint vao = 0, vbo = 0, ibo = 0; GLsizei indices = 0; std::size_t vertexCount = 0; GLenum mode = 0x0004; };
    struct Program {
        GLuint id = 0;
        GLint model = -1, viewProjection = -1, joints = -1, skinned = -1, shadowMatrix = -1;
        GLint baseColor = -1, emissive = -1, material = -1, flags = -1, flags2 = -1;
        GLint cameraPos = -1, ambientSky = -1, ambientGround = -1, lightCount = -1, lightPos = -1, lightDir = -1, lightColor = -1, lightCone = -1;
        GLint shadowParams = -1;
        GLint envSh = -1, envParams = -1, envBlend = -1, inverseViewProjection = -1;
        GLint samplers[6] = {-1, -1, -1, -1, -1, -1};
    };
    GLuint Compile(GLenum type, const std::string& source);
    Program Link(const std::string& vertex, const std::string& fragment);
    void EnsureShadowMap(int size);
    void DrawMesh(const Program& p, const Draw3D& d, const View3D& view, const TextureLookup& texture, bool shading);

    GraphicsApi m_api = GraphicsApi::OpenGL33;
    std::string m_error;
    Program m_lit, m_depth, m_splatProgram, m_sky;
    // render scale: the view drawn into m_low, then upscaled (bilinear + sharpen) into the real target
    Target m_low{};
    Program m_upscale;
    GLint m_upscaleTexel = -1, m_upscaleSource = -1;
    GLuint m_skyVao = 0;
    GLSplats m_splats;
    std::unordered_map<std::uint32_t, Mesh> m_meshes;
    GLuint m_shadowFbo = 0, m_shadowTexture = 0, m_white = 0, m_flatNormal = 0;
    GLuint m_jointTexture = 0; ///< > 64 joints in a draw (RGBA32F, 3 texels per joint)
    int m_shadowSize = 0;
    std::uint32_t m_drawCalls = 0;
};

} // namespace macro::gl
