#pragma once
// Decision making for game agents, from the simplest to the most deliberate:
//   RuleSet          simple reflex / reactive agents: the highest-priority rule whose condition holds acts
//   TriggerSet       trigger-based behaviour: enter / exit volumes, timers, once-only and cooldowns
//   BehaviourTree    a shared tree, per-agent state: sequences / selectors (with memory or reactive), parallel,
//                    decorators (inverter, repeat, retry, cooldown, timeout), waits, conditions, actions
//   UtilityReasoner  utility AI: options scored by considerations through response curves, with momentum
//   Plan (GOAP)      goal-oriented action planning: A* over up to 64 boolean facts
//   Perception       model-based agents: sight cones with occlusion and gradual awareness, hearing, memory that fades
// All of them read and write a Blackboard (an agent's named facts). StateMachine.hpp has the finite-state machines.

#include <cstdint>
#include <functional>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

#include "macro/core/Math.hpp"
#include "macro/core/Math3D.hpp"

namespace macro::ai {

// --- blackboard -------------------------------------------------------------------------------------------------------
class Blackboard {
public:
    using Value = std::variant<bool, std::int64_t, double, Vec2, Vec3>;
    void Set(std::string_view key, Value v);
    bool Has(std::string_view key) const { return m_values.find(std::string(key)) != m_values.end(); }
    void Erase(std::string_view key);
    bool GetBool(std::string_view key, bool fallback = false) const;
    std::int64_t GetInt(std::string_view key, std::int64_t fallback = 0) const;
    double GetNumber(std::string_view key, double fallback = 0.0) const; ///< ints read as numbers too
    Vec2 GetVec2(std::string_view key, Vec2 fallback = {}) const;
    Vec3 GetVec3(std::string_view key, Vec3 fallback = {}) const;
    std::uint64_t Version() const { return m_version; } ///< bumps on every change (cheap "did anything change?")

private:
    const Value* Find(std::string_view key) const;
    std::unordered_map<std::string, Value> m_values;
    std::uint64_t m_version = 0;
};

enum class Status : std::uint8_t { Success, Failure, Running };
const char* StatusName(Status s);

// --- reflex rules -----------------------------------------------------------------------------------------------------
class RuleSet {
public:
    struct Rule { std::string name; std::function<bool(const Blackboard&)> when; std::function<void(Blackboard&)> act; int priority = 0; };
    void Add(Rule rule);
    /// Runs the highest-priority rule whose condition holds (ties: the first added); its index, or -1.
    int Fire(Blackboard& bb) const;
    const std::vector<Rule>& Rules() const { return m_rules; }

private:
    std::vector<Rule> m_rules;
};

// --- triggers ---------------------------------------------------------------------------------------------------------
class TriggerSet {
public:
    struct Volume {
        std::string name;
        Vec3 centre{};
        Vec3 halfExtents{};   ///< a box when radius is 0
        float radius = 0.0f;  ///< a sphere when > 0
        std::uint32_t tags = ~0u; ///< which objects it reacts to (object tags & tags != 0)
        bool once = false;    ///< fires its first enter, then disables itself
        float cooldown = 0.0f;///< seconds between enter events
        bool enabled = true;
    };
    struct Object { std::uint64_t id = 0; Vec3 position{}; std::uint32_t tags = 1; };
    enum class Kind : std::uint8_t { Enter, Exit, Timer };
    struct Event { Kind kind; int trigger; std::uint64_t object; };

