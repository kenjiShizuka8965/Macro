#pragma once
// Replays: record a play-through (frame times + input), play it back exactly - for bug reports, performance tests
// from real play, and determinism checks.
//
//   game --record run.mrp      play; every frame's delta time and input state go to run.mrp
//   game --replay run.mrp      the same frames again (live input ignored); quits at the end and reports desyncs
//
// What makes it exact: the engine runs on the recorded delta times (so the fixed-step simulation sees the same
// steps), the random seed is stored, and the input module replaces its state with the recorded one each frame.
// Modules add "checks" (a hash of their state, e.g. physics body positions); on playback a different hash is a
// desync, logged with the frame - the first sign that something is not deterministic.
//
// File: "MACRORPL" + version + seed + fixed Hz, then per frame: chunk count, and per chunk a four-character tag,
// a size and the bytes. Modules own their chunks' contents.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <span>
#include <string>
#include <vector>
#include "macro/core/NonCopyable.hpp"

namespace macro {

constexpr std::uint32_t ReplayTag(const char (&t)[5]) noexcept {
    return std::uint32_t(std::uint8_t(t[0])) | std::uint32_t(std::uint8_t(t[1])) << 8 | std::uint32_t(std::uint8_t(t[2])) << 16 |
           std::uint32_t(std::uint8_t(t[3])) << 24;
}

class Replay : public NonCopyable {
public:
    ~Replay() { Stop(); }
    enum class Mode : std::uint8_t { Off, Record, Play };

    bool StartRecording(const std::string& path, std::uint64_t seed, double fixedHz);
    /// Opens a recording; `seed` / `fixedHz` receive what it was made with.
    bool StartPlayback(const std::string& path, std::uint64_t& seed, double& fixedHz);
    void Stop();
    Mode GetMode() const noexcept { return m_mode; }
    bool Recording() const noexcept { return m_mode == Mode::Record; }
    bool Playing() const noexcept { return m_mode == Mode::Play; }
    const std::string& Error() const noexcept { return m_error; }

    /// Engine, at the start of a frame: Play loads the next frame (false at the end of the recording).
    bool BeginFrame();
    /// Engine, at the end of a frame: Record writes it.
    void EndFrame();

    /// Recording: adds a chunk to this frame.
    void Write(std::uint32_t tag, const void* data, std::size_t size);
    template <typename T>
    void WriteValue(std::uint32_t tag, const T& value) { Write(tag, &value, sizeof(T)); }
    /// Playback: this frame's chunk (empty if the recording has none).
    std::span<const std::byte> Read(std::uint32_t tag) const;
    template <typename T>
    bool ReadValue(std::uint32_t tag, T& value) const {
        const auto bytes = Read(tag);
        if (bytes.size() != sizeof(T)) { return false; }
        std::memcpy(&value, bytes.data(), sizeof(T));
        return true;
    }
    /// Determinism check: records `hash`, or compares it on playback (a mismatch counts as a desync).
    void Check(std::uint32_t tag, std::uint64_t hash);

    std::uint64_t Frame() const noexcept { return m_frame; }
    std::uint64_t Desyncs() const noexcept { return m_desyncs; }
    std::uint64_t FirstDesyncFrame() const noexcept { return m_firstDesync; }

private:
    struct Chunk {
        std::uint32_t tag;
        std::vector<std::byte> bytes;
    };
    Mode m_mode = Mode::Off;
    std::FILE* m_file = nullptr; ///< C stdio: also in the Web build (no iostreams there)
    std::vector<Chunk> m_chunks; ///< this frame
    std::uint64_t m_frame = 0, m_desyncs = 0, m_firstDesync = 0;
    std::string m_error;
};

} // namespace macro
