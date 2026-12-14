#pragma once
// The software backend's maths: the engine's shared vectorisable library (core/simd/VecMath.hpp), under the old
// gfx::fm name. Scalar calls inside loops still auto-vectorise; lanes can use simd::F32x4 directly.
#include "macro/core/simd/VecMath.hpp"

namespace macro::gfx::fm {
using namespace macro::simd;
} // namespace macro::gfx::fm