    int AddVolume(Volume v);
    Volume& GetVolume(int index) { return m_volumes[std::size_t(index)].v; }
    /// A timer: fires after `seconds` (and every `seconds` when repeating); its id comes back in Event::trigger.
    int AddTimer(float seconds, bool repeat);
    void CancelTimer(int id);
    /// Advances timers and checks every object against every volume; returns this step's events in order.
    const std::vector<Event>& Update(std::span<const Object> objects, float dt);
    /// Objects currently inside a volume.
    std::size_t Occupants(int volume) const;

private:
    struct VolumeState { Volume v; std::vector<std::uint64_t> inside; double lastFire = -1e30; };
    struct Timer { int id; float interval, left; bool repeat, active; };
    std::vector<VolumeState> m_volumes;
    std::vector<Timer> m_timers;
    std::vector<Event> m_events;
    double m_time = 0.0;
    int m_nextTimer = 1;
};

// --- behaviour trees --------------------------------------------------------------------------------------------------
struct BtContext {
    Blackboard& bb;
    float dt = 0.0f;
    void* user = nullptr; ///< the agent (entity, component, game object) the tree is ticking for
};

class BehaviourTree {
public:
    using Node = int;
    using Action = std::function<Status(BtContext&)>;
    using Condition = std::function<bool(BtContext&)>;

    // composites: memory versions resume a running child; reactive versions re-check earlier children every tick
    Node Sequence(std::initializer_list<Node> children);
    Node Selector(std::initializer_list<Node> children);
    Node ReactiveSequence(std::initializer_list<Node> children);
    Node ReactiveSelector(std::initializer_list<Node> children);
    /// Ticks every child; succeeds when `successes` succeeded, fails when that becomes impossible.
    Node Parallel(std::initializer_list<Node> children, int successes);
    // decorators
    Node Inverter(Node child);
    Node Succeeder(Node child);
    Node Repeat(Node child, int times = -1);          ///< -1: forever (Running)
    Node Retry(Node child, int attempts);
    Node Cooldown(Node child, float seconds);         ///< fails while cooling down after the child finished
    Node Timeout(Node child, float seconds);          ///< fails the child after `seconds` of Running
    // leaves
    Node Wait(float seconds);
    Node Check(Condition condition, std::string name = {});
    Node Do(Action action, std::string name = {});
    /// The blackboard bool `key` is true.
    Node IsSet(std::string key);

    void SetRoot(Node root) { m_root = root; }
    Node Root() const { return m_root; }
    std::size_t NodeCount() const { return m_nodes.size(); }

