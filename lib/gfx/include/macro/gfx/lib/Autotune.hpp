#pragma once
// gfx standard library: a boot-time picker. Several ways to record the same work (layer kinds, tile shapes, group
// sizes...) each run `passes` frames on this renderer; the fastest wins (minimum frame time, the first two frames
// dropped: they compile). With a cache file the answer is stored per key and device, so later boots skip the timing.
// The simple, measured form of a kernel search: it chooses between candidates you write (BEAM-style search over
// generated variants can build on it).
#include <cstddef>
#include <functional>
#include <span>
#include <string>
#include "macro/gfx/Frame.hpp"

namespace macro::gfx::lib {

using Candidate = std::function<void(FrameBuilder&)>;

/// Index of the fastest candidate (0 when there is only one, or nothing could be timed). `times`, if given, gets each
/// candidate's best frame in ms (empty when the answer came from the cache).
std::size_t Autotune(Renderer& renderer, const std::string& key, std::span<const Candidate> candidates, int passes = 10,
                     const std::string& cacheFile = {}, std::vector<double>* times = nullptr);

} // namespace macro::gfx::lib
