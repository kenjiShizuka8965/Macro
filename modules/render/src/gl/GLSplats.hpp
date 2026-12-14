#pragma once
// Gaussian splats on OpenGL 3.3 / WebGL 2 (part of GLScene3D). Per cloud: the splats' centres, 3D covariances,
// opacities and colours in an RGBA32F data texture (4 texels each), spherical harmonics in an RGBA16F texture, and
// a per-instance index buffer holding the back-to-front order. Each splat is an instanced quad: the vertex shader
// projects the covariance to a 2D ellipse (EWA splatting, Zwicker et al. 2001; as in the 3DGS reference renderer),
// evaluates the view-dependent colour and culls; the fragment shader applies the Gaussian falloff with premultiplied
// alpha. Sorting: a CPU counting sort (SortSplatsBackToFront), redone only when the camera moved or turned enough
// relative to the cloud, so the two eyes of a VR frame share one sort. With a job system that has workers the sort
// runs on a worker (double-buffered order): the cloud keeps drawing with the previous order until the new one is
// ready, so the render thread never waits on it. The first sort of a cloud is done in place.

#include <atomic>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include "GLLoader.hpp"
#include "macro/core/render/RenderTypes3D.hpp"
#include "macro/core/JobSystem.hpp"
#include "macro/core/render/Splats.hpp"

namespace macro::gl {

extern const char* const kSplatVertex;
extern const char* const kSplatFragment;

class GLSplats {
public:
    /// `program`: kSplatVertex + kSplatFragment linked by GLScene3D.
    void SetProgram(GLuint program);
    /// Sorts on `jobs` when it has workers (null or inline = on the render thread).
    void SetJobSystem(IJobSystem* jobs) { m_jobs = jobs; }
    void Create(std::uint32_t id, GaussianCloud&& cloud);
    void Destroy(std::uint32_t id);
    void Shutdown();
    /// Draws the view's clouds into the bound target (meshes already drawn, depth buffer filled). `toGl` is
    /// GLScene3D's clip-space fix-up (depth range, flip).
    void Render(const View3D& view, const Mat4& toGl);
    std::uint32_t Sorts() const { return m_sorts; }

private:
    struct SortJob { // a sort running on a worker; heap-held so the cloud stays movable
        std::vector<Vec3>* positions = nullptr;
        Mat4 modelView{}, projection{};
        Vec3 from{}, dir{};
        std::vector<std::uint32_t> order;
        std::vector<float> orderF;
        JobHandle handle{};
        std::atomic<bool> done{false};
        bool running = false;
    };
    struct Cloud {
        GLuint vao = 0, order = 0, data = 0, sh = 0;
        std::uint32_t count = 0, drawCount = 0; // drawCount: splats in view, from the last sort
        int dataWidth = 0, shWidth = 0, shTexels = 0, shDegree = 0;
        std::vector<Vec3> positions; // for sorting
        Vec3 center{};
        float radius = 0;
        std::vector<std::uint32_t> sorted;
        std::vector<float> sortedF; // the order as floats (an instanced float attribute: exact to 2^24 splats)
        Vec3 sortedFrom{1e30f, 1e30f, 1e30f}, sortedDir{};
        std::unique_ptr<SortJob> job = std::make_unique<SortJob>();
    };
    void SortIfNeeded(Cloud& c, const Mat4& modelView, const Mat4& projection);
    void Upload(Cloud& c, const std::vector<float>& order);
    void FinishJob(Cloud& c, bool wait);
    static void RunSort(void* job);

    GLuint m_program = 0;
    GLint m_uModel = -1, m_uView = -1, m_uProjection = -1, m_uToGl = -1, m_uViewport = -1, m_uCamera = -1, m_uOpacity = -1;
    GLint m_uData = -1, m_uSh = -1, m_uDataWidth = -1, m_uShWidth = -1, m_uShTexels = -1, m_uShDegree = -1;
    std::unordered_map<std::uint32_t, Cloud> m_clouds;
    std::uint32_t m_sorts = 0;
    IJobSystem* m_jobs = nullptr;
};

} // namespace macro::gl
