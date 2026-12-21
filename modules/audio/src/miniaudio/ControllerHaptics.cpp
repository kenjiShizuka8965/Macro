// HD haptics through a controller's own audio device. A DualSense connected by USB is also a 4-channel sound card:
// channels 1-2 go to its speaker / headphone jack and channels 3-4 drive the left and right voice-coil actuators.
// Each controller gets its own miniaudio playback device here, opened with 4 channels; the game's stereo haptic
// signal is written to channels 3-4 and the speaker channels stay silent. (Over Bluetooth the controller has no
// audio device: haptics then need the HID protocol, not done yet.)
#include "ControllerHaptics.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <string>
#include <vector>
#include "macro/core/audio/RingBuffer.hpp"
#include "miniaudio.h"

namespace macro {

#if defined(__wasm__)
std::unique_ptr<IControllerHaptics> CreateControllerHaptics() { return nullptr; }
#else
namespace {

/// Controllers known to take haptics as audio, by (part of) their device name.
bool IsHapticsController(std::string_view name) {
    for (std::string_view known : {"DualSense", "Wireless Controller"}) {
        if (name.find(known) != std::string_view::npos) { return true; }
    }
    return false;
}

class MiniaudioControllerHaptics final : public IControllerHaptics {
public:
    MiniaudioControllerHaptics() {
        m_haveContext = ma_context_init(nullptr, 0, nullptr, &m_context) == MA_SUCCESS;
        Refresh();
    }
    ~MiniaudioControllerHaptics() override {
        for (std::size_t i = 0; i < m_outputs.size(); ++i) { Stop(int(i)); }
        if (m_haveContext) { ma_context_uninit(&m_context); }
    }

    std::vector<std::string> Devices() const override {
        std::vector<std::string> out;
        for (const Output& o : m_outputs) { out.push_back(o.name); }
        return out;
    }

    void Refresh() override {
        if (!m_haveContext) { return; }
        ma_device_info* infos = nullptr;
        ma_uint32 count = 0;
        if (ma_context_get_devices(&m_context, &infos, &count, nullptr, nullptr) != MA_SUCCESS) { return; }
        std::vector<Output> found;
        for (ma_uint32 i = 0; i < count; ++i) {
            if (!IsHapticsController(infos[i].name)) { continue; }
            ma_device_info full{};
            if (ma_context_get_device_info(&m_context, ma_device_type_playback, &infos[i].id, &full) != MA_SUCCESS) { continue; }
            bool fourChannels = full.nativeDataFormatCount == 0; // (unknown: try)
            for (ma_uint32 f = 0; f < full.nativeDataFormatCount; ++f) {
                fourChannels = fourChannels || full.nativeDataFormats[f].channels >= 4 || full.nativeDataFormats[f].channels == 0;
            }
            if (!fourChannels) { continue; } // a headset with a matching name, or the Bluetooth profile
            Output o;
            o.name = infos[i].name, o.id = infos[i].id;
            // Keep a running one where it was (same name): hot-plug refreshes mustn't cut a playing effect.
            for (Output& old : m_outputs) {
                if (old.name == o.name && old.running) { found.push_back(std::move(old)); o.name.clear(); break; }
            }
            if (!o.name.empty()) { found.push_back(std::move(o)); }
        }
        for (Output& old : m_outputs) { if (old.running && std::none_of(found.begin(), found.end(), [&](const Output& f) { return f.device == old.device; })) { StopOutput(old); } }
        m_outputs = std::move(found);
    }

