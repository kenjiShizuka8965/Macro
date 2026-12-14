#include "GLSplats.hpp"

#include <algorithm>
#include <cmath>

namespace macro::gl {

// GLSL bodies (GLScene3D::Compile adds the #version line for GL 3.3 or WebGL 2).
const char* const kSplatVertex = R"(
layout(location = 0) in float aIndex;
uniform mat4 uModel, uView, uProjection, uToGl;
uniform vec2 uViewport;
uniform vec3 uCamera;       // camera position in cloud space
uniform float uOpacity;
uniform highp sampler2D uData;
uniform highp sampler2D uSh;
uniform int uDataWidth, uShWidth, uShTexels, uShDegree;
out vec4 vColor;
out vec2 vPos;

vec4 fetchData(int i) { return texelFetch(uData, ivec2(i % uDataWidth, i / uDataWidth), 0); }
vec4 fetchSh(int i) { return texelFetch(uSh, ivec2(i % uShWidth, i / uShWidth), 0); }

vec3 shColor(int splat, vec3 base, vec3 d) {
    if (uShDegree == 0) { return base; }
    vec4 t[12];
    int first = splat * uShTexels;
    for (int i = 0; i < 12; ++i) { if (i < uShTexels) { t[i] = fetchSh(first + i); } }
    float f[48];
    for (int i = 0; i < 12; ++i) { f[i * 4] = t[i].x; f[i * 4 + 1] = t[i].y; f[i * 4 + 2] = t[i].z; f[i * 4 + 3] = t[i].w; }
    #define SH(k) vec3(f[(k) * 3], f[(k) * 3 + 1], f[(k) * 3 + 2])
    float x = d.x, y = d.y, z = d.z;
    vec3 c = base - 0.4886025 * y * SH(0) + 0.4886025 * z * SH(1) - 0.4886025 * x * SH(2);
    if (uShDegree > 1) {
        float xx = x * x, yy = y * y, zz = z * z;
        c += 1.0925484 * x * y * SH(3) - 1.0925484 * y * z * SH(4) + 0.3153916 * (2.0 * zz - xx - yy) * SH(5)
           - 1.0925484 * x * z * SH(6) + 0.5462742 * (xx - yy) * SH(7);
        if (uShDegree > 2) {
            c += -0.5900436 * y * (3.0 * xx - yy) * SH(8) + 2.8906114 * x * y * z * SH(9) - 0.4570458 * y * (4.0 * zz - xx - yy) * SH(10)
               + 0.3731763 * z * (2.0 * zz - 3.0 * xx - 3.0 * yy) * SH(11) - 0.4570458 * x * (4.0 * zz - xx - yy) * SH(12)
               + 1.4453057 * z * (xx - yy) * SH(13) - 0.5900436 * x * (xx - 3.0 * yy) * SH(14);
        }
    }
    return c;
}

void main() {
    int splat = int(aIndex + 0.5);
    vec4 t0 = fetchData(splat * 4), t1 = fetchData(splat * 4 + 1), t2 = fetchData(splat * 4 + 2), t3 = fetchData(splat * 4 + 3);
    vec4 viewPos = uView * (uModel * vec4(t0.xyz, 1.0));
    vec4 clip = uProjection * viewPos;
    // Cull: behind the camera, outside the view (with margin for the splat's extent), or invisible.
    float limit = 1.3 * clip.w;
    if (clip.w <= 0.0 || clip.x < -limit || clip.x > limit || clip.y < -limit || clip.y > limit || t0.w * uOpacity < 1.0 / 255.0) {
        gl_Position = vec4(0.0, 0.0, 2.0, 1.0);
        return;
    }
    // 3D covariance (cloud space) -> view space -> screen (Jacobian of the perspective projection).
    mat3 cov = mat3(t1.x, t1.y, t1.z, t1.y, t1.w, t2.x, t1.z, t2.x, t2.y);
    mat3 T = mat3(uView) * mat3(uModel);
    mat3 viewCov = T * cov * transpose(T);
    float zc = -viewPos.z;
    vec2 focal = vec2(uProjection[0][0], uProjection[1][1]) * uViewport * 0.5;
    mat3 J = mat3(focal.x / zc, 0.0, 0.0, 0.0, focal.y / zc, 0.0, focal.x * viewPos.x / (zc * zc), focal.y * viewPos.y / (zc * zc), 0.0);
    mat3 c2 = J * viewCov * transpose(J);
    float a = c2[0][0] + 0.3, b = c2[0][1], d = c2[1][1] + 0.3; // + 0.3 px^2: anti-aliasing low-pass, as 3DGS
    // Ellipse axes from the 2x2 covariance's eigenvectors (pixels).
    float mid = 0.5 * (a + d), radius = length(vec2(0.5 * (a - d), b));
    float l1 = mid + radius, l2 = max(mid - radius, 0.1);
    vec2 axis = normalize(abs(b) > 1e-6 ? vec2(b, l1 - a) : (a >= d ? vec2(1.0, 0.0) : vec2(0.0, 1.0)));
    // One standard deviation along each axis (pixels); the quad covers +-3 of them (99.7% of the Gaussian).
    vec2 major = min(sqrt(l1), 512.0) * axis;
    vec2 minor = min(sqrt(l2), 512.0) * vec2(axis.y, -axis.x);
    vec2 corner = vec2(float(gl_VertexID & 1), float((gl_VertexID >> 1) & 1)) * 2.0 - 1.0; // triangle strip
    vPos = corner * 3.0; // in standard deviations
    vec2 offset = (corner.x * major + corner.y * minor) * 3.0 * 2.0 / uViewport; // NDC
    clip.xy += offset * clip.w;
    gl_Position = uToGl * clip;
    vec3 dir = normalize(t0.xyz - uCamera);
    vColor = vec4(max(shColor(splat, t3.xyz, dir), 0.0), t0.w * uOpacity);
}
)";

