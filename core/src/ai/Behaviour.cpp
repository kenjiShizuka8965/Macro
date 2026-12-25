#include "macro/core/ai/Behaviour.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <queue>

namespace macro::ai {

// --- blackboard -------------------------------------------------------------------------------------------------------
void Blackboard::Set(std::string_view key, Value v) {
    auto it = m_values.find(std::string(key));
    if (it != m_values.end() && it->second == v) { return; }
    if (it != m_values.end()) { it->second = v; } else { m_values.emplace(std::string(key), v); }
    ++m_version;
}
void Blackboard::Erase(std::string_view key) { if (m_values.erase(std::string(key))) { ++m_version; } }
const Blackboard::Value* Blackboard::Find(std::string_view key) const {
    const auto it = m_values.find(std::string(key));
    return it == m_values.end() ? nullptr : &it->second;
}
bool Blackboard::GetBool(std::string_view key, bool fallback) const {
    const Value* v = Find(key);
    return v && std::holds_alternative<bool>(*v) ? std::get<bool>(*v) : fallback;
}
std::int64_t Blackboard::GetInt(std::string_view key, std::int64_t fallback) const {
    const Value* v = Find(key);
    return v && std::holds_alternative<std::int64_t>(*v) ? std::get<std::int64_t>(*v) : fallback;
}
double Blackboard::GetNumber(std::string_view key, double fallback) const {
    const Value* v = Find(key);
    if (!v) { return fallback; }
    if (std::holds_alternative<double>(*v)) { return std::get<double>(*v); }
    if (std::holds_alternative<std::int64_t>(*v)) { return double(std::get<std::int64_t>(*v)); }
    return fallback;
}
Vec2 Blackboard::GetVec2(std::string_view key, Vec2 fallback) const {
    const Value* v = Find(key);
    return v && std::holds_alternative<Vec2>(*v) ? std::get<Vec2>(*v) : fallback;
}
Vec3 Blackboard::GetVec3(std::string_view key, Vec3 fallback) const {
    const Value* v = Find(key);
    return v && std::holds_alternative<Vec3>(*v) ? std::get<Vec3>(*v) : fallback;
}

const char* StatusName(Status s) { return s == Status::Success ? "success" : s == Status::Failure ? "failure" : "running"; }

// --- rules ------------------------------------------------------------------------------------------------------------
void RuleSet::Add(Rule rule) { m_rules.push_back(std::move(rule)); }

int RuleSet::Fire(Blackboard& bb) const {
    int best = -1;
    for (std::size_t i = 0; i < m_rules.size(); ++i) {
        if ((best < 0 || m_rules[i].priority > m_rules[std::size_t(best)].priority) && m_rules[i].when && m_rules[i].when(bb)) { best = int(i); }
    }
    if (best >= 0 && m_rules[std::size_t(best)].act) { m_rules[std::size_t(best)].act(bb); }
    return best;
}

// --- triggers ---------------------------------------------------------------------------------------------------------
int TriggerSet::AddVolume(Volume v) { m_volumes.push_back({std::move(v), {}, -1e30}); return int(m_volumes.size()) - 1; }

int TriggerSet::AddTimer(float seconds, bool repeat) {
    m_timers.push_back({m_nextTimer, std::max(seconds, 1e-4f), std::max(seconds, 0.0f), repeat, true});
    return m_nextTimer++;
}
void TriggerSet::CancelTimer(int id) { for (Timer& t : m_timers) { if (t.id == id) { t.active = false; } } }

std::size_t TriggerSet::Occupants(int volume) const { return m_volumes[std::size_t(volume)].inside.size(); }

const std::vector<TriggerSet::Event>& TriggerSet::Update(std::span<const Object> objects, float dt) {
    m_events.clear();
    m_time += dt;
    for (Timer& t : m_timers) {
        if (!t.active) { continue; }
        t.left -= dt;
        while (t.active && t.left <= 0.0f) {
            m_events.push_back({Kind::Timer, t.id, 0});
            if (t.repeat) { t.left += t.interval; } else { t.active = false; }
        }
    }
    m_timers.erase(std::remove_if(m_timers.begin(), m_timers.end(), [](const Timer& t) { return !t.active; }), m_timers.end());
    for (std::size_t vi = 0; vi < m_volumes.size(); ++vi) {
        VolumeState& vs = m_volumes[vi];
        const Volume& v = vs.v;
        std::vector<std::uint64_t> now;
        if (v.enabled) {
            for (const Object& o : objects) {
                if (!(o.tags & v.tags)) { continue; }
                const Vec3 d = o.position - v.centre;
                const bool in = v.radius > 0.0f ? d.LengthSquared() <= v.radius * v.radius
                                                : std::fabs(d.x) <= v.halfExtents.x && std::fabs(d.y) <= v.halfExtents.y && std::fabs(d.z) <= v.halfExtents.z;
                if (in) { now.push_back(o.id); }
            }
        }
        for (std::uint64_t id : vs.inside) {
            if (std::find(now.begin(), now.end(), id) == now.end()) { m_events.push_back({Kind::Exit, int(vi), id}); }
        }
        for (std::uint64_t id : now) {
            if (std::find(vs.inside.begin(), vs.inside.end(), id) != vs.inside.end()) { continue; }
            if (m_time - vs.lastFire < double(v.cooldown)) { continue; } // (cooling down: the entry is not announced)
            m_events.push_back({Kind::Enter, int(vi), id});
            vs.lastFire = m_time;
            if (v.once) { vs.v.enabled = false; }
        }
        vs.inside = std::move(now);
    }
    return m_events;
}

// --- behaviour trees --------------------------------------------------------------------------------------------------
BehaviourTree::Node BehaviourTree::Add(NodeData n) {
    m_nodes.push_back(std::move(n));
    m_root = int(m_nodes.size()) - 1; // (the last node built is the root unless SetRoot says otherwise)
    return m_root;
}
BehaviourTree::Node BehaviourTree::Sequence(std::initializer_list<Node> c) { return Add(Make(Kind::Sequence, c)); }
BehaviourTree::Node BehaviourTree::Selector(std::initializer_list<Node> c) { return Add(Make(Kind::Selector, c)); }
BehaviourTree::Node BehaviourTree::ReactiveSequence(std::initializer_list<Node> c) { return Add(Make(Kind::ReactiveSequence, c)); }
BehaviourTree::Node BehaviourTree::ReactiveSelector(std::initializer_list<Node> c) { return Add(Make(Kind::ReactiveSelector, c)); }
BehaviourTree::Node BehaviourTree::Parallel(std::initializer_list<Node> c, int successes) {
    NodeData n = Make(Kind::Parallel, c);
    n.param = std::clamp(successes, 1, int(std::min<std::size_t>(c.size(), 16)));
    n.children.resize(std::min<std::size_t>(n.children.size(), 16));
    return Add(std::move(n));
}
BehaviourTree::Node BehaviourTree::Inverter(Node c) { return Add(Make(Kind::Inverter, {c})); }
BehaviourTree::Node BehaviourTree::Succeeder(Node c) { return Add(Make(Kind::Succeeder, {c})); }
BehaviourTree::Node BehaviourTree::Repeat(Node c, int times) { NodeData n = Make(Kind::Repeat, {c}); n.param = times; return Add(std::move(n)); }
BehaviourTree::Node BehaviourTree::Retry(Node c, int attempts) { NodeData n = Make(Kind::Retry, {c}); n.param = std::max(attempts, 1); return Add(std::move(n)); }
BehaviourTree::Node BehaviourTree::Cooldown(Node c, float seconds) { NodeData n = Make(Kind::Cooldown, {c}); n.seconds = seconds; return Add(std::move(n)); }
BehaviourTree::Node BehaviourTree::Timeout(Node c, float seconds) { NodeData n = Make(Kind::Timeout, {c}); n.seconds = seconds; return Add(std::move(n)); }
BehaviourTree::Node BehaviourTree::Wait(float seconds) { NodeData n = Make(Kind::Wait, {}); n.seconds = seconds; return Add(std::move(n)); }
BehaviourTree::Node BehaviourTree::Check(Condition c, std::string name) { NodeData n = Make(Kind::Check, {}); n.condition = std::move(c), n.name = std::move(name); return Add(std::move(n)); }
BehaviourTree::Node BehaviourTree::Do(Action a, std::string name) { NodeData n = Make(Kind::Do, {}); n.action = std::move(a), n.name = std::move(name); return Add(std::move(n)); }
BehaviourTree::Node BehaviourTree::IsSet(std::string key) {
    std::string label = key;
    return Check([key = std::move(key)](BtContext& c) { return c.bb.GetBool(key); }, std::move(label));
}

BehaviourTree::State BehaviourTree::MakeState() const {
    State s;
    s.timer.assign(m_nodes.size(), 0.0f), s.counter.assign(m_nodes.size(), 0);
    s.last.assign(m_nodes.size(), Status::Failure), s.ran.assign(m_nodes.size(), 0), s.ready.assign(m_nodes.size(), -1e30);
    return s;
}

void BehaviourTree::Reset(Node n, State& s) const {
    s.counter[std::size_t(n)] = 0, s.timer[std::size_t(n)] = 0.0f;
    for (Node c : m_nodes[std::size_t(n)].children) { Reset(c, s); }
}

Status BehaviourTree::Tick(State& s, BtContext& ctx) const {
    if (m_root < 0 || s.counter.size() != m_nodes.size()) { return Status::Failure; }
    std::fill(s.ran.begin(), s.ran.end(), 0);
    s.clock += ctx.dt;
    return Run(m_root, s, ctx);
}

Status BehaviourTree::Run(Node n, State& s, BtContext& ctx) const {
    const NodeData& d = m_nodes[std::size_t(n)];
    int& count = s.counter[std::size_t(n)];
    float& timer = s.timer[std::size_t(n)];
    const auto& kids = d.children;
    Status r = Status::Failure;
    switch (d.kind) {
    case Kind::Sequence:
    case Kind::Selector: {
        const Status stop = d.kind == Kind::Sequence ? Status::Failure : Status::Success;
        r = d.kind == Kind::Sequence ? Status::Success : Status::Failure;
        while (count < int(kids.size())) {
            const Status c = Run(kids[std::size_t(count)], s, ctx);
            if (c == Status::Running) { r = Status::Running; break; }
            if (c == stop) { r = stop; break; }
            ++count;
        }
        if (r != Status::Running) { Reset(n, s); }
        break;
    }
    case Kind::ReactiveSequence:
    case Kind::ReactiveSelector: {
        const Status stop = d.kind == Kind::ReactiveSequence ? Status::Failure : Status::Success;
        r = d.kind == Kind::ReactiveSequence ? Status::Success : Status::Failure;
        for (std::size_t i = 0; i < kids.size(); ++i) {
            const Status c = Run(kids[i], s, ctx);
            if (c == Status::Running || c == stop) {
                for (std::size_t j = i + 1; j < kids.size(); ++j) { Reset(kids[j], s); } // (an earlier child took over: halt the later ones)
                r = c;
                break;
            }
        }
        break;
    }
    case Kind::Parallel: {
        int successes = 0, failures = 0;
        for (std::size_t i = 0; i < kids.size(); ++i) {
            const int okBit = 1 << i, failBit = 1 << (i + 16);
            if (!(count & (okBit | failBit))) {
                const Status c = Run(kids[i], s, ctx);
                if (c == Status::Success) { count |= okBit; } else if (c == Status::Failure) { count |= failBit; }
            }
            successes += (count & okBit) ? 1 : 0, failures += (count & failBit) ? 1 : 0;
        }
        r = successes >= d.param ? Status::Success : failures > int(kids.size()) - d.param ? Status::Failure : Status::Running;
        if (r != Status::Running) { Reset(n, s); }
        break;
    }
    case Kind::Inverter: {
        const Status c = Run(kids[0], s, ctx);
        r = c == Status::Running ? c : c == Status::Success ? Status::Failure : Status::Success;
        break;
    }
    case Kind::Succeeder: r = Run(kids[0], s, ctx) == Status::Running ? Status::Running : Status::Success; break;
    case Kind::Repeat: {
        const Status c = Run(kids[0], s, ctx);
        if (c == Status::Running) { r = c; break; }
        if (c == Status::Failure) { Reset(n, s); r = Status::Failure; break; }
        ++count;
        Reset(kids[0], s);
        if (d.param > 0 && count >= d.param) { Reset(n, s); r = Status::Success; } else { r = Status::Running; } // (one round per tick)
        break;
    }
    case Kind::Retry: {
        const Status c = Run(kids[0], s, ctx);
        if (c != Status::Failure) { if (c == Status::Success) { Reset(n, s); } r = c; break; }
        ++count;
        Reset(kids[0], s);
        if (count >= d.param) { Reset(n, s); r = Status::Failure; } else { r = Status::Running; }
        break;
    }
    case Kind::Cooldown: { // `ready` survives Reset: an interrupted branch still waits out its cooldown
        double& readyAt = s.ready[std::size_t(n)];
        if (s.clock < readyAt) { r = Status::Failure; break; }
        r = Run(kids[0], s, ctx);
        if (r != Status::Running) { readyAt = s.clock + double(d.seconds); }
        break;
    }
    case Kind::Timeout: {
        if (count == 0) { count = 1, timer = float(s.clock); }
        r = Run(kids[0], s, ctx);
        if (r == Status::Running && float(s.clock) - timer > d.seconds) { Reset(n, s); r = Status::Failure; }
        else if (r != Status::Running) { count = 0; }
        break;
    }
    case Kind::Wait:
        if (count == 0) { count = 1, timer = float(s.clock) - ctx.dt; } // (the tick that starts it counts)
        if (float(s.clock) - timer >= d.seconds - 1e-6f) { count = 0; r = Status::Success; } else { r = Status::Running; }
        break;
    case Kind::Check: r = d.condition && d.condition(ctx) ? Status::Success : Status::Failure; break;
    case Kind::Do: r = d.action ? d.action(ctx) : Status::Failure; break;
    }
    s.last[std::size_t(n)] = r, s.ran[std::size_t(n)] = 1;
    return r;
}

std::string BehaviourTree::Trace(const State& s) const {
    static const char* kNames[] = {"sequence", "selector", "reactive sequence", "reactive selector", "parallel", "inverter", "succeeder", "repeat", "retry", "cooldown", "timeout", "wait", "check", "do"};
    std::string out;
    auto walk = [&](auto&& self, Node n, int depth) -> void {
        if (n < 0 || std::size_t(n) >= m_nodes.size() || !s.ran[std::size_t(n)]) { return; }
        const NodeData& d = m_nodes[std::size_t(n)];
        out += std::string(std::size_t(depth) * 2, ' ') + kNames[int(d.kind)] + (d.name.empty() ? "" : " " + d.name) + ": " + StatusName(s.last[std::size_t(n)]) + "\n";
        for (Node c : d.children) { self(self, c, depth + 1); }
    };
    walk(walk, m_root, 0);
    return out;
}

// --- utility ----------------------------------------------------------------------------------------------------------
float Consideration::Score(const Blackboard& bb) const {
    const float x = input ? input(bb) : 0.0f;
    float t = max != min ? std::clamp((x - min) / (max - min), 0.0f, 1.0f) : (x >= max ? 1.0f : 0.0f);
    switch (curve) {
    case Curve::Linear: break;
    case Curve::Quadratic: t = t * t; break;
    case Curve::Root: t = std::sqrt(t); break;
    case Curve::Logistic: {
        const float lo = 1.0f / (1.0f + std::exp(shape * 0.5f)), hi = 1.0f / (1.0f + std::exp(-shape * 0.5f));
        t = (1.0f / (1.0f + std::exp(-shape * (t - 0.5f))) - lo) / (hi - lo);
        break;
    }
    case Curve::Step: t = t >= shape ? 1.0f : 0.0f; break;
    }
    return std::clamp(invert ? 1.0f - t : t, 0.0f, 1.0f);
}

int UtilityReasoner::Choose(const Blackboard& bb) {
    m_scores.assign(options.size(), 0.0f);
    int best = -1;
    for (std::size_t i = 0; i < options.size(); ++i) {
        const UtilityOption& o = options[i];
        float score = 1.0f;
        for (const Consideration& c : o.considerations) { score *= c.Score(bb); if (score <= 0.0f) { break; } }
        if (!o.considerations.empty() && score > 0.0f) { // compensation: many considerations should not sink a good option
            const float mod = 1.0f - 1.0f / float(o.considerations.size());
            score += (1.0f - score) * mod * score;
        }
        score *= o.weight;
        if (int(i) == m_current) { score *= 1.0f + momentum; }
        m_scores[i] = score;
        if (score > 0.0f && (best < 0 || score > m_scores[std::size_t(best)])) { best = int(i); }
    }
    m_current = best;
    return best;
}

int UtilityReasoner::Act(Blackboard& bb) {
    const int i = Choose(bb);
    if (i >= 0 && options[std::size_t(i)].act) { options[std::size_t(i)].act(bb); }
    return i;
}

// --- GOAP -------------------------------------------------------------------------------------------------------------
GoapPlan Plan(const Facts& start, const Facts& goal, std::span<const GoapAction> actions, const Blackboard* bb, int maxExpanded) {
    GoapPlan plan;
    std::vector<int> usable;
    float minCost = 1e30f;
    int maxBits = 1;
    for (std::size_t i = 0; i < actions.size(); ++i) {
        if (actions[i].usable && bb && !actions[i].usable(*bb)) { continue; }
        usable.push_back(int(i));
        minCost = std::min(minCost, std::max(actions[i].cost, 1e-4f));
        maxBits = std::max(maxBits, std::popcount(actions[i].effect.mask & goal.mask));
    }
    auto h = [&](std::uint64_t v) { return float(std::popcount((v ^ goal.values) & goal.mask)) * minCost / float(maxBits); };
    struct Node { float g; std::uint64_t parent; int action; bool closed; };
    std::unordered_map<std::uint64_t, Node> nodes;
    using Item = std::pair<float, std::uint64_t>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> open;
    const std::uint64_t s0 = start.values & start.mask;
    nodes[s0] = {0.0f, s0, -1, false};
    open.push({h(s0), s0});
    while (!open.empty()) {
        const std::uint64_t v = open.top().second;
        open.pop();
        Node& n = nodes[v];
        if (n.closed) { continue; }
        n.closed = true;
        if (++plan.expanded > maxExpanded) { break; }
        if (((v ^ goal.values) & goal.mask) == 0) {
            plan.found = true, plan.cost = n.g;
            for (std::uint64_t at = v; nodes[at].action >= 0; at = nodes[at].parent) { plan.actions.push_back(nodes[at].action); }
            std::reverse(plan.actions.begin(), plan.actions.end());
            return plan;
        }
        const float g = n.g;
        for (int ai : usable) {
            const GoapAction& a = actions[std::size_t(ai)];
            if (((v ^ a.pre.values) & a.pre.mask) != 0) { continue; }
            const std::uint64_t next = (v & ~a.effect.mask) | (a.effect.values & a.effect.mask);
            if (next == v) { continue; }
            const float ng = g + std::max(a.cost, 1e-4f);
            auto it = nodes.find(next);
            if (it != nodes.end() && (it->second.closed || it->second.g <= ng)) { continue; }
            nodes[next] = {ng, v, ai, false};
            open.push({ng + h(next), next});
        }
    }
    return plan;
}

// --- perception -------------------------------------------------------------------------------------------------------
Perception::Memory& Perception::Touch(std::uint64_t id) {
    for (Memory& m : m_memories) { if (m.id == id) { return m; } }
    m_memories.push_back({});
    m_memories.back().id = id;
    return m_memories.back();
}

void Perception::See(Vec3 eye, Vec3 forward, std::span<const Target> targets, const Blocked& blocked, float dt) {
    for (Memory& m : m_memories) { m.visible = false; }
    const Vec3 f = forward.Normalized();
    const float cosHalf = std::cos(sight.fovDegrees * 0.5f * 3.14159265f / 180.0f);
    for (const Target& t : targets) {
        const Vec3 to = t.position - eye;
        const float d = to.Length();
        if (d > sight.range || t.visibility <= 0.0f) { continue; }
        const bool inCone = d <= sight.nearRange || (d > 1e-5f && Dot(to / d, f) >= cosHalf);
        if (!inCone || (blocked && blocked(eye, t.position))) { continue; }
        Memory& m = Touch(t.id);
        m.visible = true, m.lastPosition = t.position, m.lastSensed = m_time, m.confidence = 1.0f, m.sense = Sense::Sight;
        const float nearness = std::max(1.0f - d / sight.range, 0.15f);
        m.awareness = std::min(1.0f, m.awareness + dt * sight.awarenessRate * nearness * std::min(t.visibility, 1.0f) * (d <= sight.nearRange ? 4.0f : 1.0f));
    }
}

void Perception::Hear(Vec3 ear, std::span<const Sound> sounds, const Muffle& muffle) {
    for (const Sound& snd : sounds) {
        const float reach = snd.loudness * (muffle ? std::clamp(muffle(snd.position, ear), 0.0f, 1.0f) : 1.0f);
        const float d = (snd.position - ear).Length();
        if (d > reach) { continue; }
        Memory& m = Touch(snd.id);
        if (!m.visible) { m.lastPosition = snd.position, m.sense = Sense::Hearing; }
        m.lastSensed = m_time, m.confidence = 1.0f;
        m.awareness = std::max(m.awareness, std::min(1.0f, 0.6f * (1.0f - d / std::max(reach, 1e-3f)) + 0.2f)); // a noise raises suspicion, not certainty
    }
}

void Perception::Tell(std::uint64_t id, Vec3 position) {
    Memory& m = Touch(id);
    if (!m.visible) { m.lastPosition = position, m.sense = Sense::Told; }
    m.lastSensed = m_time, m.confidence = std::max(m.confidence, 0.8f), m.awareness = std::max(m.awareness, 0.5f);
}

void Perception::Update(float dt) {
    m_time += dt;
    for (Memory& m : m_memories) {
        const float age = float(m_time - m.lastSensed);
        if (!m.visible) {
            m.confidence = std::max(0.0f, 1.0f - age / std::max(memorySeconds, 1e-3f));
            if (m.awareness < 1.0f) { m.awareness = std::max(0.0f, m.awareness - dt * 0.1f); } // (detection sticks while remembered)
        }
    }
    m_memories.erase(std::remove_if(m_memories.begin(), m_memories.end(), [&](const Memory& m) { return !m.visible && float(m_time - m.lastSensed) > memorySeconds; }), m_memories.end());
}

const Perception::Memory* Perception::Find(std::uint64_t id) const {
    for (const Memory& m : m_memories) { if (m.id == id) { return &m; } }
    return nullptr;
}

const Perception::Memory* Perception::Focus() const {
    const Memory* best = nullptr;
    for (const Memory& m : m_memories) {
        if (!best) { best = &m; continue; }
        const bool md = m.awareness >= 1.0f, bd = best->awareness >= 1.0f;
        if (md != bd ? md : (md ? m.confidence > best->confidence : m.awareness > best->awareness)) { best = &m; }
    }
    return best;
}

} // namespace macro::ai
