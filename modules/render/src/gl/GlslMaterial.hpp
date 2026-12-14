#pragma once
// C++-op materials (macro/render/Material.hpp) as GLSL for the OpenGL device: `vec4 Material()` reading the
// classic inputs (vLocal, vUv, vWorld, vColor, vParams, uTexture0/1, uTime). Gamma-space maths, like the
// hand-written GLSL materials were (see Material.hpp).
#include <string>
#include "macro/core/render/Material.hpp"

namespace macro {
std::string EmitMaterialGlsl(const MaterialFn& material);
}
