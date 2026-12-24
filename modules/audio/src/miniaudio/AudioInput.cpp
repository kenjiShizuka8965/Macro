// IAudioInput backends: miniaudio capture devices (desktop) and getUserMedia through macro_web.js (web).
#include "macro/audio/AudioInput.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>

#include "macro/core/audio/RingBuffer.hpp"
#include "miniaudio.h"

namespace macro {

namespace {

/// What both backends share: the ring buffer the capture thread fills, the level meter, the state.
class BufferedInput : public IAudioInput {
public:
    AudioInputState State() const override { return m_state.load(); }
    AudioInputConfig Config() const override { return m_config; }
    std::size_t Read(std::span<float> out) override { return m_ring ? m_ring->Read(out) : 0; }
    std::size_t Available() const override { return m_ring ? m_ring->Available() : 0; }
    float Level() const override { return m_level.load(std::memory_order_relaxed); }
    std::size_t Dropped() const override { return m_ring ? m_ring->Dropped() : 0; }

    /// Capture thread: a block of interleaved samples.
    void Push(const float* samples, std::size_t count) {
        if (!m_ring) { return; }
        m_ring->Write(std::span<const float>(samples, count));
        float peak = 0;
        for (std::size_t i = 0; i < count; ++i) { peak = std::max(peak, std::fabs(samples[i])); }
        m_level.store(peak, std::memory_order_relaxed);
    }

protected:
    void Prepare(const AudioInputConfig& c) {
        m_config = c;
        m_config.channels = std::clamp<std::uint32_t>(c.channels, 1, 2);
        m_ring = std::make_unique<AudioRingBuffer>(std::size_t(float(m_config.sampleRate * m_config.channels) * std::max(c.bufferSeconds, 0.05f)));
    }
    AudioInputConfig m_config;
    std::unique_ptr<AudioRingBuffer> m_ring;
    std::atomic<float> m_level{0.0f};
    std::atomic<AudioInputState> m_state{AudioInputState::Closed};
};

#if defined(__wasm__)

__attribute__((import_module("webgl"), import_name("macro_web_mic_open"))) void macro_web_mic_open(int sampleRate, int channels);
__attribute__((import_module("webgl"), import_name("macro_web_mic_close"))) void macro_web_mic_close();

class WebAudioInput;
WebAudioInput* g_webInput = nullptr;
float g_micScratch[4096 * 2];

/// The browser's microphone: macro_web.js asks for permission (getUserMedia) and pushes captured blocks.
class WebAudioInput final : public BufferedInput {
public:
    WebAudioInput() { g_webInput = this; }
    ~WebAudioInput() override { Close(), g_webInput = nullptr; }
    std::vector<AudioInputDevice> Devices() override { return {{"Browser microphone", true}}; }
    bool Open(const AudioInputConfig& config) override {
        Close();
        Prepare(config);
        m_state = AudioInputState::Stopped;
        return true;
    }
    void Close() override {
        if (m_state != AudioInputState::Closed) { macro_web_mic_close(); }
        m_state = AudioInputState::Closed;
    }
    bool Start() override {
        if (m_state == AudioInputState::Closed) { return false; }
        m_state = AudioInputState::WaitingForPermission;
        macro_web_mic_open(int(m_config.sampleRate), int(m_config.channels));
        return true;
    }
    void Stop() override {
        if (m_state == AudioInputState::Running || m_state == AudioInputState::WaitingForPermission) { macro_web_mic_close(), m_state = AudioInputState::Stopped; }
    }
    void SetState(int s) { m_state = s == 1 ? AudioInputState::Running : AudioInputState::Denied; }
};

#else

/// A miniaudio capture device (WASAPI, CoreAudio, ALSA/PulseAudio...). The callback runs on miniaudio's thread.
class MiniaudioInput final : public BufferedInput {
public:
    explicit MiniaudioInput(bool nullBackend) : m_null(nullBackend) {}
    ~MiniaudioInput() override {
        Close();
        if (m_hasContext) { ma_context_uninit(&m_context), m_hasContext = false; } // (frees the device lists Devices() asked for)
    }
    std::vector<AudioInputDevice> Devices() override {
        std::vector<AudioInputDevice> out;
        if (!EnsureContext()) { return out; }
        ma_device_info* infos = nullptr;
        ma_uint32 count = 0;
        if (ma_context_get_devices(&m_context, nullptr, nullptr, &infos, &count) != MA_SUCCESS) { return out; }
        for (ma_uint32 i = 0; i < count; ++i) { out.push_back({infos[i].name, infos[i].isDefault != 0}); }
        m_infos.assign(infos, infos + count);
        return out;
    }
    bool Open(const AudioInputConfig& config) override {
        Close();
        if (!EnsureContext()) { m_state = AudioInputState::Denied; return false; }
        Prepare(config);
        ma_device_config cfg = ma_device_config_init(ma_device_type_capture);
        cfg.capture.format = ma_format_f32, cfg.capture.channels = m_config.channels, cfg.sampleRate = m_config.sampleRate;
        if (config.device >= 0) {
            if (m_infos.empty()) { Devices(); }
            if (std::size_t(config.device) < m_infos.size()) { cfg.capture.pDeviceID = &m_infos[std::size_t(config.device)].id; }
        }
        cfg.dataCallback = [](ma_device* device, void*, const void* input, ma_uint32 frames) {
            auto* self = static_cast<MiniaudioInput*>(device->pUserData);
            if (input) { self->Push(static_cast<const float*>(input), std::size_t(frames) * self->m_config.channels); }
        };
        cfg.pUserData = this;
        if (ma_device_init(&m_context, &cfg, &m_device) != MA_SUCCESS) { m_state = AudioInputState::Denied; return false; }
        m_open = true, m_state = AudioInputState::Stopped;
        return true;
    }
    void Close() override {
        if (m_open) { ma_device_uninit(&m_device), m_open = false; }
        m_state = AudioInputState::Closed;
    }
    bool Start() override {
        if (!m_open) { return false; }
        // Operating systems ask for permission on first use (macOS: a dialog; the app needs the
        // NSMicrophoneUsageDescription key in its bundle). Refusal shows up as a failed start or silence.
        const bool ok = ma_device_start(&m_device) == MA_SUCCESS;
        m_state = ok ? AudioInputState::Running : AudioInputState::Denied;
        return ok;
    }
    void Stop() override {
        if (m_open && m_state == AudioInputState::Running) { ma_device_stop(&m_device), m_state = AudioInputState::Stopped; }
    }

private:
    bool EnsureContext() {
        if (m_hasContext) { return true; }
        const ma_backend nullBackend[] = {ma_backend_null};
        m_hasContext = ma_context_init(m_null ? nullBackend : nullptr, m_null ? 1 : 0, nullptr, &m_context) == MA_SUCCESS;
        return m_hasContext;
    }