const char* const kSplatFragment = R"(
in vec4 vColor;
in vec2 vPos;
out vec4 FragColor;
void main() {
    float alpha = min(0.99, exp(-0.5 * dot(vPos, vPos)) * vColor.a); // the Gaussian (as 3DGS: capped at 0.99)
    if (alpha < 1.0 / 255.0) { discard; }
    FragColor = vec4(vColor.rgb * alpha, alpha); // premultiplied: blend ONE, ONE_MINUS_SRC_ALPHA
}
)";

namespace {

constexpr int kTextureWidth = 4096;

GLuint DataTexture(int texels, int width, GLenum internal, const std::vector<float>& data) {
    GLuint id = 0;
    GenTextures(1, &id);
    BindTexture(TEXTURE_2D, id);
    const int height = std::max(1, (texels + width - 1) / width);
    TexImage2D(TEXTURE_2D, 0, GLint(internal), width, height, 0, RGBA, FLOAT, data.data());
    TexParameteri(TEXTURE_2D, TEXTURE_MIN_FILTER, GLint(NEAREST));
    TexParameteri(TEXTURE_2D, TEXTURE_MAG_FILTER, GLint(NEAREST));
    BindTexture(TEXTURE_2D, 0);
    return id;
}

} // namespace

void GLSplats::SetProgram(GLuint program) {
    m_program = program;
    if (!program) { return; }
    auto loc = [&](const char* name) { return GetUniformLocation(program, name); };
    m_uModel = loc("uModel"), m_uView = loc("uView"), m_uProjection = loc("uProjection"), m_uToGl = loc("uToGl");
    m_uViewport = loc("uViewport"), m_uCamera = loc("uCamera"), m_uOpacity = loc("uOpacity");
    m_uData = loc("uData"), m_uSh = loc("uSh"), m_uDataWidth = loc("uDataWidth"), m_uShWidth = loc("uShWidth");
    m_uShTexels = loc("uShTexels"), m_uShDegree = loc("uShDegree");
}

