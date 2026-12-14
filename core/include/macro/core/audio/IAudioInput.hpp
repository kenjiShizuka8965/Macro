#pragma once
// Audio input (microphones, line in) - subsystem interface. Backends: miniaudio capture (desktop, in the audio
// module), getUserMedia (web: the browser asks the user; starts after a click/tap). The audio module provides it as
// a service. Captured audio is buffered (lock-free) for the game thread to Read each frame: voice chat, recording,
// voice activity, pitch/level-driven gameplay. Uses: Open -> Start -> Read every frame -> Stop.

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace macro {

struct AudioInputDevice {
    std::string name;
    bool isDefault = false;
};

struct AudioInputConfig {
    int device = -1;          ///< index into Devices(); -1 = the system default
    std::uint32_t sampleRate = 48000;
    std::uint32_t channels = 1; ///< 1 = mono (voice), 2 = stereo
    float bufferSeconds = 1.0f; ///< how much can wait unread before the oldest is dropped
};

enum class AudioInputState : std::uint8_t {
    Closed,
    WaitingForPermission, ///< web / mobile: the user has not answered yet
    Denied,               ///< permission refused or no device
    Running,
    Stopped,
};

class IAudioInput {
public:
    virtual ~IAudioInput() = default;
    virtual std::vector<AudioInputDevice> Devices() = 0;
    virtual bool Open(const AudioInputConfig& config) = 0;
    virtual void Close() = 0;
    virtual bool Start() = 0;
    virtual void Stop() = 0;
    virtual AudioInputState State() const = 0;
    virtual AudioInputConfig Config() const = 0;
    /// Captured interleaved samples since the last call (up to out.size()); returns how many were written.
    virtual std::size_t Read(std::span<float> out) = 0;
    virtual std::size_t Available() const = 0;
    /// Peak level of the most recent capture block, 0..1 (meters, voice activity).
    virtual float Level() const = 0;
    /// Samples lost because Read was not called often enough.
    virtual std::size_t Dropped() const = 0;
};

} // namespace macro
