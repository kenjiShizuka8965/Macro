#include "macro/core/anim/AnimGraphFile.hpp"

#include <cstdlib>

#include "macro/core/Json.hpp"

namespace macro::anim {

namespace {

struct Builder {
    const Json& nodes;
    const gltf::Model& model;
    const Skeleton& skeleton;
    AnimGraphFile& out;
    std::string error;
    std::vector<std::string> stack; // names being built (cycle check)

    bool Fail(const std::string& where, const std::string& why) {
        if (error.empty()) { error = where + ": " + why; }
        return false;
    }

    const gltf::Animation* FindClip(std::string_view name, const std::string& where) {
        for (const gltf::Animation& a : model.animations) {
            if (a.name == name) { return &a; }
        }
        std::string names;
        for (const gltf::Animation& a : model.animations) { names += (names.empty() ? "" : ", ") + a.name; }
        Fail(where, "unknown animation '" + std::string(name) + "' (model has: " + (names.empty() ? "none" : names) + ")");
        return nullptr;
    }

    int FindBone(std::string_view name, const std::string& where) {
        const int bone = skeleton.Find(name);
        if (bone < 0) { Fail(where, "unknown bone '" + std::string(name) + "'"); }
        return bone;
    }

    /// A node from a name (an entry of "nodes") or an inline object.
    NodePtr Node(const Json& j, const std::string& where) {
        if (j.IsString()) {
            const std::string& name = j.String();
            if (!nodes.Has(name)) { return Fail(where, "no node named '" + name + "' in \"nodes\""), nullptr; }
            for (const std::string& s : stack) {
                if (s == name) { return Fail(where, "node '" + name + "' contains itself"), nullptr; }
            }
            stack.push_back(name);
            NodePtr node = Node(nodes[name], "nodes." + name);
            stack.pop_back();
            if (auto machine = std::dynamic_pointer_cast<StateMachine>(node); machine && !out.Machine(name)) { out.machines.emplace_back(name, machine); }
            return node;
        }
        if (!j.IsObject()) { return Fail(where, "expected a node name or a node object"), nullptr; }
        if (stack.size() > 64) { return Fail(where, "nesting deeper than 64"), nullptr; }
        if (j.Has("clip")) {
            const gltf::Animation* clip = FindClip(j["clip"].String(""), where);
            if (!clip) { return nullptr; }
            return std::make_shared<ClipNode>(clip, j["speed"].Float(1.0f), j["loop"].Bool(true));
        }
        if (j.Has("blend1d")) {
            std::vector<BlendSpace1D::Point> points;
            const Json& list = j["points"];
            for (std::size_t i = 0; i < list.Size(); ++i) {
                const std::string at = where + ".points[" + std::to_string(i) + "]";
                const Json& p = list[i];
                if (p.Size() != 2 || !p[0].IsNumber()) { return Fail(at, "expected [value, node]"), nullptr; }
                NodePtr child = Node(p[1], at);
                if (!child) { return nullptr; }
                if (!points.empty() && p[0].Float() <= points.back().value) { return Fail(at, "values must increase"), nullptr; }
                points.push_back({p[0].Float(), std::move(child)});
            }
            if (points.empty()) { return Fail(where, "a blend1d needs \"points\""), nullptr; }
            return std::make_shared<BlendSpace1D>(std::string(j["blend1d"].String("")), std::move(points), j["sync"].Bool(true));
        }
        if (j.Has("blend2d")) {
            const Json& axes = j["blend2d"];
            if (axes.Size() != 2 || !axes[0].IsString() || !axes[1].IsString()) { return Fail(where, "blend2d needs two parameter names"), nullptr; }
            std::vector<BlendSpace2D::Point> points;
            const Json& list = j["points"];
            for (std::size_t i = 0; i < list.Size(); ++i) {
                const std::string at = where + ".points[" + std::to_string(i) + "]";
                const Json& p = list[i];
                if (p.Size() != 3 || !p[0].IsNumber() || !p[1].IsNumber()) { return Fail(at, "expected [x, y, node]"), nullptr; }
                NodePtr child = Node(p[2], at);
                if (!child) { return nullptr; }
                points.push_back({p[0].Float(), p[1].Float(), std::move(child)});
            }
            if (points.empty()) { return Fail(where, "a blend2d needs \"points\""), nullptr; }
            return std::make_shared<BlendSpace2D>(axes[0].String(), axes[1].String(), std::move(points));
        }
        if (j.Has("states")) { return Machine(j, where); }
        if (j.Has("base")) { return Layers(j, where); }
        return Fail(where, "unknown node: expected clip, blend1d, blend2d, states or base"), nullptr;
    }

    bool ParseCondition(std::string_view text, StateMachine::Condition& c, const std::string& where) {
        auto trim = [](std::string_view s) {
            while (!s.empty() && s.front() == ' ') { s.remove_prefix(1); }
            while (!s.empty() && s.back() == ' ') { s.remove_suffix(1); }
            return s;
        };
        text = trim(text);
        if (text.starts_with("trigger ")) {
            c.op = StateMachine::Condition::Op::Trigger, c.param = std::string(trim(text.substr(8)));
        } else if (const std::size_t op = text.find_first_of("<>"); op != std::string_view::npos) {
            c.op = text[op] == '>' ? StateMachine::Condition::Op::Greater : StateMachine::Condition::Op::Less;
            c.param = std::string(trim(text.substr(0, op)));
            const std::string number(trim(text.substr(op + 1)));
            char* end = nullptr;
            c.value = std::strtof(number.c_str(), &end);
            if (number.empty() || *end != 0) { return Fail(where, "expected a number after '" + std::string(1, text[op]) + "' in \"" + std::string(text) + "\""); }
        } else if (text.starts_with("!")) {
            c.op = StateMachine::Condition::Op::IsFalse, c.param = std::string(trim(text.substr(1)));
        } else {
            c.op = StateMachine::Condition::Op::IsTrue, c.param = std::string(text);
        }
        if (c.param.empty() || c.param.find(' ') != std::string::npos) { return Fail(where, "cannot read condition \"" + std::string(text) + "\""); }
        return true;
    }

