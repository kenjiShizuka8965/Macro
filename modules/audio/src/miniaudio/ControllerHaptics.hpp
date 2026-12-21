#pragma once
// HD haptics over a controller's audio device (IControllerHaptics, core/audio/IControllerHaptics.hpp).
#include <memory>
#include "macro/core/audio/IControllerHaptics.hpp"

namespace macro {
/// Desktop: miniaudio playback devices of DualSense-class controllers. Web: none (nullptr).
std::unique_ptr<IControllerHaptics> CreateControllerHaptics();
} // namespace macro
