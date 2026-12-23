#include "macro/core/anim/Contacts.hpp"

#include <algorithm>
#include <cmath>

namespace macro::anim {

float SegmentDistance(Vec3 p1, Vec3 q1, Vec3 p2, Vec3 q2) {
    // Closest points of two segments (Ericson, Real-Time Collision Detection 5.1.9).
    const Vec3 d1 = q1 - p1, d2 = q2 - p2, r = p1 - p2;
    const float a = Dot(d1, d1), e = Dot(d2, d2), f = Dot(d2, r);
    float s = 0, t = 0;
    if (a <= 1e-12f && e <= 1e-12f) { return (p1 - p2).Length(); }
    if (a <= 1e-12f) { t = std::clamp(f / e, 0.0f, 1.0f); }
    else {
        const float c = Dot(d1, r);
        if (e <= 1e-12f) { s = std::clamp(-c / a, 0.0f, 1.0f); }
        else {
            const float b = Dot(d1, d2), denom = a * e - b * b;
            s = denom > 1e-12f ? std::clamp((b * f - c * e) / denom, 0.0f, 1.0f) : 0.0f;
            t = (b * s + f) / e;
            if (t < 0) { t = 0, s = std::clamp(-c / a, 0.0f, 1.0f); }
            else if (t > 1) { t = 1, s = std::clamp((b - c) / a, 0.0f, 1.0f); }
        }
    }
    return ((p1 + d1 * s) - (p2 + d2 * t)).Length();
}

namespace {
bool Shares(const std::vector<std::string>& a, const std::vector<std::string>& b) {
    for (const std::string& x : a) {
        for (const std::string& y : b) {
            if (x == y) { return true; }
        }
    }
    return false;
}
struct Bound { Vec3 c; float r; };
Bound BoundOf(const ContactShape& s) { return {(s.a + s.b) * 0.5f, (s.b - s.a).Length() * 0.5f + s.radius}; }
} // namespace

void ContactSystem::RemoveOwner(std::uint32_t owner) {
    std::erase_if(m_senders, [&](const ContactSender& s) { return s.owner == owner; });
    for (std::size_t i = m_receivers.size(); i-- > 0;) {
        if (m_receivers[i].owner == owner) { m_receivers.erase(m_receivers.begin() + std::ptrdiff_t(i)), m_states.erase(m_states.begin() + std::ptrdiff_t(i)); }
    }
}

void ContactSystem::Update(const std::function<Params*(std::uint32_t)>& params) {
    m_pairs = 0;
    std::vector<Bound> senderBounds(m_senders.size());
    for (std::size_t i = 0; i < m_senders.size(); ++i) { senderBounds[i] = BoundOf(m_senders[i].shape); }
    for (std::size_t ri = 0; ri < m_receivers.size(); ++ri) {
        const ContactReceiver& r = m_receivers[ri];
        State& st = m_states[ri];
        const bool was = st.touching;
        st = {};
        if (r.enabled) {
            const Bound rb = BoundOf(r.shape);
            for (std::size_t si = 0; si < m_senders.size(); ++si) {
                const ContactSender& s = m_senders[si];
                if (!s.enabled) { continue; }
                const bool self = s.owner == r.owner;
                if ((self && !r.allowSelf) || (!self && !r.allowOthers)) { continue; }
                const Bound& sb = senderBounds[si];
                if ((sb.c - rb.c).Length() > sb.r + rb.r) { continue; } // (bounding spheres apart)
                if (!Shares(r.tags, s.tags)) { continue; }
                ++m_pairs;
                const float d = SegmentDistance(r.shape.a, r.shape.b, s.shape.a, s.shape.b);
                if (d > r.shape.radius + s.shape.radius) { continue; }
                // proximity: how far the sender's surface reaches into the receiver (0 at its edge, 1 at its core)
                const float p = std::clamp(1.0f - std::max(d - s.shape.radius, 0.0f) / std::max(r.shape.radius, 1e-6f), 0.0f, 1.0f);
                if (!st.touching || p > st.proximity) { st.proximity = p, st.sender = int(si), st.relativeVelocity = s.velocity; }
                st.touching = true;
            }
        }
        Params* out = params ? params(r.owner) : nullptr;
        if (!out || r.param.empty()) { continue; }
        switch (r.mode) {
        case ContactReceiver::Mode::Constant: out->SetBool(r.param, st.touching); break;
        case ContactReceiver::Mode::OnEnter: if (st.touching && !was) { out->SetTrigger(r.param); } break;
        case ContactReceiver::Mode::Proximity: out->SetFloat(r.param, st.proximity); break;
        }
    }
}

std::vector<int> StandardContacts(ContactSystem& contacts, const PoseEditor& pose, const HumanoidRig& rig, std::uint32_t owner, float scale) {
    std::vector<int> ids;
    auto add = [&](int bone, int to, float radius, std::vector<std::string> tags) {
        if (bone < 0) { return; }
        ContactSender s;
        s.shape.a = pose.Position(bone), s.shape.b = to >= 0 ? pose.Position(to) : s.shape.a, s.shape.radius = radius * scale;
        s.tags = std::move(tags), s.owner = owner;
        ids.push_back(contacts.AddSender(std::move(s)));
    };
    add(rig.head, -1, 0.11f, {"Head"});
    add(rig.hips, rig.chest >= 0 ? rig.chest : rig.spine, 0.15f, {"Torso"});
    add(rig.hand[0], -1, 0.06f, {"Hand", "HandL"});
    add(rig.hand[1], -1, 0.06f, {"Hand", "HandR"});
    add(rig.foot[0], rig.toes[0], 0.06f, {"Foot", "FootL"});
    add(rig.foot[1], rig.toes[1], 0.06f, {"Foot", "FootR"});
    return ids;
}

} // namespace macro::anim