void GLSplats::Create(std::uint32_t id, GaussianCloud&& cloud) {
    Destroy(id);
    Cloud c;
    c.count = std::uint32_t(cloud.Count());
    if (c.count == 0) { return; }
    // Data texture: centre + opacity, covariance (xx xy xz yy), (yz zz), colour.
    const int texels = int(c.count) * 4;
    c.dataWidth = std::min(kTextureWidth, texels);
    std::vector<float> data(std::size_t(c.dataWidth) * std::size_t((texels + c.dataWidth - 1) / c.dataWidth) * 4, 0.0f);
    for (std::size_t i = 0; i < c.count; ++i) {
        float* t = data.data() + i * 16;
        const Vec3 p = cloud.positions[i], s = cloud.scales[i];
        const Mat4 r = Mat4::Rotation(cloud.rotations[i]);
        // Sigma = R S S^T R^T: column j of R scaled by s_j.
        float m[3][3];
        for (int col = 0; col < 3; ++col) {
            const float sc = col == 0 ? s.x : col == 1 ? s.y : s.z;
            for (int row = 0; row < 3; ++row) { m[col][row] = r.m[col][row] * sc; }
        }
        auto sigma = [&](int i0, int j0) { return m[0][i0] * m[0][j0] + m[1][i0] * m[1][j0] + m[2][i0] * m[2][j0]; };
        t[0] = p.x, t[1] = p.y, t[2] = p.z, t[3] = cloud.opacities[i];
        t[4] = sigma(0, 0), t[5] = sigma(0, 1), t[6] = sigma(0, 2), t[7] = sigma(1, 1);
        t[8] = sigma(1, 2), t[9] = sigma(2, 2);
        t[12] = cloud.colors[i].x, t[13] = cloud.colors[i].y, t[14] = cloud.colors[i].z;
    }
    c.data = DataTexture(texels, c.dataWidth, RGBA32F, data);
    // Spherical harmonics: the splat's coefficients packed 4 floats per texel (RGBA16F: half the memory).
    c.shDegree = cloud.shDegree;
    const std::size_t perSplat = cloud.ShPerSplat();
    c.shTexels = int((perSplat + 3) / 4);
    if (c.shDegree > 0 && c.shTexels > 0) {
        const int shTotal = int(c.count) * c.shTexels;
        c.shWidth = std::min(kTextureWidth, shTotal);
        std::vector<float> sh(std::size_t(c.shWidth) * std::size_t((shTotal + c.shWidth - 1) / c.shWidth) * 4, 0.0f);
        for (std::size_t i = 0; i < c.count; ++i) {
            std::copy_n(cloud.sh.data() + i * perSplat, perSplat, sh.data() + i * std::size_t(c.shTexels) * 4);
        }
        c.sh = DataTexture(shTotal, c.shWidth, RGBA16F, sh);
    }
    // Instance attribute: the splat index in drawing order.
    GenVertexArrays(1, &c.vao);
    GenBuffers(1, &c.order);
    BindVertexArray(c.vao);
    BindBuffer(ARRAY_BUFFER, c.order);
    BufferData(ARRAY_BUFFER, GLsizeiptr(c.count * sizeof(float)), nullptr, DYNAMIC_DRAW);
    EnableVertexAttribArray(0);
    VertexAttribPointer(0, 1, FLOAT, 0, sizeof(float), nullptr);
    VertexAttribDivisor(0, 1);
    BindVertexArray(0);
    BindBuffer(ARRAY_BUFFER, 0);
    c.positions = std::move(cloud.positions);
    c.center = cloud.coreBounds.Empty() ? cloud.bounds.Center() : cloud.coreBounds.Center();
    c.radius = std::max(cloud.bounds.Extent().Length(), 1e-3f);
    m_clouds.emplace(id, std::move(c));
}

void GLSplats::Destroy(std::uint32_t id) {
    const auto it = m_clouds.find(id);
    if (it == m_clouds.end()) { return; }
    Cloud& c = it->second;
    FinishJob(c, true); // the worker reads c.positions
    DeleteVertexArrays(1, &c.vao);
    DeleteBuffers(1, &c.order);
    const GLuint textures[2] = {c.data, c.sh};
    DeleteTextures(c.sh ? 2 : 1, textures);
    m_clouds.erase(it);
}

void GLSplats::Shutdown() {
    while (!m_clouds.empty()) { Destroy(m_clouds.begin()->first); }
}

/// Re-sorts when the camera (in cloud space) moved more than 2% of its distance to the cloud or turned more than
/// ~3 degrees since the last sort: the two eyes of a VR frame (6 cm apart) usually share a sort.
void GLSplats::Upload(Cloud& c, const std::vector<float>& order) {
    BindBuffer(ARRAY_BUFFER, c.order);
    BufferSubData(ARRAY_BUFFER, 0, GLsizeiptr(order.size() * sizeof(float)), order.data());
    c.drawCount = std::uint32_t(order.size());
    BindBuffer(ARRAY_BUFFER, 0);
    ++m_sorts;
}

void GLSplats::RunSort(void* context) {
    auto& job = *static_cast<SortJob*>(context);
    SortSplatsBackToFront(*job.positions, job.modelView, job.projection, job.order);
    job.orderF.resize(job.order.size());
    for (std::size_t i = 0; i < job.order.size(); ++i) { job.orderF[i] = float(job.order[i]); }
    job.done.store(true, std::memory_order_release);
}

