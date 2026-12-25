#include "macro/render/Renderer3D.hpp"

#include <cstring>
#include <unordered_map>

#include <algorithm>
#include <cmath>

namespace macro {

// ---- Renderer3D --------------------------------------------------------------------------------------------------

MeshId Renderer3D::CreateMesh(const MeshData& mesh) {
    const MeshId id = m_device.CreateMesh(mesh);
    if (id.IsValid()) {
        MeshInfo info;
        info.bounds = mesh.bounds;
        if (info.bounds.Empty()) {
            for (const Vertex3D& v : mesh.vertices) { info.bounds.Add(v.position); }
        }
        info.triangles = std::uint32_t(mesh.indices.size() / 3);
        info.skinned = mesh.skinned;
        m_meshes[id.value] = info;
    }
    return id;
}

void Renderer3D::DestroyMesh(MeshId mesh) {
    m_meshes.erase(mesh.value);
    m_device.DestroyMesh(mesh);
}

TextureId Renderer3D::CreateViewTarget(int width, int height) {
    TextureDesc desc;
    desc.width = width, desc.height = height, desc.filter = TextureFilter::Linear, desc.renderTarget = true;
    const TextureId id = m_device.CreateTexture(desc, nullptr);
    if (id.IsValid()) { m_targets[id.value] = {float(width), float(height)}; }
    return id;
}

void Renderer3D::DestroyViewTarget(TextureId target) {
    if (m_targets.erase(target.value)) { m_device.DestroyTexture(target); }
}

void Renderer3D::BeginView(TextureId target, const Camera3D& camera, Color clear) {
    const auto size = m_targets.find(target.value);
    const Vec2 px = size != m_targets.end() ? size->second : Vec2{1, 1};
    BeginView(target, camera.View(), camera.Projection(px.x / std::max(px.y, 1.0f)), clear);
}

void Renderer3D::BeginView(TextureId target, const Mat4& view, const Mat4& projection, Color clear) {
    if (m_open) { EndView(); }
    BakeImpostors();
    m_open = true;
    m_view = View3D{};
    m_view.renderScale = m_renderScale;
    m_view.simulationResets.swap(m_resets);
    m_candidates.clear();
    m_splatCandidates.clear();
    m_view.target = target;
    const auto size = m_targets.find(target.value);
    const Vec2 px = size != m_targets.end() ? size->second : Vec2{1, 1};
    m_view.width = int(px.x), m_view.height = int(px.y);
    m_view.clear[0] = clear.r, m_view.clear[1] = clear.g, m_view.clear[2] = clear.b, m_view.clear[3] = clear.a;
    m_view.view = view;
    m_view.projection = projection;
    m_view.cameraPosition = view.Inverse().Translation();
    m_frustum = Frustum::FromMatrix(projection * view);
}

void Renderer3D::SetAmbient(Color sky, Color ground) { m_view.ambientSky = sky, m_view.ambientGround = ground; }
void Renderer3D::SetShadows(const ShadowSettings& settings) { m_view.shadows = settings; }
void Renderer3D::SetAntiAlias(View3D::AntiAlias mode) { m_view.antiAlias = mode; }
void Renderer3D::SetBloom(bool on) { m_view.bloom = on; }
void Renderer3D::SetFog(const FogSettings& fog) { m_view.fog = fog; }
void Renderer3D::DrawFluid(std::uint64_t id, const FluidSettings& settings, std::span<const Vec3> start, float dt, Color colour) {
    m_view.fluids.push_back({id, settings, {}, dt, colour});
    if (!m_fluidsStarted.contains(id)) { m_view.fluids.back().start.assign(start.begin(), start.end()), m_fluidsStarted.insert(id); } // (copied once)
}
void Renderer3D::DrawSoftBody(std::uint64_t id, const XpbdBody& body, const XpbdSettings& settings, std::span<const std::pair<std::uint32_t, Vec3>> pins,
                              std::span<const XpbdCollider> colliders, float dt, Color colour) {
    m_view.softBodies.push_back({id, &body, settings, {pins.begin(), pins.end()}, {colliders.begin(), colliders.end()}, dt, colour});
}
void Renderer3D::DrawParticles(std::uint64_t id, const ParticleSettings& settings, const Mat4& emitter, float dt) {
    m_view.particles.push_back({id, settings, emitter, dt});
}
void Renderer3D::AddLight(const Light3D& light) { m_view.lights.push_back(light); }

SplatsId Renderer3D::CreateSplats(const GaussianCloud& cloud) {
    const SplatsId id = m_device.CreateSplats(cloud);
    if (id.IsValid()) { m_splats[id.value] = {cloud.bounds, std::uint32_t(cloud.Count())}; }
    return id;
}

void Renderer3D::DestroySplats(SplatsId splats) {
    m_splats.erase(splats.value);
    m_device.DestroySplats(splats);
}

void Renderer3D::DrawSplats(SplatsId splats, const Mat4& world, float opacity) {
    if (!m_open) { return; }
    const auto it = m_splats.find(splats.value);
    if (it == m_splats.end()) { return; }
    const Aabb box = it->second.bounds.Transformed(world);
    if (!m_frustum.Intersects(box)) { ++m_stats.culled; return; }
    const float depth = -m_view.view.TransformPoint(box.Center()).z;
    m_splatCandidates.push_back({{splats, world, opacity}, depth});
    ++m_stats.splatClouds, m_stats.splats += it->second.count;
}

void Renderer3D::SetImpostor(MeshId mesh, const Material3D& material, const ImpostorSettings& settings) {
    const auto it = m_meshes.find(mesh.value);
    if (it == m_meshes.end() || !m_device.Supports3D()) { return; }
    Impostor imp;
    imp.mesh = mesh, imp.material = material, imp.settings = settings, imp.bounds = it->second.bounds;
    imp.settings.angles = std::clamp(settings.angles, 1, 64), imp.settings.size = std::clamp(settings.size, 16, 1024);
    if (it->second.impostor >= 0) {
        for (TextureId t : m_impostors[std::size_t(it->second.impostor)].views) { DestroyViewTarget(t); }
        m_impostors[std::size_t(it->second.impostor)] = std::move(imp);
    } else {
        it->second.impostor = int(m_impostors.size());
        m_impostors.push_back(std::move(imp));
    }
    if (!m_impostorQuad.IsValid()) { // a unit quad in the XY plane facing +Z, pivot at its bottom centre
        MeshData q;
        const Vec3 corner[4] = {{-0.5f, 0, 0}, {0.5f, 0, 0}, {0.5f, 1, 0}, {-0.5f, 1, 0}};
        const Vec2 uv[4] = {{0, 1}, {1, 1}, {1, 0}, {0, 0}};
        for (int i = 0; i < 4; ++i) { Vertex3D v; v.position = corner[i], v.normal = {0, 0, 1}, v.uv = uv[i]; q.vertices.push_back(v); }
        q.indices = {0, 1, 2, 0, 2, 3};
        m_impostorQuad = CreateMesh(q);
    }
}

void Renderer3D::BakeImpostors() {
    if (m_bakedThisFrame) { return; }
    for (Impostor& imp : m_impostors) {
        if (imp.bakesLeft <= 0) { continue; }
        m_bakedThisFrame = true;
        --imp.bakesLeft;
        imp.baked = imp.bakesLeft < 2; // (from the second bake on: the first may not have drawn)
        const ImpostorSettings& s = imp.settings;
        const Vec3 c = imp.bounds.Center(), e = imp.bounds.Extent();
        const float half = std::max(std::sqrt(e.x * e.x + e.z * e.z), e.y) * 1.02f; // (a square that holds the mesh from every side)
        for (int a = 0; a < s.angles; ++a) {
            if (imp.views.size() <= std::size_t(a)) { imp.views.push_back(CreateViewTarget(s.size, s.size)); }
            const TextureId target = imp.views[std::size_t(a)];
            const float yaw = 2.0f * 3.14159265f * float(a) / float(s.angles); // view a: the camera at this yaw around the mesh (local space)
            const Vec3 eye = c + Vec3{std::sin(yaw), 0, std::cos(yaw)} * (half * 4.0f);
            const Mat4 view = Mat4::LookAt(eye, c, {0, 1, 0});
            const Mat4 proj = Mat4::Orthographic(-half, half, -half, half, half, half * 8.0f); // (square, centred on the bounds)
            m_open = true; // (a view of our own, not through BeginView: no recursion into the bakes)
            m_view = View3D{};
            m_candidates.clear(), m_splatCandidates.clear();
            m_view.target = target, m_view.width = s.size, m_view.height = s.size, m_view.keepTarget = true;
            m_view.clear[0] = m_view.clear[1] = m_view.clear[2] = 0.0f, m_view.clear[3] = 0.0f; // transparent around the mesh
            m_view.view = view, m_view.projection = proj, m_view.cameraPosition = eye;
            m_view.antiAlias = View3D::AntiAlias::None; // (FXAA keeps luma in alpha: the cut-out needs the coverage)
            m_view.ambientSky = s.ambientSky, m_view.ambientGround = s.ambientGround;
            m_frustum = Frustum::FromMatrix(proj * view);
            AddLight(Light3D::Sun(s.sunDirection, s.sun, s.sunIntensity, false));
            Material3D m = imp.material;
            if (m.alpha == Material3D::Alpha::Blend) { m.alpha = Material3D::Alpha::Mask; }
            Candidate cand;
            cand.draw.mesh = imp.mesh, cand.draw.material = m, cand.draw.world = Mat4::Identity();
            cand.bounds = imp.bounds, cand.visible = true, cand.depth = half * 4.0f;
            m_candidates.push_back(std::move(cand));
            EndView();
        }
    }
}

bool Renderer3D::ImpostorFor(const Impostor& imp, const Mat4& world, int& view, Mat4& quad) const {
    if (!imp.baked || imp.views.empty()) { return false; }
    const Vec3 centre = world.TransformPoint(imp.bounds.Center());
    Vec3 toCamera = m_view.cameraPosition - centre;
    if (toCamera.Length() < imp.settings.distance) { return false; }
    // the copy's own yaw (its local +Z in the world) and the camera's direction around it
    const Vec3 forward = world.TransformDirection({0, 0, 1});
    const Vec3 right = world.TransformDirection({1, 0, 0});
    const float sx = right.Length(), sy = world.TransformDirection({0, 1, 0}).Length();
    const float meshYaw = std::atan2(forward.x, forward.z);
    toCamera.y = 0;
    const float camYaw = std::atan2(toCamera.x, toCamera.z);
    float rel = camYaw - meshYaw;
    const float step = 2.0f * 3.14159265f / float(imp.views.size());
    rel = std::fmod(rel + 64.0f * 3.14159265f, 2.0f * 3.14159265f);
    view = int(std::lround(rel / step)) % int(imp.views.size());
    // the quad: as big as the baked square, standing on the bounds' centre height minus half, facing the camera
    const Vec3 e = imp.bounds.Extent();
    const float half = std::max(std::sqrt(e.x * e.x + e.z * e.z), e.y) * 1.02f;
    const float side = 2.0f * half;
    const Vec3 base = centre - Vec3{0, half * sy, 0};
    quad = Mat4::Translation(base) * Mat4::Rotation(Quat::AxisAngle({0, 1, 0}, camYaw)) * Mat4::Scale({side * sx, side * sy, 1.0f});
    return true;
}

void Renderer3D::SetLods(MeshId mesh, std::span<const MeshLod> lods) {
    if (auto it = m_meshes.find(mesh.value); it != m_meshes.end()) { it->second.lods.assign(lods.begin(), lods.end()); }
}

/// How much of the view's height the bounds cover (sphere diameter over the frustum height at that distance).
static float ScreenHeight(const Aabb& bounds, const Mat4& view, const Mat4& projection) {
    const float radius = bounds.Extent().Length(); // Extent = half size
    const float distance = -view.TransformPoint(bounds.Center()).z;
    const float scale = projection.m[1][1]; // 1 / tan(fovY / 2), or 2 / height for orthographic
    if (projection.m[3][3] == 1.0f) { return radius * scale; } // orthographic
    if (distance <= radius) { return 1.0f; }                    // the camera is inside or at the sphere
    return radius * scale / distance;
}

void Renderer3D::Draw(MeshId mesh, const Material3D& material, const Mat4& world, std::span<const Mat4> joints) {
    if (!m_open) { return; }
    ++m_stats.submitted;
    auto info = m_meshes.find(mesh.value);
    if (info == m_meshes.end()) { return; }
    if (!info->second.lods.empty()) { // the least detailed level whose threshold the mesh is under
        const float h = ScreenHeight(info->second.bounds.Transformed(world), m_view.view, m_view.projection);
        MeshId chosen = mesh;
        for (const MeshLod& lod : info->second.lods) {
            if (h < lod.screenHeight) { chosen = lod.mesh; }
        }
        if (chosen.value != mesh.value) {
            if (auto lodInfo = m_meshes.find(chosen.value); lodInfo != m_meshes.end()) { info = lodInfo, mesh = chosen, ++m_stats.lodDraws; }
        }
    }
    if (info->second.impostor >= 0 && joints.empty()) { // far away: the impostor quad
        const Impostor& imp = m_impostors[std::size_t(info->second.impostor)];
        int v = 0;
        Mat4 quad;
        if (ImpostorFor(imp, world, v, quad)) {
            Candidate q;
            q.draw.mesh = m_impostorQuad, q.draw.world = quad;
            q.draw.material.baseColorTexture = imp.views[std::size_t(v)], q.draw.material.unlit = true, q.draw.material.alpha = Material3D::Alpha::Mask;
            q.draw.material.alphaCutoff = 0.5f, q.draw.material.doubleSided = true, q.draw.material.castsShadows = false;
            q.bounds = imp.bounds.Transformed(world);
            q.visible = m_frustum.Intersects(q.bounds);
            q.depth = -m_view.view.TransformPoint(q.bounds.Center()).z;
            if (q.visible) { m_stats.triangles += 2, ++m_stats.lodDraws; } else { ++m_stats.culled; }
            m_candidates.push_back(std::move(q));
            return;
        }
    }
    Candidate c;
    c.draw.mesh = mesh, c.draw.material = material, c.draw.world = world;
    c.skinned = info->second.skinned && !joints.empty();
    // Skinned meshes move away from their bind pose: cull with generous bounds.
    Aabb local = info->second.bounds;
    if (c.skinned) {
        const Vec3 grow = local.Extent() * 1.0f + Vec3{0.5f, 0.5f, 0.5f};
        local = {local.min - grow, local.max + grow};
        c.draw.firstJoint = std::uint32_t(m_view.joints.size());
        c.draw.jointCount = std::uint32_t(std::min<std::size_t>(joints.size(), 256)); // (GL: 64 per draw)
        m_view.joints.insert(m_view.joints.end(), joints.begin(), joints.begin() + c.draw.jointCount);
    }
    c.bounds = local.Transformed(world);
    c.visible = m_frustum.Intersects(c.bounds);
    c.depth = -m_view.view.TransformPoint(c.bounds.Center()).z;
    if (c.visible) { m_stats.triangles += info->second.triangles; }
    else { ++m_stats.culled; }
    m_candidates.push_back(std::move(c));
}

// One draw for all copies (GPU instancing where the device has it): the copies outside the view are dropped here, the
// rest's matrices go to View3D::instances. (Devices without instancing get Draw3D::instanceCount and loop.)
void Renderer3D::DrawInstanced(MeshId mesh, const Material3D& material, std::span<const Mat4> worlds) {
    if (!m_open || worlds.empty()) { return; }
    const auto info = m_meshes.find(mesh.value);
    if (info == m_meshes.end()) { return; }
    if (info->second.impostor >= 0 && m_impostors[std::size_t(info->second.impostor)].baked) {
        // far copies: impostor quads, one instanced draw per view (each view is its own texture); near ones: the mesh
        const Impostor& imp = m_impostors[std::size_t(info->second.impostor)];
        std::vector<Mat4>& nearCopies = m_impostorNear;          // (members, reused: no allocation per frame; not
        std::vector<std::vector<Mat4>>& farCopies = m_impostorFar; //  thread_local - the web build has no TLS destructors)
        nearCopies.clear(), farCopies.resize(imp.views.size());
        for (auto& f : farCopies) { f.clear(); }
        for (const Mat4& w : worlds) {
            int v = 0;
            Mat4 quad;
            if (ImpostorFor(imp, w, v, quad)) { farCopies[std::size_t(v)].push_back(quad); } else { nearCopies.push_back(w); }
        }
        if (nearCopies.size() != worlds.size()) {
            Material3D q;
            q.unlit = true, q.alpha = Material3D::Alpha::Mask, q.alphaCutoff = 0.5f, q.doubleSided = true, q.castsShadows = false;
            for (std::size_t v = 0; v < farCopies.size(); ++v) {
                if (farCopies[v].empty()) { continue; }
                q.baseColorTexture = imp.views[v];
                DrawInstancedNear(m_impostorQuad, q, farCopies[v]); // (the quad has no impostor of its own)
                m_stats.lodDraws += std::uint32_t(farCopies[v].size());
            }
            if (!nearCopies.empty()) { DrawInstancedNear(mesh, material, nearCopies); }
            return;
        }
    }
    DrawInstancedNear(mesh, material, worlds);
}

void Renderer3D::DrawInstancedNear(MeshId mesh, const Material3D& material, std::span<const Mat4> worlds) {
    const auto info = m_meshes.find(mesh.value);
    if (info == m_meshes.end()) { return; }
    m_stats.submitted += std::uint32_t(worlds.size());
    Candidate c;
    c.draw.mesh = mesh, c.draw.material = material, c.draw.world = Mat4::Identity();
    c.draw.firstInstance = std::uint32_t(m_view.instances.size());
    for (const Mat4& w : worlds) {
        const Aabb b = info->second.bounds.Transformed(w);
        c.bounds.Add(b.min), c.bounds.Add(b.max);
        m_view.instances.push_back(w); // (all: the shadow pass needs the ones outside the camera too)
        m_view.instanceFrames.push_back(0.0f);
    }
    c.draw.instanceCount = std::uint32_t(worlds.size());
    c.visible = m_frustum.Intersects(c.bounds);
    c.depth = -m_view.view.TransformPoint(c.bounds.Center()).z;
    if (c.visible) { m_stats.triangles += info->second.triangles * c.draw.instanceCount; }
    else { ++m_stats.culled; }
    m_candidates.push_back(std::move(c));
}

void Renderer3D::DrawVat(MeshId mesh, const Material3D& material, const VatClip& clip, std::span<const Mat4> worlds, std::span<const float> times) {
    if (!m_open || worlds.empty() || clip.frameCount == 0 || clip.vertexCount == 0 || m_meshes.find(mesh.value) == m_meshes.end()) { return; }
    m_stats.submitted += std::uint32_t(worlds.size());
    Candidate c;
    c.draw.mesh = mesh, c.draw.material = material, c.draw.world = Mat4::Identity(), c.draw.vat = &clip;
    c.draw.firstInstance = std::uint32_t(m_view.instances.size());
    for (std::size_t i = 0; i < worlds.size(); ++i) {
        const Aabb b = clip.bounds.Transformed(worlds[i]); // (the mesh's own positions are vertex indices)
        c.bounds.Add(b.min), c.bounds.Add(b.max);
        m_view.instances.push_back(worlds[i]);
        m_view.instanceFrames.push_back((i < times.size() ? times[i] : 0.0f) * clip.fps);
    }
    c.draw.instanceCount = std::uint32_t(worlds.size());
    c.visible = m_frustum.Intersects(c.bounds);
    c.depth = -m_view.view.TransformPoint(c.bounds.Center()).z;
    if (c.visible) { m_stats.triangles += m_meshes.find(mesh.value)->second.triangles * c.draw.instanceCount; }
    else { ++m_stats.culled; }
    m_candidates.push_back(std::move(c));
}

void Renderer3D::EndView() {
    if (!m_open) { return; }
    m_open = false;
    // Shadow map for the first shadowed directional light: an orthographic box around the bounding sphere of the
    // view frustum up to shadows.distance, snapped to whole shadow texels so the edges don't shimmer as the camera moves.
    const Light3D* sun = nullptr;
    for (const Light3D& l : m_view.lights) {
        if (l.type == Light3D::Type::Directional && l.shadows) { sun = &l; break; }
    }
    if (sun && m_view.shadows.resolution > 0 && m_device.Supports3D()) {
        // Frustum corners from the matrices (works for XR's asymmetric eyes too); a slice of the view between `from`
        // and `to` metres along each edge gets an orthographic box around its bounding sphere, snapped to whole
        // shadow texels so the edges don't shimmer as the camera moves.
        const Mat4 inv = (m_view.projection * m_view.view).Inverse();
        Vec3 nearCorner[4], farCorner[4];
        for (int i = 0; i < 4; ++i) {
            const float x = i & 1 ? 1.0f : -1.0f, y = i & 2 ? 1.0f : -1.0f;
            const Vec4 n = inv * Vec4{x, y, 0, 1}, f = inv * Vec4{x, y, 1, 1};
            nearCorner[i] = n.Xyz() / n.w, farCorner[i] = f.Xyz() / f.w;
        }
        const Vec3 dir = sun->direction.Normalized();
        const Vec3 up = std::fabs(dir.y) > 0.99f ? Vec3{0, 0, 1} : Vec3{0, 1, 0};
        auto fit = [&](float from, float to, int resolution, float& depthBias, float& texelOut, float& rangeOut, float& extentOut) {
            Vec3 corners[8], center{};
            for (int i = 0; i < 4; ++i) {
                const Vec3 edge = farCorner[i] - nearCorner[i];
                const float length = edge.Length();
                corners[i] = nearCorner[i] + edge * (std::min(from, length) / std::max(length, 1e-6f));
                corners[i + 4] = nearCorner[i] + edge * (std::min(to, length) / std::max(length, 1e-6f));
            }
            for (const Vec3& c : corners) { center += c * 0.125f; }
            float radius = 0;
            for (const Vec3& c : corners) { radius = std::max(radius, (c - center).Length()); }
            radius = std::ceil(radius * 16.0f) / 16.0f; // stable size while the camera turns
            Mat4 lightView = Mat4::LookAt(center - dir * radius, center, up);
            const float texel = 2.0f * radius / float(resolution); // snap the centre to the texel grid in light space
            const Vec3 origin = lightView.TransformPoint({0, 0, 0});
            const Vec3 snapped{std::round(origin.x / texel) * texel, std::round(origin.y / texel) * texel, origin.z};
            lightView = Mat4::Translation(snapped - origin) * lightView;
            // Depth range: from far behind the box (casters above the view) to its far side.
            const float pullBack = radius + 100.0f;
            const Mat4 lightProj = Mat4::Orthographic(-radius, radius, -radius, radius, -pullBack, 2.0f * radius);
            // Bias in metres -> depth units (the depth range is ~100 m: a fixed depth bias would lift shadows off the ground).
            depthBias = std::max(m_view.shadows.bias, texel * 1.5f) / (pullBack + 2.0f * radius);
            texelOut = texel, rangeOut = pullBack + 2.0f * radius, extentOut = 2.0f * radius;
            return lightProj * lightView;
        };
        float texel = 0;
        m_view.shadowViewProjection = fit(0.0f, m_view.shadows.distance, m_view.shadows.resolution, m_view.shadowDepthBias, texel, m_view.shadowDepthRange, m_view.shadowExtent);
        const int cascades = std::clamp(m_view.shadows.cascades, 1, 4);
        if (cascades > 1) {
            const float nearDist = 0.1f, farDist = std::max(m_view.shadows.distance, 1.0f);
            float from = 0.0f;
            for (int c = 0; c < cascades; ++c) {
                const float t = float(c + 1) / float(cascades); // practical split: 75% logarithmic, 25% uniform
                const float to = c + 1 == cascades ? farDist : 0.75f * nearDist * std::pow(farDist / nearDist, t) + 0.25f * farDist * t;
                View3D::ShadowCascade sc;
                float cascadeTexel = 0;
                sc.viewProjection = fit(from, to * 1.05f, std::max(m_view.shadows.resolution / 2, 64), sc.depthBias, cascadeTexel, sc.depthRange, sc.extent); // (5% overlap)
                sc.normalBias = std::max(m_view.shadows.normalBias, cascadeTexel * 1.5f);
                m_view.shadowCascades.push_back(sc);
                from = to;
            }
        }
        m_view.hasShadows = true;
        const Frustum lightFrustum = Frustum::FromMatrix(m_view.shadowViewProjection);
        for (const Candidate& c : m_candidates) {
            if (c.draw.material.castsShadows && c.draw.material.alpha != Material3D::Alpha::Blend && lightFrustum.Intersects(c.bounds)) {
                m_view.shadowCasters.push_back(c.draw);
            }
        }
        m_stats.shadowCasters += std::uint32_t(m_view.shadowCasters.size());
    }
    // Spot / point light shadows: perspective tiles (spot: its cone; point: six 90-degree cube faces), up to 16.
    if (m_view.shadows.localResolution > 0 && m_device.Supports3D()) {
        std::vector<std::pair<Vec3, float>> spheres;
        for (std::size_t li = 0; li < m_view.lights.size() && li < 8; ++li) {
            const Light3D& l = m_view.lights[li];
            if (!l.shadows || l.type == Light3D::Type::Directional) { continue; }
            const int faces = l.type == Light3D::Type::Point ? 6 : 1;
            if (m_view.localShadows.size() + std::size_t(faces) > 16) { break; }
            const float nearZ = std::max(0.05f, l.range * 0.005f), farZ = std::max(l.range, nearZ * 2.0f);
            const float fov = l.type == Light3D::Type::Point ? 1.5707963f : std::min(2.0f * l.outerCone + 0.1f, 2.9f);
            // Bias: the depth step of ~2 cm at a third of the range, and a normal offset of 1.5 texels there.
            const float d = farZ * 0.33f;
            const float depthBias = 0.02f * farZ * nearZ / ((farZ - nearZ) * d * d);
            const float texel = 2.0f * d * std::tan(fov * 0.5f) / float(m_view.shadows.localResolution);
            const Mat4 proj = Mat4::Perspective(fov, 1.0f, nearZ, farZ);
            static const Vec3 kDirs[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
            static const Vec3 kUps[6] = {{0, -1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}, {0, -1, 0}, {0, -1, 0}};
            for (int f = 0; f < faces; ++f) {
                const Vec3 dir = faces == 6 ? kDirs[f] : l.direction.Normalized();
                const Vec3 up = faces == 6 ? kUps[f] : (std::fabs(dir.y) > 0.99f ? Vec3{0, 0, 1} : Vec3{0, 1, 0});
                View3D::LocalShadow ls;
                ls.viewProjection = proj * Mat4::LookAt(l.position, l.position + dir, up);
                ls.depthBias = depthBias, ls.normalBias = std::max(m_view.shadows.normalBias, texel * 1.5f);
                ls.light = std::uint8_t(li), ls.face = std::uint8_t(f);
                m_view.localShadows.push_back(ls);
            }
            spheres.push_back({l.position, farZ});
        }
        if (!spheres.empty()) {
            for (const Candidate& c : m_candidates) {
                if (!c.draw.material.castsShadows || c.draw.material.alpha == Material3D::Alpha::Blend) { continue; }
                const Vec3 centre = (c.bounds.min + c.bounds.max) * 0.5f, half = (c.bounds.max - c.bounds.min) * 0.5f;
                const float r = half.Length();
                for (const auto& [p, range] : spheres) {
                    if ((centre - p).Length() < range + r) { m_view.localShadowCasters.push_back(c.draw); break; }
                }
            }
        }
    }
    // Opaque and masked: front to back (early depth rejection); blended: back to front.
    std::vector<const Candidate*> opaque, blended;
    for (const Candidate& c : m_candidates) {
        if (!c.visible) { continue; }
        (c.draw.material.alpha == Material3D::Alpha::Blend ? blended : opaque).push_back(&c);
    }
    std::sort(opaque.begin(), opaque.end(), [](const Candidate* a, const Candidate* b) { return a->depth < b->depth; });
    std::sort(blended.begin(), blended.end(), [](const Candidate* a, const Candidate* b) { return a->depth > b->depth; });
    // Automatic instancing: opaque plain draws of the same mesh with the same material become one instanced draw
    // (one draw call instead of many; and instanced draws are what the GPU culls against the scene depth, so the
    // copies hidden behind other geometry drop out). Copies keep submission order inside a group (their instance
    // indices stay put from frame to frame: the motion vectors pair them by index); the group draws where its
    // nearest copy would have.
    // On a device that culls on the GPU (frustum + depth: IRenderDevice::GpuCulls), every opaque plain draw goes this
    // way, single ones too, and copies off screen are kept: the GPU drops them, unique meshes hidden behind walls
    // drop out like repeated ones, and each list keeps the same instances in the same order from frame to frame
    // (what the motion vectors pair by index) while the camera turns.
    std::unordered_map<const Candidate*, std::vector<const Candidate*>> groups; // first member -> all members
    std::unordered_map<const Candidate*, const Candidate*> leader;            // member -> first member
    const bool gpuCulls = autoInstancing && m_view.gpuCulling && m_device.GpuCulls();
    if (autoInstancing) {
        std::unordered_map<std::uint64_t, std::vector<const Candidate*>> byKey;
        for (const Candidate& c : m_candidates) { // (submission order)
            const Draw3D& d = c.draw;
            if (!(c.visible || gpuCulls) || c.skinned || d.instanceCount != 0 || d.jointCount != 0 || d.vat || d.material.alpha == Material3D::Alpha::Blend || d.material.toon.enabled) { continue; }
            std::uint64_t h = 1469598103934665603ull ^ d.mesh.value;
            const auto* bytes = reinterpret_cast<const unsigned char*>(&d.material);
            for (std::size_t i = 0; i < sizeof(Material3D); ++i) { h = (h ^ bytes[i]) * 1099511628211ull; }
            auto& list = byKey[h];
            // (a hash collision only splits a group: members must match the first one exactly)
            if (!list.empty() && (list.front()->draw.mesh.value != d.mesh.value || std::memcmp(&list.front()->draw.material, &d.material, sizeof(Material3D)) != 0)) { continue; }
            list.push_back(&c);
        }
        for (auto& [key, list] : byKey) {
            if (list.size() < 2 && !gpuCulls) { continue; }
            for (const Candidate* m : list) { leader[m] = list.front(); }
            groups[list.front()] = std::move(list);
        }
    }
    for (const Candidate* c : opaque) {
        const auto l = leader.find(c);
        if (l == leader.end()) { m_view.draws.push_back(c->draw); continue; }
        auto g = groups.find(l->second);
        if (g == groups.end()) { continue; } // (this group was already drawn at its nearest member)
        Draw3D d = g->first->draw;
        d.world = Mat4{};
        d.firstInstance = std::uint32_t(m_view.instances.size()), d.instanceCount = std::uint32_t(g->second.size());
        for (const Candidate* m : g->second) { m_view.instances.push_back(m->draw.world); }
        m_view.draws.push_back(d);
        m_stats.autoInstanced += d.instanceCount;
        groups.erase(g);
    }
    for (const Candidate& c : m_candidates) { // groups with no copy on screen (GpuCulls): still drawn, the GPU culls them
        if (groups.empty()) { break; }
        auto g = groups.find(&c);
        if (g == groups.end()) { continue; }
        Draw3D d = c.draw;
        d.world = Mat4{};
        d.firstInstance = std::uint32_t(m_view.instances.size()), d.instanceCount = std::uint32_t(g->second.size());
        for (const Candidate* m : g->second) { m_view.instances.push_back(m->draw.world); }
        m_view.draws.push_back(d);
        groups.erase(g);
    }
    for (const Candidate* c : blended) { m_view.draws.push_back(c->draw); }
    m_stats.drawn += std::uint32_t(m_view.draws.size());
    if (m_view.rayTracing.shadows || m_view.rayTracing.reflections) { // (not frustum-culled: rays leave the screen)
        for (const Candidate& c : m_candidates) { m_view.rtDraws.push_back(c.draw); }
    }
    // Splat clouds far to near (each cloud sorts its own splats on the device).
    std::sort(m_splatCandidates.begin(), m_splatCandidates.end(), [](const SplatCandidate& a, const SplatCandidate& b) { return a.depth > b.depth; });
    for (const SplatCandidate& s : m_splatCandidates) { m_view.splats.push_back(s.draw); }
    m_splatCandidates.clear();
    if (m_view.target.IsValid() && m_device.Supports3D()) { m_views.push_back(std::move(m_view)); }
    m_candidates.clear();
}

void Renderer3D::TakeViews(std::vector<View3D>& out) {
    if (m_open) { EndView(); }
    m_bakedThisFrame = false;
    out.clear();
    out.swap(m_views);
    m_lastStats = m_stats;
    m_stats = {};
}

} // namespace macro
