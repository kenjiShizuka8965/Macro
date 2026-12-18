// ControllerAnimator: see the header. The profile.json shapes read here are the WebXR input profiles
// schema (packages/assets/profiles): layouts.left/right/none -> components.<id>.visualResponses.<id> ->
// { componentProperty, valueNodeProperty, valueNodeName, minNodeName, maxNodeName }.
#include "macro/core/vr/ControllerAnimator.hpp"

#include <algorithm>
#include <optional>

namespace macro {

namespace {

constexpr Vec3 Lerp(Vec3 a, Vec3 b, float t) noexcept { return a + (b - a) * t; }

/// First node whose `name` matches exactly (-1 when absent).
int FindNode(const gltf::Model& model, std::string_view name) {
    for (std::size_t i = 0; i < model.nodes.size(); ++i) {
        if (model.nodes[i].name == name) { return int(i); }
    }
    return -1;
}

/// A name field: one node name, or an array of them (a component that moves several parts).
void ReadNames(const Json& value, std::vector<std::string_view>& names) {
    if (value.IsString()) {
        names.push_back(value.String());
    } else if (value.IsArray()) {
        for (const Json& item : value.Items()) {
            if (item.IsString()) { names.push_back(item.String()); }
        }
    }
}

} // namespace

std::optional<ControllerAnimator::Source> ControllerAnimator::ComponentSource(std::string_view id, std::string_view property, VrHand hand, bool handless) {
    const bool right = hand == VrHand::Right;
    using S = ControllerAnimator::Source;
    if (id == "xr-standard-trigger") { return S::Trigger; }
    if (id == "xr-standard-squeeze") { return S::Squeeze; }
    if (id == "xr-standard-thumbstick") {
        if (property == "xAxis") { return S::StickX; }
        if (property == "yAxis") { return S::StickY; }
        return S::StickPress; // button / state: the stick's click
    }
    if (id == "a-button" && (right || handless)) { return S::Primary; }
    if (id == "b-button" && (right || handless)) { return S::Secondary; }
    if (id == "x-button" && (!right || handless)) { return S::Primary; }
    if (id == "y-button" && (!right || handless)) { return S::Secondary; }
    return std::nullopt; // menu, thumbrest, touchpad axes: no runtime input (parts keep the bind pose)
}

bool ControllerAnimator::Parse(const Json& profile, const gltf::Model& model, VrHand hand, std::string* error) {
    m_responses.clear();
    const Json& layouts = profile["layouts"];
    const char* layoutId = hand == VrHand::Left ? "left" : "right";
    const bool handless = !layouts[layoutId].IsObject();
    const Json& layout = handless ? layouts["none"] : layouts[layoutId];
    const Json& components = layout["components"];
    if (!components.IsObject()) {
        if (error) { *error = "profile has no usable components in its " + std::string(handless ? "none" : layoutId) + " layout"; }
        return false;
    }
    for (const auto& [componentId, component] : components.Members()) {
        const Json& responses = component["visualResponses"];
        if (!responses.IsObject()) { continue; }
        for (const auto& [responseId, response] : responses.Members()) {
            if (responseId.ends_with("_mirror")) { continue; } // the none layout's duplicated mirrored squeeze node
            const std::string_view property = response["componentProperty"].String("button");
            const std::optional<Source> source = ComponentSource(componentId, property, hand, handless);
            if (!source) { continue; }
            const bool visibility = response["valueNodeProperty"].String("transform") == "visibility";
            std::vector<std::string_view> valueNames, minNames, maxNames;
            ReadNames(response["valueNodeName"], valueNames);
            if (valueNames.empty()) { continue; }
            if (visibility) { // one response per value node: each hides to a zero scale, shown = its bind-pose scale
                for (const std::string_view name : valueNames) {
                    const int node = FindNode(model, name);
                    if (node < 0) { continue; }
                    Response& r = m_responses.emplace_back();
                    r.source = *source, r.visibility = true, r.value = node;
                    r.restScale = model.nodes[std::size_t(node)].scale;
                }
                continue;
            }
            ReadNames(response["minNodeName"], minNames), ReadNames(response["maxNodeName"], maxNames);
            if (minNames.empty() || maxNames.empty()) { continue; }
            for (std::size_t i = 0; i < valueNames.size(); ++i) { // array forms pair value / min / max by index
                const int value = FindNode(model, valueNames[i]);
                const int min = FindNode(model, minNames[std::min(i, minNames.size() - 1)]);
                const int max = FindNode(model, maxNames[std::min(i, maxNames.size() - 1)]);
                if (value < 0 || min < 0 || max < 0) { continue; }
                const gltf::Node& minNode = model.nodes[std::size_t(min)], & maxNode = model.nodes[std::size_t(max)];
                Response& r = m_responses.emplace_back();
                r.source = *source, r.visibility = false, r.value = value;
                r.minTranslation = minNode.translation, r.maxTranslation = maxNode.translation;
                r.minRotation = minNode.rotation, r.maxRotation = maxNode.rotation;
                r.minScale = minNode.scale, r.maxScale = maxNode.scale;
            }
        }
    }
    if (m_responses.empty()) {
        if (error) { *error = "no visual response bound (profile has none for this hand, or the model lacks the nodes)"; }
        return false;
    }
    return true;
}

void ControllerAnimator::Animate(gltf::Model& model, const VrController& controller) {
    for (const Response& r : m_responses) {
        if (r.value < 0 || std::size_t(r.value) >= model.nodes.size()) { continue; }
        float v = 0;
        switch (r.source) {
            case Source::Trigger: v = controller.trigger; break;
            case Source::Squeeze: v = controller.squeeze; break;
            case Source::StickX: v = 0.5f + 0.5f * controller.stick.x; break; // -1..1 -> 0..1
            case Source::StickY: v = 0.5f + 0.5f * controller.stick.y; break;
            case Source::StickPress: v = (controller.buttons & kVrButtonStick) ? 1.0f : 0.0f; break;
            case Source::Primary: v = (controller.buttons & kVrButtonA) ? 1.0f : 0.0f; break;
            case Source::Secondary: v = (controller.buttons & kVrButtonB) ? 1.0f : 0.0f; break;
        }
        v = std::clamp(v, 0.0f, 1.0f);
        gltf::Node& node = model.nodes[std::size_t(r.value)];
        if (r.visibility) {
            node.scale = v >= 0.5f ? r.restScale : Vec3{}; // zero scale collapses the part away (no hidden flag in glTF)
        } else {
            node.translation = Lerp(r.minTranslation, r.maxTranslation, v);
            node.rotation = Slerp(r.minRotation, r.maxRotation, v);
            node.scale = Lerp(r.minScale, r.maxScale, v);
        }
    }
    UpdateWorld(model, m_stack, m_done);
}

} // namespace macro