    /// Per-agent state: one tree serves any number of agents.
    struct State {
        std::vector<float> timer;
        std::vector<int> counter;
        std::vector<Status> last;     ///< each node's last result (debugging)
        std::vector<std::uint8_t> ran;///< ticked on the last Tick
        std::vector<double> ready;    ///< Cooldown: the clock when it may run again
        double clock = 0.0;           ///< seconds of ticks so far
    };
    State MakeState() const;
    Status Tick(State& state, BtContext& ctx) const;
    /// One line per node ticked last time: indentation, kind, name, result.
    std::string Trace(const State& state) const;

private:
    enum class Kind : std::uint8_t { Sequence, Selector, ReactiveSequence, ReactiveSelector, Parallel, Inverter, Succeeder, Repeat, Retry, Cooldown, Timeout, Wait, Check, Do };
    struct NodeData { Kind kind = Kind::Do; std::vector<Node> children; int param = 0; float seconds = 0; Condition condition; Action action; std::string name; };
    static NodeData Make(Kind kind, std::vector<Node> children) { NodeData n; n.kind = kind, n.children = std::move(children); return n; }
    Node Add(NodeData n);
    Status Run(Node n, State& s, BtContext& ctx) const;
    void Reset(Node n, State& s) const;
    std::vector<NodeData> m_nodes;
    Node m_root = -1;
};

// --- utility AI -------------------------------------------------------------------------------------------------------
enum class Curve : std::uint8_t { Linear, Quadratic, Root, Logistic, Step };
struct Consideration {
    std::string name;
    std::function<float(const Blackboard&)> input;
    float min = 0.0f, max = 1.0f; ///< input range mapped to 0..1
    Curve curve = Curve::Linear;
    float shape = 10.0f;          ///< logistic steepness / step threshold (0..1)
    bool invert = false;
    float Score(const Blackboard& bb) const;
};
struct UtilityOption {
    std::string name;
    std::vector<Consideration> considerations;
    float weight = 1.0f;
    std::function<void(Blackboard&)> act;
};
class UtilityReasoner {
public:
    std::vector<UtilityOption> options;
    float momentum = 0.15f; ///< the current choice's score is multiplied by 1 + momentum (no flip-flopping)
    /// Scores every option (product of considerations, compensated for their count) and returns the best index.
    int Choose(const Blackboard& bb);
    /// Choose, then run the winner's act.
    int Act(Blackboard& bb);
    std::span<const float> Scores() const { return m_scores; }
    int Current() const { return m_current; }

private:
    std::vector<float> m_scores;
    int m_current = -1;
};

// --- GOAP -------------------------------------------------------------------------------------------------------------
/// Up to 64 boolean facts; `mask` says which ones a state / condition cares about.
struct Facts {
    std::uint64_t mask = 0, values = 0;
    Facts& Set(int fact, bool v) { mask |= 1ull << fact; values = v ? values | (1ull << fact) : values & ~(1ull << fact); return *this; }
    bool Get(int fact) const { return (values >> fact) & 1; }
    bool Satisfies(const Facts& condition) const { return ((values ^ condition.values) & condition.mask) == 0; }
};
struct GoapAction {
    std::string name;
    Facts pre, effect;
    float cost = 1.0f;
    std::function<bool(const Blackboard&)> usable; ///< optional procedural check (is there ammo nearby?)
};
struct GoapPlan { std::vector<int> actions; float cost = 0.0f; bool found = false; int expanded = 0; };
/// The cheapest sequence of actions from `start` to a state satisfying `goal` (A*; heuristic: unmet goal facts).
GoapPlan Plan(const Facts& start, const Facts& goal, std::span<const GoapAction> actions, const Blackboard* bb = nullptr, int maxExpanded = 20000);

// --- perception -------------------------------------------------------------------------------------------------------
class Perception {
public:
    struct Sight { float range = 20.0f, fovDegrees = 110.0f, nearRange = 2.0f; float awarenessRate = 2.0f; }; ///< nearRange: sensed all around
    Sight sight;
    float memorySeconds = 8.0f; ///< remembered this long after the last sighting / sound
    struct Target { std::uint64_t id = 0; Vec3 position{}; float visibility = 1.0f; }; ///< visibility: 0 hidden .. 1 lit
    struct Sound { std::uint64_t id = 0; Vec3 position{}; float loudness = 10.0f; };     ///< loudness: metres it carries
    /// true when something blocks the line (a physics / tilemap ray cast).
    using Blocked = std::function<bool(Vec3 from, Vec3 to)>;
    /// 0..1 of a sound left after walls and distance effects (hook for the acoustics); null = open air.
    using Muffle = std::function<float(Vec3 from, Vec3 to)>;

    enum class Sense : std::uint8_t { Sight, Hearing, Told };
    struct Memory {
        std::uint64_t id = 0;
        Vec3 lastPosition{};
        double lastSensed = 0.0;
        float awareness = 0.0f; ///< 0..1: grows while seen (faster when close and lit); 1 = detected
        float confidence = 0.0f;///< 1 when sensed now, fading to 0 over memorySeconds
        Sense sense = Sense::Sight;
        bool visible = false;
    };

    void See(Vec3 eye, Vec3 forward, std::span<const Target> targets, const Blocked& blocked, float dt);
    void Hear(Vec3 ear, std::span<const Sound> sounds, const Muffle& muffle = {});
    /// Ages memories by dt: confidence fades, unseen awareness decays slowly, old ones are dropped.
    void Update(float dt);
    void Tell(std::uint64_t id, Vec3 position); ///< a teammate's report
    const std::vector<Memory>& Memories() const { return m_memories; }
    const Memory* Find(std::uint64_t id) const;
    /// The detected (awareness 1) memory with the highest confidence, else the most aware one; null when empty.
    const Memory* Focus() const;

private:
    Memory& Touch(std::uint64_t id);
    std::vector<Memory> m_memories;
    double m_time = 0.0;
};

} // namespace macro::ai
