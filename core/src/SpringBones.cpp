#include "macro/core/SpringBones.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace macro {

namespace {
std::string Lower(std::string s) {
    for (char& c : s) { c = char(std::tolower(static_cast<unsigned char>(c))); }
    return s;
}
Vec3 Origin(const Mat4& m) { return {m.m[3][0], m.m[3][1], m.m[3][2]}; }
float Len(Vec3 v) { return std::sqrt(Dot(v, v)); }
/// Shortest rotation taking unit a to unit b.
Quat FromTo(Vec3 a, Vec3 b) {
    const float d = Dot(a, b);
    if (d < -0.9999f) { // opposite: any perpendicular axis
        Vec3 axis = Cross(Vec3{1, 0, 0}, a);
        if (Dot(axis, axis) < 1e-6f) { axis = Cross(Vec3{0, 1, 0}, a); }
        return Quat::AxisAngle(axis, 3.14159265f);
    }
    const Vec3 c = Cross(a, b);
    return Quat{c.x, c.y, c.z, 1.0f + d}.Normalized();
}
Vec3 ClosestOnSegment(Vec3 p, Vec3 a, Vec3 b) {
    const Vec3 ab = b - a;
    const float t = std::clamp(Dot(p - a, ab) / std::max(Dot(ab, ab), 1e-9f), 0.0f, 1.0f);
    return a + ab * t;
}
} // namespace

void SpringBones::Setup(const gltf::Model& model, std::vector<std::string> patterns, const SpringBoneSettings& s) {
    settings = s;
    m_bones.clear(), m_colliders.clear(), m_chains.clear(), m_started = false;
    for (std::string& p : patterns) { p = Lower(p); }
    auto matches = [&](int n) {
        const std::string name = Lower(model.nodes[std::size_t(n)].name);
        return std::any_of(patterns.begin(), patterns.end(), [&](const std::string& p) { return name.find(p) != std::string::npos; });
    };
    auto firstChild = [&](int n) { const auto& c = model.nodes[std::size_t(n)].children; return c.empty() ? -1 : c[0]; };
    // depth-first from the roots, so parents come before children
    std::vector<int> stack;
    for (std::size_t n = 0; n < model.nodes.size(); ++n) { if (model.nodes[n].parent < 0) { stack.push_back(int(n)); } }
    while (!stack.empty()) {
        const int n = stack.back();
        stack.pop_back();
        const gltf::Node& node = model.nodes[std::size_t(n)];
        const int child = firstChild(n);
        if (matches(n) && child >= 0) {
            const float length = Len(model.nodes[std::size_t(child)].translation);
            if (length > 1e-4f) {
                Bone b{n, child, length, {}, {}, {}};
                // a chain starts where the parent is not a chain bone; its settings come from the first bone's name
                const int parent = node.parent;
                auto parentBone = std::find_if(m_bones.begin(), m_bones.end(), [&](const Bone& x) { return x.node == parent; });
                if (parentBone == m_bones.end()) {
                    b.chain = int(m_chains.size());
                    const std::string lower = Lower(node.name);
                    for (std::size_t o = 0; o < overrides.size(); ++o) {
                        if (!overrides[o].pattern.empty() && lower.find(Lower(overrides[o].pattern)) != std::string::npos) { b.override = int(o); break; }
                    }
                    m_chains.push_back({{node.name, 0, false}, int(m_bones.size()), int(m_bones.size()), {}});
                } else {
                    b.chain = parentBone->chain, b.override = parentBone->override;
                }
                m_chains[std::size_t(b.chain)].last = int(m_bones.size());
                m_bones.push_back(b);
            }
        }
        const std::string name = Lower(node.name);
        if (child >= 0 && !matches(n)) {
            for (const char* key : {"upperleg", "lowerleg", "upper_leg", "lower_leg", "thigh", "calf", "shin", "knee", "hips", "spine", "chest", "upperarm", "upper_arm", "lowerarm"}) {
                if (name.find(key) != std::string::npos && name.find("twist") == std::string::npos) {
                    const float length = Len(model.nodes[std::size_t(child)].translation);
                    m_colliders.push_back({n, child, std::clamp(length * 0.35f, 0.03f, 0.15f)});
                    break;
                }
            }
        }
        for (auto it = node.children.rbegin(); it != node.children.rend(); ++it) { stack.push_back(*it); }
    }
}