    bool m_null = false, m_hasContext = false, m_open = false;
    ma_context m_context{};
    ma_device m_device{};
    std::vector<ma_device_info> m_infos;

};

#endif

} // namespace

std::vector<std::string> SelectedAudioInput::ChoiceNames() {
    std::vector<std::string> names{kDefaultName};
    for (const AudioInputDevice& d : m_inner->Devices()) {
        std::string name = d.name.empty() ? std::string("Microphone") : d.name;
        int n = 1;
        while (std::find(names.begin(), names.end(), name) != names.end()) { name = d.name + " (" + std::to_string(++n) + ")"; }
        names.push_back(name);
    }
    return names;
}

bool SelectedAudioInput::Open(const AudioInputConfig& config) {
    m_requested = config;
    AudioInputConfig c = config;
    if (c.device < 0 && m_selected != kDefaultName) { // follow the setting: find the chosen device by name now
        const std::vector<std::string> names = ChoiceNames();
        const auto it = std::find(names.begin(), names.end(), m_selected);
        if (it != names.end()) { c.device = int(it - names.begin()) - 1; }
    }
    return m_inner->Open(c);
}

void SelectedAudioInput::Select(std::string_view name) {
    if (name == m_selected) { return; }
    m_selected = std::string(name);
    const AudioInputState s = m_inner->State();
    if (s == AudioInputState::Closed || m_requested.device >= 0) { return; } // not open, or the game pinned a device
    const bool running = s == AudioInputState::Running || s == AudioInputState::WaitingForPermission;
    m_inner->Close();
    if (Open(m_requested) && running) { m_inner->Start(); }
}

std::unique_ptr<IAudioInput> CreateDefaultAudioInput() {
#if defined(__wasm__)
    return std::make_unique<WebAudioInput>();
#else
    return std::make_unique<MiniaudioInput>(false);
#endif
}

std::unique_ptr<IAudioInput> CreateTestAudioInput() {
#if defined(__wasm__)
    return std::make_unique<WebAudioInput>();
#else
    return std::make_unique<MiniaudioInput>(true);
#endif
}

} // namespace macro

#if defined(__wasm__)
/// macro_web.js: scratch space for one captured block (interleaved), then push it.
extern "C" __attribute__((export_name("macro_web_mic_buffer"))) float* macro_web_mic_buffer() { return macro::g_micScratch; }
extern "C" __attribute__((export_name("macro_web_mic_push"))) void macro_web_mic_push(int samples) {
    if (macro::g_webInput && samples > 0) { macro::g_webInput->Push(macro::g_micScratch, std::size_t(std::min(samples, 4096 * 2))); }
}
/// 1 = running, 2 = denied / no device.
extern "C" __attribute__((export_name("macro_web_mic_state"))) void macro_web_mic_state(int state) {
    if (macro::g_webInput) { macro::g_webInput->SetState(state); }
}
#endif