    NodePtr Machine(const Json& j, const std::string& where) {
        auto machine = std::make_shared<StateMachine>();
        std::vector<std::string> names;
        const Json& states = j["states"];
        for (std::size_t i = 0; i < states.Size(); ++i) {
            const std::string at = where + ".states[" + std::to_string(i) + "]";
            const Json& s = states[i];
            const std::string name(s["name"].String(""));
            if (name.empty()) { return Fail(at, "a state needs a \"name\""), nullptr; }
            NodePtr node = Node(s["node"], at);
            if (!node) { return nullptr; }
            machine->AddState(name, std::move(node), s["speed"].Float(1.0f));
            names.push_back(name);
        }
        if (names.empty()) { return Fail(where, "a state machine needs \"states\""), nullptr; }
        auto state = [&](const Json& v, const std::string& at, bool allowAny) -> int {
            const std::string_view name = v.String("");
            if (allowAny && name == "any") { return -1; }
            for (std::size_t k = 0; k < names.size(); ++k) {
                if (names[k] == name) { return int(k); }
            }
            Fail(at, "unknown state '" + std::string(name) + "'");
            return -2;
        };
        const Json& transitions = j["transitions"];
        for (std::size_t i = 0; i < transitions.Size(); ++i) {
            const std::string at = where + ".transitions[" + std::to_string(i) + "]";
            const Json& t = transitions[i];
            StateMachine::Transition tr;
            tr.from = state(t["from"], at, true), tr.to = state(t["to"], at, false);
            if (tr.from == -2 || tr.to < 0) { return nullptr; }
            for (const Json& w : t["when"].Items()) {
                StateMachine::Condition c;
                if (!ParseCondition(w.String(""), c, at)) { return nullptr; }
                tr.conditions.push_back(std::move(c));
            }
            tr.exitTime = t["exitTime"].Float(-1.0f), tr.duration = t["duration"].Float(0.25f), tr.inertialize = t["inertialize"].Bool(false);
            if (tr.conditions.empty() && tr.exitTime < 0) { return Fail(at, "a transition needs \"when\" or \"exitTime\""), nullptr; }
            machine->AddTransition(std::move(tr));
        }
        return machine;
    }

    NodePtr Layers(const Json& j, const std::string& where) {
        NodePtr base = Node(j["base"], where + ".base");
        if (!base) { return nullptr; }
        auto stack = std::make_shared<LayerStack>(std::move(base));
        const Json& layers = j["layers"];
        for (std::size_t i = 0; i < layers.Size(); ++i) {
            const std::string at = where + ".layers[" + std::to_string(i) + "]";
            const Json& l = layers[i];
            LayerStack::Layer layer;
            layer.node = Node(l["node"], at);
            if (!layer.node) { return nullptr; }
            layer.weight = l["weight"].Float(1.0f), layer.weightParam = std::string(l["weightParam"].String(""));
            layer.additive = l["additive"].Bool(false);
            if (l.Has("mask")) {
                const int bone = FindBone(l["mask"].String(""), at);
                if (bone < 0) { return nullptr; }
                layer.mask = BoneMask::Subtree(skeleton, bone);
            }
            if (l.Has("reference")) { // additive: the pose at the start of this clip is "no change"
                const gltf::Animation* clip = FindClip(l["reference"].String(""), at);
                if (!clip) { return nullptr; }
                layer.reference = skeleton.rest;
                SampleClip(*clip, 0.0f, false, layer.reference);
            }
            stack->AddLayer(std::move(layer));
        }
        return stack;
    }
};

} // namespace

Animator AnimGraphFile::MakeAnimator(const Skeleton& skeleton) const {
    Animator animator(skeleton, root);
    animator.params = params;
    animator.rootMotionBone = rootMotionBone;
    return animator;
}

std::optional<AnimGraphFile> LoadAnimGraph(std::string_view json, const gltf::Model& model, const Skeleton& skeleton, std::string* error) {
    std::string parseError;
    const Json doc = Json::Parse(json, &parseError);
    auto fail = [&](std::string why) -> std::optional<AnimGraphFile> {
        if (error) { *error = std::move(why); }
        return std::nullopt;
    };
    if (!parseError.empty()) { return fail(parseError); }
    if (!doc.IsObject()) { return fail("an animation graph is a JSON object"); }
    AnimGraphFile out;
    Builder b{doc["nodes"], model, skeleton, out, {}, {}};
    for (const auto& [name, value] : doc["params"].Members()) {
        if (value.IsBool()) { out.params.SetBool(name, value.Bool()); }
        else if (value.IsNumber()) { out.params.SetFloat(name, value.Float()); }
        else { return fail("params." + name + ": expected a number or true/false"); }
    }
    if (doc.Has("rootMotion")) {
        out.rootMotionBone = b.FindBone(doc["rootMotion"].String(""), "rootMotion");
        if (out.rootMotionBone < 0) { return fail(b.error); }
    }
    if (!doc.Has("root")) { return fail("missing \"root\""); }
    out.root = b.Node(doc["root"], "root");
    if (!out.root) { return fail(b.error); }
    return out;
}

} // namespace macro::anim