void SpringBones::Update(gltf::Model& model, float dt, const Mat4& world) {
    if (m_bones.empty() || dt <= 0) { return; }
    // world rotations without scale: parents' local rotations composed (computed on demand, memoised). The buffers
    // are members reused every step (no per-frame allocation); assign re-stamps `known`.
    m_rotWorld.resize(model.nodes.size());
    m_knownWorld.assign(model.nodes.size(), 0);
    std::vector<Quat>& rot = m_rotWorld;
    std::vector<char>& known = m_knownWorld;
    auto worldRot = [&](auto&& self, int n) -> Quat {
        if (known[std::size_t(n)]) { return rot[std::size_t(n)]; }
        const gltf::Node& node = model.nodes[std::size_t(n)];
        const Quat r = node.parent < 0 ? node.rotation : self(self, node.parent) * node.rotation;
        known[std::size_t(n)] = 1, rot[std::size_t(n)] = r;
        return r;
    };
    auto at = [&](int n) { return world.TransformPoint(Origin(model.nodes[std::size_t(n)].world)); };
    const Mat4 inverse = world.Inverse();
    for (ChainData& c : m_chains) { c.state.angle = 0; }
    for (Bone& b : m_bones) {
        const SpringBoneSettings& bs = b.override >= 0 && std::size_t(b.override) < overrides.size() ? overrides[std::size_t(b.override)].settings : settings;
        const float stiffness = std::clamp(bs.stiffness, 0.0f, 1.0f), keep = 1.0f - std::clamp(bs.drag, 0.0f, 1.0f);
        const Vec3 gravity{0, -bs.gravity * dt * dt, 0};
        ChainData* chain = b.chain >= 0 ? &m_chains[std::size_t(b.chain)] : nullptr;
        // head: where the (already updated) parent chain puts it now
        const gltf::Node& node = model.nodes[std::size_t(b.node)];
        const Mat4 parentWorld = node.parent >= 0 ? model.nodes[std::size_t(node.parent)].world : Mat4::Identity();
        const Mat4 local = Mat4::Translation(node.translation) * Mat4::Rotation(node.rotation) * Mat4::Scale(node.scale);
        model.nodes[std::size_t(b.node)].world = parentWorld * local;
        known[std::size_t(b.node)] = 0;
        const Vec3 head = at(b.node);
        const Vec3 animated = world.TransformPoint(model.nodes[std::size_t(b.node)].world.TransformPoint(model.nodes[std::size_t(b.child)].translation));
        if (!m_started) { b.tip = b.previous = b.previousAnimated = animated; }
        // Verlet: inertia relative to the attachment (damped: a moving body drags its chains behind instead of the
        // chains running ahead), a spring towards the animated tip, gravity; then bone length and colliders
        const Vec3 relative = (b.tip - b.previous) - (animated - b.previousAnimated);
        b.previousAnimated = animated;
        Vec3 next = b.tip + relative * keep + (animated - b.tip) * stiffness + gravity;
        Vec3 d = next - head;
        float l = Len(d);
        const float length = Len(animated - head);
        next = l > 1e-6f ? head + d * (length / l) : animated;
        if (chain && chain->state.grabbed) { // held: the chain points at the grab target (its last tip on it, if in reach)
            const Vec3 toTarget = chain->target - head;
            if (Len(toTarget) > 1e-6f) { next = head + toTarget * (length / Len(toTarget)); }
        }
        for (const Collider& c : m_colliders) {
            const Vec3 a = at(c.node), e = at(c.child);
            const Vec3 q = ClosestOnSegment(next, a, e);
            const Vec3 off = next - q;
            const float r = c.radius + bs.radius, dist = Len(off);
            if (dist < r && dist > 1e-6f) { next = q + off * (r / dist); }
        }
        if (collisionWorld) { // the world (floors, walls, tables): the tip stops where the swept sphere hits
            Vec3 centre, normal;
            if (collisionWorld->SphereCast(head, next, bs.radius, centre, normal)) { next = centre + normal * 1e-3f; }
        }
        d = next - head, l = Len(d);
        next = l > 1e-6f ? head + d * (length / l) : animated;
        const Vec3 animDir = length > 1e-6f ? (animated - head) * (1.0f / length) : Vec3{0, -1, 0};
        Vec3 dir = (next - head) * (1.0f / std::max(length, 1e-6f));
        float angle = std::acos(std::clamp(Dot(animDir, dir), -1.0f, 1.0f));
        if (bs.maxAngle > 0 && angle > bs.maxAngle && !(chain && chain->state.grabbed)) { // limit cone about the animated direction
            Vec3 axis = Cross(animDir, dir);
            const float al = Len(axis);
            axis = al > 1e-6f ? axis * (1.0f / al) : (std::fabs(animDir.y) < 0.9f ? Cross(animDir, Vec3{0, 1, 0}).Normalized() : Vec3{1, 0, 0});
            dir = animDir * std::cos(bs.maxAngle) + Cross(axis, animDir) * std::sin(bs.maxAngle);
            next = head + dir * length, angle = bs.maxAngle;
        }
        if (chain) { chain->state.angle = std::max(chain->state.angle, angle / 3.14159265f); }
        b.previous = b.tip, b.tip = next;
        // turn the bone: rotate its animated direction onto the simulated one (in world space), back to local
        const Vec3 headM = inverse.TransformPoint(head);
        const Vec3 from = (inverse.TransformPoint(animated) - headM).Normalized(), to = (inverse.TransformPoint(next) - headM).Normalized(); // (model space)
        const Quat delta = FromTo(from, to);
        const Quat parentRot = node.parent >= 0 ? worldRot(worldRot, node.parent) : Quat{};
        const Quat newWorld = delta * (parentRot * node.rotation);
        gltf::Node& mutableNode = model.nodes[std::size_t(b.node)];
        mutableNode.rotation = (parentRot.Conjugate() * newWorld).Normalized();
        mutableNode.world = parentWorld * Mat4::Translation(mutableNode.translation) * Mat4::Rotation(mutableNode.rotation) * Mat4::Scale(mutableNode.scale);
        rot[std::size_t(b.node)] = parentRot * mutableNode.rotation, known[std::size_t(b.node)] = 1;
        // the children's worlds follow (the next bone of the chain reads its parent's)
        for (int ch : mutableNode.children) {
            gltf::Node& cn = model.nodes[std::size_t(ch)];
            cn.world = mutableNode.world * Mat4::Translation(cn.translation) * Mat4::Rotation(cn.rotation) * Mat4::Scale(cn.scale);
        }
    }
    m_started = true;
    gltf::UpdateWorld(model); // (everything else under the chains)
}

int SpringBones::FindChain(std::string_view name) const {
    const std::string want = Lower(std::string(name));
    for (std::size_t i = 0; i < m_chains.size(); ++i) {
        if (Lower(m_chains[i].state.name).find(want) != std::string::npos) { return int(i); }
    }
    return -1;
}
void SpringBones::Grab(int chain, Vec3 target) {
    if (chain < 0 || std::size_t(chain) >= m_chains.size()) { return; }
    m_chains[std::size_t(chain)].state.grabbed = true, m_chains[std::size_t(chain)].target = target;
}
void SpringBones::Release(int chain) {
    if (chain >= 0 && std::size_t(chain) < m_chains.size()) { m_chains[std::size_t(chain)].state.grabbed = false; }
}

} // namespace macro