    bool Start(int device, AudioFill fill, int sampleRate) override {
        if (!fill) { return false; }
        return Open(device, std::move(fill), nullptr, sampleRate);
    }
    bool StartStream(int device, std::shared_ptr<AudioRingBuffer> stereo, int sampleRate) override {
        if (!stereo) { return false; }
        return Open(device, {}, std::move(stereo), sampleRate);
    }
    void Stop(int device) override {
        if (device >= 0 && std::size_t(device) < m_outputs.size()) { StopOutput(m_outputs[std::size_t(device)]); }
    }
    bool Running(int device) const override {
        if (device < 0 || std::size_t(device) >= m_outputs.size()) { return false; }
        const Output& o = m_outputs[std::size_t(device)];
        return o.running && o.source && !o.source->stopped.load() && o.device && ma_device_is_started(o.device.get());
    }

private:
    struct Source { // what the audio thread reads (owned by the Output; stable address while the device runs)
        AudioFill fill;
        std::shared_ptr<AudioRingBuffer> ring;
        std::vector<float> stereo; ///< scratch: one block of left / right
        std::atomic<bool> stopped{false}; ///< the device stopped by itself (unplugged, the controller's audio went to sleep)
    };
    struct Output {
        std::string name;
        ma_device_id id{};
        std::unique_ptr<ma_device> device;
        std::unique_ptr<Source> source;
        bool running = false;
    };

    bool Open(int index, AudioFill fill, std::shared_ptr<AudioRingBuffer> ring, int sampleRate) {
        if (!m_haveContext || index < 0 || std::size_t(index) >= m_outputs.size() || sampleRate <= 0) { return false; }
        Output& o = m_outputs[std::size_t(index)];
        StopOutput(o);
        o.source = std::make_unique<Source>();
        o.source->fill = std::move(fill), o.source->ring = std::move(ring);
        o.source->stereo.resize(48000 / 10 * 2); // up to 100 ms blocks at 48 kHz (bigger blocks are filled in pieces)
        ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
        cfg.playback.pDeviceID = &o.id, cfg.playback.format = ma_format_f32, cfg.playback.channels = 4;
        cfg.sampleRate = ma_uint32(sampleRate); // (the device converts if it runs at another rate)
        cfg.performanceProfile = ma_performance_profile_low_latency;
        cfg.pUserData = o.source.get();
        cfg.notificationCallback = [](const ma_device_notification* n) { // stopped / rerouted under us: Running() says so
            if (n->type == ma_device_notification_type_stopped || n->type == ma_device_notification_type_interruption_began) {
                static_cast<Source*>(n->pDevice->pUserData)->stopped = true;
            }
        };
        cfg.dataCallback = [](ma_device* d, void* out, const void*, ma_uint32 frames) {
            Source& s = *static_cast<Source*>(d->pUserData);
            auto* dst = static_cast<float*>(out);
            std::memset(dst, 0, std::size_t(frames) * 4 * sizeof(float));
            const ma_uint32 rate = d->sampleRate;
            for (ma_uint32 done = 0; done < frames;) {
                const ma_uint32 n = std::min<ma_uint32>(frames - done, ma_uint32(s.stereo.size() / 2));
                const std::span<float> lr(s.stereo.data(), std::size_t(n) * 2);
                std::fill(lr.begin(), lr.end(), 0.0f);
                if (s.fill) { s.fill(lr, int(rate)); }
                else if (s.ring) { s.ring->Read(lr); } // (underrun: the rest stays silent)
                for (ma_uint32 f = 0; f < n; ++f) { // channels 3 and 4: the actuators
                    dst[(done + f) * 4 + 2] = std::clamp(lr[f * 2], -1.0f, 1.0f);
                    dst[(done + f) * 4 + 3] = std::clamp(lr[f * 2 + 1], -1.0f, 1.0f);
                }
                done += n;
            }
        };
        o.device = std::make_unique<ma_device>();
        if (ma_device_init(&m_context, &cfg, o.device.get()) != MA_SUCCESS) { o.device.reset(), o.source.reset(); return false; }
        if (o.device->playback.channels < 4 || ma_device_start(o.device.get()) != MA_SUCCESS) { // (2 channels: not the haptics endpoint)
            ma_device_uninit(o.device.get()), o.device.reset(), o.source.reset();
            return false;
        }
        o.running = true;
        return true;
    }

    void StopOutput(Output& o) {
        if (o.device) { ma_device_uninit(o.device.get()); } // (stops it and waits for the callback to finish)
        o.device.reset(), o.source.reset();
        o.running = false;
    }

    ma_context m_context{};
    bool m_haveContext = false;
    std::vector<Output> m_outputs;
};

} // namespace

std::unique_ptr<IControllerHaptics> CreateControllerHaptics() { return std::make_unique<MiniaudioControllerHaptics>(); }
#endif

} // namespace macro
