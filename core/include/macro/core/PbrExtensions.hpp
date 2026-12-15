#pragma once
// Physically based material extensions shared by the glTF loader (gltf::Material) and the renderers (Material3D).
#include "macro/core/Math3D.hpp"

namespace macro {

/// The extension factors of a material, as glTF defines them (defaults = extension absent).
struct PbrExtensions {
    float clearcoat = 0.0f, clearcoatRoughness = 0.0f;
    Vec3 sheenColor{0, 0, 0};
    float sheenRoughness = 0.0f;
    float specular = 1.0f;
    Vec3 specularColor{1, 1, 1};
    float ior = 1.5f;
    float transmission = 0.0f;
    float thickness = 0.0f, attenuationDistance = 0.0f; ///< attenuationDistance 0 = infinite
    Vec3 attenuationColor{1, 1, 1};
    float diffuseTransmission = 0.0f;
    Vec3 diffuseTransmissionColor{1, 1, 1};
    bool Any() const noexcept {
        return clearcoat > 0 || sheenColor.x > 0 || sheenColor.y > 0 || sheenColor.z > 0 || specular != 1.0f || specularColor.x != 1.0f ||
               specularColor.y != 1.0f || specularColor.z != 1.0f || ior != 1.5f || transmission > 0 || diffuseTransmission > 0;
    }
};

} // namespace macro
