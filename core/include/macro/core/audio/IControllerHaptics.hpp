#pragma once
// HD haptics: controllers whose rumble is a pair of voice-coil actuators driven by an audio signal (DualSense over
// USB: a 4-channel audio device, channels 3 and 4 move the left and right actuators). The game sends audio, at any
// sample rate, exactly like a sound: a ring buffer it pushes into, or a function the audio thread calls to fill the
// next block. Provided by the audio module as a service (desktop). Ordinary rumble motors: IInput::Rumble.
//
//   auto* haptics = ctx.services->Get<IControllerHaptics>();
//   if (haptics && !haptics->Devices().empty()) {
//       haptics->Start(0, [phase = 0.0f](std::span<float> lr, int rate) mutable {   // the audio thread
//           for (std::size_t i = 0; i < lr.size(); i += 2) {                       // interleaved left, right
//               const float s = std::sin(phase) * 0.8f;                              // 160 Hz: a firm buzz
//               lr[i] = s, lr[i + 1] = s;
//               phase += 6.2831853f * 160.0f / float(rate);
//           }
//       }, 48000);
//   }
//
// The fill function runs on the audio thread: no locks, no allocation, no blocking calls; keep its state in the
// lambda (or atomics the game writes).
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace macro {

class AudioRingBuffer;

/// Fills `interleaved` (frames x channels floats) with the next block of audio; `sampleRate` is the stream's.
using AudioFill = std::function<void(std::span<float> interleaved, int sampleRate)>;

class IControllerHaptics {
public:
    virtual ~IControllerHaptics() = default;
    /// The haptics-capable controllers found (names), refreshed by Refresh(); index = the `device` below.
    virtual std::vector<std::string> Devices() const = 0;
    /// Looks for controllers again (hot-plug). Cheap enough for a settings screen, not every frame.
    virtual void Refresh() = 0;
    /// Drives `device`'s actuators from `fill` (stereo: left, right) until Stop. Replaces what was playing.
    virtual bool Start(int device, AudioFill fill, int sampleRate) = 0;
    /// The same from a ring buffer the game pushes stereo samples into (silence while it runs dry).
    virtual bool StartStream(int device, std::shared_ptr<AudioRingBuffer> stereo, int sampleRate) = 0;
    virtual void Stop(int device) = 0;
    /// Still playing: false after Stop, and when the device stopped by itself (unplugged, or the controller's audio went
    /// to sleep): call Start again to resume.
    virtual bool Running(int device) const = 0;
};

} // namespace macro
