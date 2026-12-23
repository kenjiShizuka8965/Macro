#pragma once
// Animation controllers as a graph of pose nodes (as Unreal's AnimGraph / Godot's AnimationTree), driven like Unity's
// Animator: named parameters (float / bool / trigger) feed blend spaces and state-machine transitions.
//
//   Node types: ClipNode (one glTF animation), BlendSpace1D (by one parameter, phase-synchronised so feet match),
//   BlendSpace2D (two parameters: direction x speed), StateMachine (states hold any node; transitions with
//   conditions, exit time and cross-fade), LayerStack (override / additive layers with bone masks).
//   Every node outputs a pose, so they nest freely: a state can hold a blend space, a layer can hold a state machine.
//
//   auto locomotion = std::make_shared<BlendSpace1D>("speed", std::vector<BlendSpace1D::Point>{
//       {0.0f, Clip(model, "Survey")}, {1.5f, Clip(model, "Walk")}, {5.0f, Clip(model, "Run")}});
//   Animator animator(Skeleton::FromModel(model.data), locomotion);
//   animator.params.SetFloat("speed", 2.3f);
//   animator.Update(dt);                       // evaluates the graph
//   ApplyToModel(animator.pose, model.data);   // then procedural layers (Procedural.hpp), then draw
//
// Motion matching (searching a mocap database) can join later as another node type.

#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "macro/core/anim/Inertialize.hpp"
#include "macro/core/anim/Pose.hpp"

namespace macro::anim {

/// Named parameters: floats, bools (0/1) and triggers (true until a transition consumes them).
class Params {
public:
    void SetFloat(std::string_view name, float v) { Slot(name).value = v; }
    void SetBool(std::string_view name, bool v) { Slot(name).value = v ? 1.0f : 0.0f; }
    void SetTrigger(std::string_view name) { Slot(name).trigger = true; }
    float Float(std::string_view name) const { const Entry* e = Find(name); return e ? e->value : 0.0f; }
    bool Bool(std::string_view name) const { return Float(name) != 0.0f; }
    bool Trigger(std::string_view name) const { const Entry* e = Find(name); return e && e->trigger; }
    void ConsumeTrigger(std::string_view name) { if (Entry* e = FindMutable(name)) { e->trigger = false; } }

private:
    struct Entry { std::string name; float value = 0; bool trigger = false; };
    Entry& Slot(std::string_view name) { if (Entry* e = FindMutable(name)) { return *e; } return m_entries.emplace_back(Entry{std::string(name)}); }
    const Entry* Find(std::string_view name) const { for (const Entry& e : m_entries) { if (e.name == name) { return &e; } } return nullptr; }
    Entry* FindMutable(std::string_view name) { for (Entry& e : m_entries) { if (e.name == name) { return &e; } } return nullptr; }
    std::vector<Entry> m_entries;
};

struct Context {
    const Skeleton& skeleton;
    Params& params;
};

class Node {
public:
    virtual ~Node() = default;
    /// Advance time (dt seconds, already scaled by the caller's speed).
    virtual void Update(Context& ctx, float dt) = 0;
    /// Write the node's pose (`out` arrives as the rest pose).
    virtual void Evaluate(Context& ctx, Pose& out) = 0;
    /// Length of one cycle in seconds (0 = not time based).
    virtual float Duration() const { return 0.0f; }
    /// 0..1 position in the cycle (exit times, phase sync).
    virtual float NormalizedTime() const { return 0.0f; }
    virtual void SetNormalizedTime(float t) { (void)t; }
    /// Back to the start (entering a state).
    virtual void Reset() { SetNormalizedTime(0.0f); }
};
using NodePtr = std::shared_ptr<Node>;

class ClipNode final : public Node {
public:
    ClipNode(const gltf::Animation* clip, float speed = 1.0f, bool loop = true) : m_clip(clip), m_speed(speed), m_loop(loop) {}
    void Update(Context&, float dt) override;
    void Evaluate(Context&, Pose& out) override { if (m_clip) { SampleClip(*m_clip, m_time, m_loop, out); } }
    float Duration() const override { return m_clip ? m_clip->duration / std::max(m_speed, 1e-3f) : 0.0f; }
    float NormalizedTime() const override;
    void SetNormalizedTime(float t) override {
        const float p = std::fmod(t + m_phaseOffset, 1.0f);
        m_time = m_clip ? (p < 0 ? p + 1.0f : p) * m_clip->duration : 0.0f;
    }
    /// Shifts this clip's cycle in synced blends (BlendSpace1D/2D): e.g. so a run's left-foot contact lines up with
    /// the walk's (FootContactPhase) - otherwise blending them mixes a planted foot with a lifted one (a limp).
    void SetPhaseOffset(float offset) { m_phaseOffset = offset; }
    const gltf::Animation* Clip() const { return m_clip; }
    bool Finished() const { return !m_loop && m_clip && m_time >= m_clip->duration; }

private:
    const gltf::Animation* m_clip;
    float m_speed, m_time = 0.0f, m_phaseOffset = 0.0f;
    bool m_loop;
};
/// A ClipNode for the model's animation called `name` (null clip -> rest pose when missing).
NodePtr Clip(const gltf::Model& model, std::string_view name, float speed = 1.0f, bool loop = true);

/// Blends neighbouring clips by one parameter (speed: idle - walk - run). Children are phase-synchronised: one shared
/// normalized time advanced by the weighted duration, so a walk and a run blend with their feet in step.
class BlendSpace1D final : public Node {
public:
    struct Point { float value; NodePtr node; };
    BlendSpace1D(std::string parameter, std::vector<Point> points, bool sync = true);
    void Update(Context& ctx, float dt) override;
    void Evaluate(Context& ctx, Pose& out) override;
    float Duration() const override { return m_duration; }
    float NormalizedTime() const override { return m_phase; }
    void SetNormalizedTime(float t) override;
    /// The two points and weight for a value (exposed for tests / debug views).
    void Weights(float value, std::size_t& a, std::size_t& b, float& t) const;

private:
    std::string m_param;
    std::vector<Point> m_points; // sorted by value
    bool m_sync;
    float m_phase = 0, m_duration = 0;
    Pose m_scratch;
};

/// Blends clips placed on a plane of two parameters (x = sideways speed, y = forward speed) by inverse-distance
/// weighting (exact at a point, smooth between). Phase-synchronised like BlendSpace1D.
class BlendSpace2D final : public Node {
public:
    struct Point { float x, y; NodePtr node; };
    BlendSpace2D(std::string parameterX, std::string parameterY, std::vector<Point> points);
    void Update(Context& ctx, float dt) override;
    void Evaluate(Context& ctx, Pose& out) override;
    float Duration() const override { return m_duration; }
    float NormalizedTime() const override { return m_phase; }
    std::vector<float> Weights(float x, float y) const;

private:
    std::string m_px, m_py;
    std::vector<Point> m_points;
    std::vector<float> m_weights;
    float m_phase = 0, m_duration = 0;
    Pose m_scratch, m_accum;
};

/// States with transitions (Unity's Animator state machine). The first state is the entry state.
class StateMachine final : public Node {
public:
    struct Condition {
        enum class Op : std::uint8_t { Greater, Less, IsTrue, IsFalse, Trigger };
        std::string param;
        Op op = Op::IsTrue;
        float value = 0;
    };
    struct Transition {
        int from = -1;             ///< state index, -1 = from any state
        int to = 0;
        std::vector<Condition> conditions; ///< all must hold (empty + exitTime = "when the clip ends")
        float exitTime = -1.0f;    ///< >= 0: only after the source state's normalized time passes it
        float duration = 0.25f;    ///< cross-fade seconds (inertialized: the offset's half-life is duration / 3)
        /// Inertialized (Bollo, GDC 2018): switch to the new state at once and decay the pose offset to zero - one
        /// state evaluated, not two, and it may interrupt a running transition. Cross-fade when false.
        bool inertialize = false;
    };
    struct State { std::string name; NodePtr node; float speed = 1.0f; };

