#include "macro/core/anim/AnimGraph.hpp"

#include <algorithm>
#include <cmath>

namespace macro::anim {

// ---- ClipNode ------------------------------------------------------------------------------------------

void ClipNode::Update(Context&, float dt) {
    if (!m_clip) { return; }
    m_time += dt * m_speed;
    if (!m_loop) { m_time = std::min(m_time, m_clip->duration); }
    else if (m_clip->duration > 0) { m_time = std::fmod(m_time, m_clip->duration); if (m_time < 0) { m_time += m_clip->duration; } }
}

float ClipNode::NormalizedTime() const { return m_clip && m_clip->duration > 0 ? m_time / m_clip->duration : 0.0f; }

NodePtr Clip(const gltf::Model& model, std::string_view name, float speed, bool loop) {
    for (const gltf::Animation& a : model.animations) {
        if (a.name == name) { return std::make_shared<ClipNode>(&a, speed, loop); }
    }
    return std::make_shared<ClipNode>(nullptr, speed, loop);
}

// ---- BlendSpace1D --------------------------------------------------------------------------------------

BlendSpace1D::BlendSpace1D(std::string parameter, std::vector<Point> points, bool sync) : m_param(std::move(parameter)), m_points(std::move(points)), m_sync(sync) {
    std::sort(m_points.begin(), m_points.end(), [](const Point& a, const Point& b) { return a.value < b.value; });
}

void BlendSpace1D::Weights(float value, std::size_t& a, std::size_t& b, float& t) const {
    a = b = 0, t = 0;
    if (m_points.size() < 2 || value <= m_points.front().value) { return; }
    if (value >= m_points.back().value) { a = b = m_points.size() - 1; return; }
    for (std::size_t i = 0; i + 1 < m_points.size(); ++i) {
        if (value <= m_points[i + 1].value) {
            a = i, b = i + 1;
            const float span = m_points[b].value - m_points[a].value;
            t = span > 0 ? (value - m_points[a].value) / span : 0.0f;
            return;
        }
    }
}

void BlendSpace1D::Update(Context& ctx, float dt) {
    if (m_points.empty()) { return; }
    std::size_t a, b;
    float t;
    Weights(ctx.params.Float(m_param), a, b, t);
    if (!m_sync) {
        m_points[a].node->Update(ctx, dt);
        if (b != a) { m_points[b].node->Update(ctx, dt); }
        return;
    }
    // One phase for all: its cycle length is the weighted mix of the two clips' lengths.
    const float da = m_points[a].node->Duration(), db = m_points[b].node->Duration();
    m_duration = da + (db - da) * t;
    // Past the last point (faster than the run clip) the cycle speeds up with the parameter instead of staying put.
    const float last = m_points.back().value, value = ctx.params.Float(m_param);
    const float rate = last > 0 && value > last ? value / last : 1.0f;
    if (m_duration > 0) { m_phase = std::fmod(m_phase + dt * rate / m_duration, 1.0f); }
    for (Point& p : m_points) { p.node->SetNormalizedTime(m_phase); }
}

void BlendSpace1D::SetNormalizedTime(float t) {
    m_phase = t;
    for (Point& p : m_points) { p.node->SetNormalizedTime(t); }
}

void BlendSpace1D::Evaluate(Context& ctx, Pose& out) {
    if (m_points.empty()) { return; }
    std::size_t a, b;
    float t;
    Weights(ctx.params.Float(m_param), a, b, t);
    m_scratch = out; // both children start from the same incoming pose
    m_points[a].node->Evaluate(ctx, out);
    if (b != a && t > 0) {
        m_points[b].node->Evaluate(ctx, m_scratch);
        Blend(out, m_scratch, t, out);
    }
}

// ---- BlendSpace2D --------------------------------------------------------------------------------------

BlendSpace2D::BlendSpace2D(std::string parameterX, std::string parameterY, std::vector<Point> points)
    : m_px(std::move(parameterX)), m_py(std::move(parameterY)), m_points(std::move(points)) {}

std::vector<float> BlendSpace2D::Weights(float x, float y) const {
    std::vector<float> w(m_points.size(), 0.0f);
    float sum = 0;
    for (std::size_t i = 0; i < m_points.size(); ++i) {
        const float dx = x - m_points[i].x, dy = y - m_points[i].y, d2 = dx * dx + dy * dy;
        if (d2 < 1e-8f) { std::fill(w.begin(), w.end(), 0.0f), w[i] = 1.0f; return w; } // exactly on a point
        w[i] = 1.0f / (d2 * d2); // inverse distance, power 4: neighbours dominate, far points fade out quickly
        sum += w[i];
    }
    for (float& v : w) { v /= sum; }
    return w;
}

void BlendSpace2D::Update(Context& ctx, float dt) {
    m_weights = Weights(ctx.params.Float(m_px), ctx.params.Float(m_py));
    m_duration = 0;
    for (std::size_t i = 0; i < m_points.size(); ++i) { m_duration += m_weights[i] * m_points[i].node->Duration(); }
    if (m_duration > 0) { m_phase = std::fmod(m_phase + dt / m_duration, 1.0f); }
    for (Point& p : m_points) { p.node->SetNormalizedTime(m_phase); }
}

void BlendSpace2D::Evaluate(Context& ctx, Pose& out) {
    if (m_weights.size() != m_points.size()) { m_weights = Weights(ctx.params.Float(m_px), ctx.params.Float(m_py)); }
    // Running blend: accumulate each child into the result with weight w / (sum so far).
    const Pose incoming = out;
    float total = 0;
    for (std::size_t i = 0; i < m_points.size(); ++i) {
        if (m_weights[i] < 1e-3f) { continue; }
        m_scratch = incoming;
        m_points[i].node->Evaluate(ctx, m_scratch);
        total += m_weights[i];
        if (total == m_weights[i]) { out = m_scratch; }
        else { Blend(out, m_scratch, m_weights[i] / total, out); }
    }
}

// ---- StateMachine --------------------------------------------------------------------------------------

int StateMachine::AddState(std::string name, NodePtr node, float speed) {
    m_states.push_back({std::move(name), std::move(node), speed});
    return int(m_states.size()) - 1;
}

bool StateMachine::Holds(Context& ctx, const Transition& t) const {
    if (t.exitTime >= 0 && m_states[std::size_t(m_current)].node->NormalizedTime() < t.exitTime &&
        !(m_states[std::size_t(m_current)].node->Duration() == 0)) {
        return false;
    }
    for (const Condition& c : t.conditions) {
        const float v = ctx.params.Float(c.param);
        switch (c.op) {
            case Condition::Op::Greater: if (!(v > c.value)) { return false; } break;
            case Condition::Op::Less: if (!(v < c.value)) { return false; } break;
            case Condition::Op::IsTrue: if (v == 0) { return false; } break;
            case Condition::Op::IsFalse: if (v != 0) { return false; } break;
            case Condition::Op::Trigger: if (!ctx.params.Trigger(c.param)) { return false; } break;
        }
    }
    return true;
}

void StateMachine::Update(Context& ctx, float dt) {
    if (m_states.empty()) { return; }
    m_dt = dt;
    // A transition may start when no cross-fade is running (an inertialized one may also interrupt: it only ever
    // evaluates one state, and the offset from what was shown absorbs the switch).
    if (m_previous < 0) {
        for (const Transition& t : m_transitions) {
            if ((t.from != m_current && t.from != -1) || t.to == m_current || !Holds(ctx, t)) { continue; }
            for (const Condition& c : t.conditions) {
                if (c.op == Condition::Op::Trigger) { ctx.params.ConsumeTrigger(c.param); }
            }
            m_previous = m_current, m_current = t.to, m_fade = 0, m_fadeDuration = std::max(t.duration, 0.0f);
            m_states[std::size_t(m_current)].node->Reset();
            if (t.inertialize && m_fadeDuration > 0) { m_previous = -1, m_pendingInertialize = true, m_pendingHalflife = m_fadeDuration / 3.0f; }
            if (m_fadeDuration == 0) { m_previous = -1; }
            break;
        }
    }
    m_states[std::size_t(m_current)].node->Update(ctx, dt * m_states[std::size_t(m_current)].speed);
    if (m_previous >= 0) {
        m_states[std::size_t(m_previous)].node->Update(ctx, dt * m_states[std::size_t(m_previous)].speed); // keeps moving while fading out
        m_fade += dt;
        if (m_fade >= m_fadeDuration) { m_previous = -1; }
    }
}

void StateMachine::Evaluate(Context& ctx, Pose& out) {
    if (m_states.empty()) { return; }
    if (m_previous >= 0) {
        m_from = out;
        m_states[std::size_t(m_previous)].node->Evaluate(ctx, m_from);
        m_states[std::size_t(m_current)].node->Evaluate(ctx, out);
        const float t = m_fadeDuration > 0 ? std::clamp(m_fade / m_fadeDuration, 0.0f, 1.0f) : 1.0f;
        const float smooth = t * t * (3.0f - 2.0f * t); // ease in and out
        Blend(m_from, out, smooth, out);
    } else {
        m_states[std::size_t(m_current)].node->Evaluate(ctx, out);
    }
    if (!m_anyInertialize) { return; }
    if (m_pendingInertialize && !m_shown.empty()) {
        m_inertia.halflife = std::max(m_pendingHalflife, 1e-3f);
        m_inertia.Transition(m_shown, out, m_shownBefore.size() == m_shown.size() ? &m_shownBefore : nullptr, m_dt);
    }
    m_pendingInertialize = false;
    if (m_inertia.Active()) { m_inertia.Apply(out, m_dt); }
    m_shownBefore.swap(m_shown);
    m_shown = out; // (copy kept for the next switch: the pose as shown, offsets included)
}

float StateMachine::Duration() const { return m_states.empty() ? 0.0f : m_states[std::size_t(m_current)].node->Duration(); }
float StateMachine::NormalizedTime() const { return m_states.empty() ? 0.0f : m_states[std::size_t(m_current)].node->NormalizedTime(); }
void StateMachine::Reset() { ForceState(0); }
void StateMachine::ForceState(int state) {
    if (state < 0 || std::size_t(state) >= m_states.size()) { return; }
    m_current = state, m_previous = -1;
    m_states[std::size_t(state)].node->Reset();
}

// ---- LayerStack ----------------------------------------------------------------------------------------

void LayerStack::Update(Context& ctx, float dt) {
    if (m_base) { m_base->Update(ctx, dt); }
    for (Layer& l : m_layers) { l.node->Update(ctx, dt); }
}

void LayerStack::Evaluate(Context& ctx, Pose& out) {
    const Pose rest = out;
    if (m_base) { m_base->Evaluate(ctx, out); }
    for (Layer& l : m_layers) {
        const float w = std::clamp(l.weightParam.empty() ? l.weight : ctx.params.Float(l.weightParam), 0.0f, 1.0f);
        if (w <= 0) { continue; }
        m_scratch = rest;
        l.node->Evaluate(ctx, m_scratch);
        const BoneMask* mask = l.mask.weights.empty() ? nullptr : &l.mask;
        if (l.additive) { ApplyAdditive(out, m_scratch, l.reference.empty() ? rest : l.reference, w, mask); }
        else { Blend(out, m_scratch, w, out, mask); }
    }
}

// ---- Animator ------------------------------------------------------------------------------------------

void Animator::Update(float dt) {
    Context ctx{skeleton, params};
    if (root) { root->Update(ctx, dt * speed); }
    pose = skeleton.rest;
    if (root) { root->Evaluate(ctx, pose); }
    rootDelta = {};
    if (rootMotionBone >= 0 && std::size_t(rootMotionBone) < pose.size()) {
        Vec3& t = pose[std::size_t(rootMotionBone)].translation;
        const Vec3 now{t.x, 0, t.z};
        // A clip wrapping round jumps back: skip that frame's delta rather than teleporting the character.
        if (m_hasLastRoot && (now - m_lastRoot).Length() < 0.5f * std::max(1.0f, (now.Length() + m_lastRoot.Length()))) { rootDelta = now - m_lastRoot; }
        m_lastRoot = now, m_hasLastRoot = true;
        t.x = skeleton.rest[std::size_t(rootMotionBone)].translation.x, t.z = skeleton.rest[std::size_t(rootMotionBone)].translation.z; // in place
    }
}

} // namespace macro::anim
