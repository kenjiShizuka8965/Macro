#include "macro/render/ReflectionProbes.hpp"

#include <algorithm>
#include <cmath>

#include "macro/core/render/Environment.hpp"

namespace macro {

namespace {
struct Hold { SpinLock& l; explicit Hold(SpinLock& lock) : l(lock) { l.lock(); } ~Hold() { l.unlock(); } }; // (no <mutex> on the web build)
} // namespace

ReflectionProbes::~ReflectionProbes() {
    for (Probe& p : m_probes) {
        if (p.data.reflections.IsValid()) { m_renderer.DestroyTexture(p.data.reflections); }
        if (p.pending) { for (TextureId t : p.pending->targets) { if (t.IsValid()) { m_renderer.DestroyViewTarget(t); } } }
    }
}

int ReflectionProbes::Add(Vec3 position, const Aabb& box, float blend, float intensity) {
    Probe p;
    p.data.position = position, p.data.boxMin = box.min, p.data.boxMax = box.max, p.data.blend = blend, p.data.intensity = intensity;
    m_probes.push_back(std::move(p));
    return int(m_probes.size()) - 1;
}

void ReflectionProbes::Capture(int probe, const std::function<void(IRenderer3D&)>& drawScene, int faceSize) {
    if (probe < 0 || std::size_t(probe) >= m_probes.size()) { return; }
    Probe& p = m_probes[std::size_t(probe)];
    if (p.pending) { return; } // (one capture at a time per probe)
    auto pending = std::make_shared<Pending>();
    pending->faceSize = std::max(faceSize, 8);
    // The faces in cubemap order (+X, -X, +Y, -Y, +Z, -Z), each looking along its axis with "up" = -t of the
    // GL / Vulkan face layout (EquirectFromCubemap). A camera's image is that face mirrored left-right, and
    // readbacks come bottom row first: each face is turned 180 degrees as it arrives.
    const Vec3 forward[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    const Vec3 up[6] = {{0, 1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {0, 1, 0}, {0, 1, 0}};
    const Mat4 projection = Mat4::Perspective(1.5707963f, 1.0f, 0.05f, 500.0f);
    for (int f = 0; f < 6; ++f) {
        pending->targets[std::size_t(f)] = m_renderer.CreateViewTarget(pending->faceSize, pending->faceSize);
        m_renderer.BeginView(pending->targets[std::size_t(f)], Mat4::LookAt(p.data.position, p.data.position + forward[f], up[f]), projection, Color::Black());
        m_renderer.SetToneMap(View3D::ToneMap::None, 1.0f); // (linear light: the probe is HDR like a sky)
        m_renderer.SetAntiAlias(View3D::AntiAlias::None);
        drawScene(m_renderer);
        std::weak_ptr<Pending> weak = pending;
        SpinLock* lock = &m_lock;
        m_renderer.CaptureView([weak, f, lock](gfx::ImageData&& image) {
            auto pend = weak.lock();
            if (!pend) { return; }
            const int n = pend->faceSize;
            std::vector<float> face(std::size_t(n) * std::size_t(n) * 4, 0.0f);
            if (int(image.desc.width) == n && int(image.desc.height) == n && image.rgba.size() >= face.size()) {
                for (int y = 0; y < n; ++y) {
                    for (int x = 0; x < n; ++x) {
                        const float* src = &image.rgba[(std::size_t(n - 1 - y) * std::size_t(n) + std::size_t(n - 1 - x)) * 4];
                        std::copy_n(src, 4, &face[(std::size_t(y) * std::size_t(n) + std::size_t(x)) * 4]);
                    }
                }
            }
            Hold guard(*lock);
            pend->faces[std::size_t(f)] = std::move(face);
            ++pend->arrived;
        });
        m_renderer.EndView();
    }
    p.pending = std::move(pending);
}

void ReflectionProbes::Update() {
    for (Probe& p : m_probes) {
        if (!p.pending) { continue; }
        {
            Hold guard(m_lock);
            if (p.pending->arrived < 6) { continue; }
        }
        const int n = p.pending->faceSize;
        const std::array<std::span<const float>, 6> faces = {p.pending->faces[0], p.pending->faces[1], p.pending->faces[2],
                                                             p.pending->faces[3], p.pending->faces[4], p.pending->faces[5]};
        const int width = std::max(64, n * 4);
        const std::vector<float> equirect = EquirectFromCubemap(faces, n, width);
        EnvironmentBake bake = BakeEnvironment(equirect, width, width / 2, width);
        if (p.data.reflections.IsValid()) { m_renderer.DestroyTexture(p.data.reflections); }
        TextureDesc d;
        d.format = PixelFormat::RGBA16F, d.filter = TextureFilter::Linear, d.wrap = TextureWrap::Clamp, d.srgb = false;
        d.width = bake.atlasWidth, d.height = bake.atlasHeight;
        p.data.reflections = m_renderer.CreateTexture(d, bake.atlas.data());
        p.data.levels = bake.levels;
        p.small = std::move(bake.small);
        for (TextureId t : p.pending->targets) { if (t.IsValid()) { m_renderer.DestroyViewTarget(t); } }
        p.pending.reset();
        p.ready = true;
    }
}

void ReflectionProbes::Apply() {
    m_applied.clear();
    for (const Probe& p : m_probes) { if (p.ready) { m_applied.push_back(p.data); } }
    m_renderer.SetReflectionProbes(m_applied);
}

bool ReflectionProbes::Ready(int probe) const { return probe >= 0 && std::size_t(probe) < m_probes.size() && m_probes[std::size_t(probe)].ready; }

const std::vector<float>& ReflectionProbes::Small(int probe) const {
    static const std::vector<float> none;
    return probe >= 0 && std::size_t(probe) < m_probes.size() ? m_probes[std::size_t(probe)].small : none;
}

} // namespace macro