    int AddState(std::string name, NodePtr node, float speed = 1.0f);
    void AddTransition(Transition t) { m_anyInertialize |= t.inertialize, m_transitions.push_back(std::move(t)); }
    void Update(Context& ctx, float dt) override;
    void Evaluate(Context& ctx, Pose& out) override;
    float Duration() const override;
    float NormalizedTime() const override;
    void Reset() override;
    int Current() const { return m_current; }
    std::string_view CurrentName() const { return m_states.empty() ? std::string_view{} : m_states[std::size_t(m_current)].name; }
    bool InTransition() const { return m_previous >= 0; }
    /// Jump without a transition.
    void ForceState(int state);

private:
    bool Holds(Context& ctx, const Transition& t) const;
    std::vector<State> m_states;
    std::vector<Transition> m_transitions;
    int m_current = 0, m_previous = -1;
    float m_fade = 0, m_fadeDuration = 0;
    Pose m_from;
    // inertialized transitions: what was shown the last two frames, the pending switch, the decaying offset
    Pose m_shown, m_shownBefore;
    float m_dt = 0, m_pendingHalflife = 0;
    bool m_pendingInertialize = false;
    Inertializer m_inertia;
    bool m_anyInertialize = false; ///< (only then the shown pose is kept every frame)
public:
    bool Inertializing() const { return m_inertia.Active(); }
};

/// The base node, then layers on top: override (replace by weight within a mask) or additive (adds the layer's
/// difference to its reference pose). Layer weights may follow a parameter.
class LayerStack final : public Node {
public:
    struct Layer {
        NodePtr node;
        float weight = 1.0f;
        std::string weightParam;   ///< non-empty: weight = this parameter (0..1)
        BoneMask mask;             ///< empty = whole body
        bool additive = false;
        Pose reference;            ///< additive: the pose the layer's clip is a difference from (empty = rest)
    };
    explicit LayerStack(NodePtr base) : m_base(std::move(base)) {}
    void AddLayer(Layer l) { m_layers.push_back(std::move(l)); }
    void Update(Context& ctx, float dt) override;
    void Evaluate(Context& ctx, Pose& out) override;
    float Duration() const override { return m_base ? m_base->Duration() : 0.0f; }
    float NormalizedTime() const override { return m_base ? m_base->NormalizedTime() : 0.0f; }

private:
    NodePtr m_base;
    std::vector<Layer> m_layers;
    Pose m_scratch;
};

/// Runs a graph for one skeleton. Root motion: with rootMotionBone set, the bone's horizontal movement is taken out of
/// the pose and reported as rootDelta (the game moves the character by it), so feet do not slide.
class Animator {
public:
    Animator(Skeleton skeleton, NodePtr root) : skeleton(std::move(skeleton)), root(std::move(root)) { pose = this->skeleton.rest; }
    void Update(float dt);

    Skeleton skeleton;
    NodePtr root;
    Params params;
    Pose pose;
    float speed = 1.0f;
    int rootMotionBone = -1;
    Vec3 rootDelta{};   ///< model space, this update

private:
    Vec3 m_lastRoot{};
    bool m_hasLastRoot = false;
};

} // namespace macro::anim
