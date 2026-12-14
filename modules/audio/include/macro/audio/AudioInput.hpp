#pragma once
// The audio module's IAudioInput backends (core/audio/IAudioInput.hpp). The module provides the default one as a
// service; it opens nothing until the game calls Open/Start (no permission prompt at launch).
#include <memory>
#include <string>
#include <string_view>

#include "macro/core/audio/IAudioInput.hpp"

namespace macro {

/// miniaudio capture (desktop) or the browser microphone (web).
std::unique_ptr<IAudioInput> CreateDefaultAudioInput();
/// Desktop: miniaudio's null backend (captures silence, no hardware) for tests. Web: same as the default.
std::unique_ptr<IAudioInput> CreateTestAudioInput();

/// The device the player chose in the settings ("audio.microphone"): wraps a backend so that Open with device -1
/// (what games pass) opens the chosen device, and Select() moves a running capture to another device at once.
class SelectedAudioInput final : public IAudioInput {
public:
    static constexpr const char* kDefaultName = "System default";
    explicit SelectedAudioInput(std::unique_ptr<IAudioInput> inner) : m_inner(std::move(inner)) {}
    /// "System default" or a device name from Devices(); reopens a running capture on it.
    void Select(std::string_view name);
    /// Setting choices: "System default" + the devices present now (duplicate names numbered).
    std::vector<std::string> ChoiceNames();

    std::vector<AudioInputDevice> Devices() override { return m_inner->Devices(); }
    bool Open(const AudioInputConfig& config) override;
    void Close() override { m_inner->Close(); }
    bool Start() override { return m_inner->Start(); }
    void Stop() override { m_inner->Stop(); }
    AudioInputState State() const override { return m_inner->State(); }
    AudioInputConfig Config() const override { return m_requested; }
    std::size_t Read(std::span<float> out) override { return m_inner->Read(out); }
    std::size_t Available() const override { return m_inner->Available(); }
    float Level() const override { return m_inner->Level(); }
    std::size_t Dropped() const override { return m_inner->Dropped(); }

private:
    std::unique_ptr<IAudioInput> m_inner;
    std::string m_selected = kDefaultName;
    AudioInputConfig m_requested; ///< what the game asked for (device -1 = follow the setting)
};

} // namespace macro