/// Takes a finished worker sort and uploads its order; with `wait` (destroying) waits for it and drops it.
void GLSplats::FinishJob(Cloud& c, bool wait) {
    SortJob& job = *c.job;
    if (!job.running || (!wait && !job.done.load(std::memory_order_acquire))) { return; }
    if (m_jobs) { m_jobs->Wait(job.handle); } // releases the handle; returns at once when done
    job.running = false;
    if (!wait) {
        Upload(c, job.orderF);
        c.sortedFrom = job.from, c.sortedDir = job.dir;
    }
}

void GLSplats::SortIfNeeded(Cloud& c, const Mat4& modelView, const Mat4& projection) {
    FinishJob(c, false);
    if (c.job->running) { return; } // keep drawing the previous order until the worker is done
    const Mat4 inv = modelView.Inverse();
    const Vec3 camera = inv.TransformPoint({0, 0, 0});
    const Vec3 dir = (inv.TransformPoint({0, 0, -1}) - camera).Normalized();
    const float distance = std::max((camera - c.center).Length(), c.radius * 0.05f);
    if ((camera - c.sortedFrom).Length() < distance * 0.02f && Dot(dir, c.sortedDir) > 0.9986f) { return; }
    const bool firstSort = c.sortedFrom.x > 1e29f;
    if (m_jobs && m_jobs->WorkerCount() > 0 && !firstSort) {
        SortJob& job = *c.job;
        job.positions = &c.positions, job.modelView = modelView, job.projection = projection, job.from = camera, job.dir = dir;
        job.done.store(false, std::memory_order_relaxed);
        job.running = true;
        job.handle = m_jobs->Run(&GLSplats::RunSort, &job); // may run inline: then it is already done
        FinishJob(c, false);
        return;
    }
    SortSplatsBackToFront(c.positions, modelView, projection, c.sorted);
    c.sortedF.resize(c.sorted.size());
    for (std::size_t i = 0; i < c.sorted.size(); ++i) { c.sortedF[i] = float(c.sorted[i]); }
    Upload(c, c.sortedF);
    c.sortedFrom = camera, c.sortedDir = dir;
}

void GLSplats::Render(const View3D& view, const Mat4& toGl) {
    if (!m_program || view.splats.empty()) { return; }
    DepthMask(0); // test against the meshes, never write: splats are blended
    Disable(CULL_FACE);
    Enable(BLEND);
    BlendFunc(ONE, ONE_MINUS_SRC_ALPHA);
    UseProgram(m_program);
    UniformMatrix4fv(m_uView, 1, 0, view.view.Data());
    UniformMatrix4fv(m_uProjection, 1, 0, view.projection.Data());
    UniformMatrix4fv(m_uToGl, 1, 0, toGl.Data());
    Uniform2f(m_uViewport, float(std::max(view.width, 1)), float(std::max(view.height, 1)));
    Uniform1i(m_uData, 0), Uniform1i(m_uSh, 1);
    for (const SplatDraw3D& d : view.splats) {
        const auto it = m_clouds.find(d.splats.value);
        if (it == m_clouds.end()) { continue; }
        Cloud& c = it->second;
        const Mat4 modelView = view.view * d.world;
        SortIfNeeded(c, modelView, view.projection);
        const Vec3 camera = modelView.Inverse().TransformPoint({0, 0, 0});
        UniformMatrix4fv(m_uModel, 1, 0, d.world.Data());
        Uniform3f(m_uCamera, camera.x, camera.y, camera.z);
        Uniform1f(m_uOpacity, d.opacity);
        Uniform1i(m_uDataWidth, c.dataWidth), Uniform1i(m_uShWidth, std::max(c.shWidth, 1));
        Uniform1i(m_uShTexels, c.shTexels), Uniform1i(m_uShDegree, c.sh ? c.shDegree : 0);
        ActiveTexture(TEXTURE0);
        BindTexture(TEXTURE_2D, c.data);
        ActiveTexture(TEXTURE0 + 1);
        BindTexture(TEXTURE_2D, c.sh);
        BindVertexArray(c.vao);
        DrawArraysInstanced(TRIANGLE_STRIP, 0, 4, GLsizei(c.drawCount)); // the splats in view (Upload)
    }
    BindVertexArray(0);
    ActiveTexture(TEXTURE0 + 1);
    BindTexture(TEXTURE_2D, 0);
    ActiveTexture(TEXTURE0);
    BlendFunc(SRC_ALPHA, ONE_MINUS_SRC_ALPHA);
    DepthMask(1);
}

} // namespace macro::gl
