#pragma once
// Animates a VR controller model's moving parts (trigger, grip, thumbstick, buttons) from a WebXR input
// profiles profile.json (https://github.com/immersive-web/webxr-input-profiles, MIT - the models live in
// assets/vr/controllers). A profile declares per layout (left / right) components with visualResponses:
// each names a value node and the nodes for its rest (min) and pressed (max) pose, and whether the value
// node's transform interpolates between them or the node is shown / hidden. The animator binds those node
// names to the loaded glTF, then each frame maps the VrController state onto the components and poses the
// model's nodes: the value node's local TRS lerps (rotation slerps) from min to max at the component's
// value, and world matrices are recomputed with the caller-scratch UpdateWorld overload. Draw the model
// afterwards - Model3D::Draw reads the posed node worlds.
//
//   ControllerAnimator animator;
//   if (animator.Parse(profileJson, model.data, hand)) animator.Animate(model.data, controller);
//   model.Draw(renderer, controller.grip.Matrix());
//
// Components without a runtime input (menu, thumbrest, touchpad axes) are skipped: their parts keep the
// bind pose. The "none" layout's mirrored squeeze response is skipped with them (a duplicated value node
// for the mirrored hand).
#include <optional>
#include <string>
#include <vector>

#include "macro/core/Gltf.hpp"
#include "macro/core/Json.hpp"
#include "macro/core/Math3D.hpp"
#include "macro/core/vr/IVrSystem.hpp"

namespace macro {

class ControllerAnimator {
public:
    /// Binds the hand layout's visual responses (the "none" layout when the hand has none) to the model's
    /// nodes by name. Responses whose nodes are missing from the model are skipped, not an error. Returns
    /// false with `error` set when the profile has no usable layout. Call again when the controller's
    /// interaction profile changes.
    bool Parse(const Json& profile, const gltf::Model& model, VrHand hand, std::string* error = nullptr);
    bool Parsed() const noexcept { return !m_responses.empty(); }

    /// Poses `model` from `controller`'s trigger, squeeze, stick and buttons (which component reads the
    /// A / B bits was fixed by Parse: a / b on the right hand, x / y on the left) and recomputes world
    /// matrices. Scratch is reused: no allocation per call.
    void Animate(gltf::Model& model, const VrController& controller);

private:
    /// Which runtime input drives a component. Primary / Secondary: a-button / b-button on the right
    /// hand, x-button / y-button on the left (the same two VrButton bits).
    enum class Source : std::uint8_t { Trigger, Squeeze, StickX, StickY, StickPress, Primary, Secondary };
    struct Response {
        Source source = Source::Trigger;
        bool visibility = false;               ///< show / hide the value node instead of interpolating
        int value = -1;                        ///< the value node (one response per node: a component may move several)
        Vec3 minTranslation{}, maxTranslation{}, minScale{1, 1, 1}, maxScale{1, 1, 1};
        Quat minRotation{}, maxRotation{};
        Vec3 restScale{1, 1, 1};               ///< visibility responses: the value node's scale when shown
    };

    std::vector<Response> m_responses;
    std::vector<std::pair<int, Mat4>> m_stack; ///< gltf::UpdateWorld scratch, reused every frame
    std::vector<char> m_done;

    /// Which runtime input drives a layout component ("xr-standard-trigger" -> Trigger, ...); nullopt for
    /// components with no runtime input (menu, thumbrest, touchpad axes).
    static std::optional<Source> ComponentSource(std::string_view id, std::string_view property, VrHand hand, bool handless);
};

} // namespace macro
