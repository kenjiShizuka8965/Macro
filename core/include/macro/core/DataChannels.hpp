#pragma once
// Named float buffers shared between the running game and external code (the C API used for
// reinforcement learning, tools, tests, telemetry). The game decides what goes in them, e.g.
//   "car0.obs"    <- game writes whisker distances, speed, corner info, previous controls
//   "car0.action" -> external agent writes throttle, steering
//   "car0.reward" <- game writes the step reward
// so the engine and its API stay completely game-agnostic.
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace macro {

class DataChannels {
public:
    /// Creates (or resizes) a channel and returns its storage.
    std::span<float> Define(std::string_view name, std::size_t size);
    std::span<float> Get(std::string_view name) noexcept;
    std::span<const float> Get(std::string_view name) const noexcept;
    bool Has(std::string_view name) const noexcept;
    void Remove(std::string_view name);
    void Clear() { m_channels.clear(); }
    std::vector<std::string> Names() const;

private:
    struct StringHash {
        using is_transparent = void;
        std::size_t operator()(std::string_view s) const noexcept { return std::hash<std::string_view>{}(s); }
    };
    std::unordered_map<std::string, std::vector<float>, StringHash, std::equal_to<>> m_channels;
};

} // namespace macro
