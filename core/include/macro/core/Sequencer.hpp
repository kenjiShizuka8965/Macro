#pragma once
// Cutscene / timeline sequencer: a Sequence holds tracks of keys (numbers, vectors, rotations, events, timed text),
// each aimed at a named target and property ("door" / "position", "camera" / "fov", "subtitles" / "line"). A
// SequencePlayer plays it (speed, loop, scrubbing) and hands values to a Sink: callbacks you bind to anything, or
// WorldSink, which moves entities found by their Name component (position / rotation / scale of Transform3D).
// Events fire once when playback crosses them (also across a loop's wrap), never on a scrub unless asked.
// Sequences read from / write to JSON so a timeline editor and the game share files.

#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "macro/core/Math.hpp"
#include "macro/core/Math3D.hpp"

namespace macro { class World; }

namespace macro::seq {

enum class Interp : std::uint8_t { Step, Linear, Smooth, EaseIn, EaseOut, EaseInOut }; ///< how a key leads to the next
const char* InterpName(Interp i);

struct Key {
    float time = 0.0f;
    Vec4 value{};          ///< x for numbers, xyz for vectors, xyzw for rotations (a quaternion)
    Interp interp = Interp::Linear;
};
struct EventKey { float time = 0.0f; std::string name, payload; };
struct TextKey { float time = 0.0f, duration = 2.0f; std::string text; };

struct Track {
    enum class Kind : std::uint8_t { Float, Vec3, Rotation, Event, Text };
    Kind kind = Kind::Float;
    std::string target, property;
    std::vector<Key> keys;           ///< Float / Vec3 / Rotation (kept sorted by time)
    std::vector<EventKey> events;    ///< Event
    std::vector<TextKey> texts;      ///< Text
    bool muted = false;

    Track& Add(float time, float v, Interp i = Interp::Linear);
    Track& Add(float time, Vec3 v, Interp i = Interp::Linear);
    Track& Add(float time, Quat q, Interp i = Interp::Linear);
    Track& AddEvent(float time, std::string name, std::string payload = {});
    Track& AddText(float time, float duration, std::string text);
    /// The value at `time` (held before the first / after the last key). Rotations slerp.
    Vec4 Sample(float time) const;
    /// The text showing at `time` (empty when none).
    std::string_view TextAt(float time) const;
    float End() const;
};

struct Sequence {
    std::string name;
    float length = 0.0f;             ///< 0: the last key's time
    std::deque<Track> tracks;        ///< (a deque: references from AddTrack stay valid as more are added)
    Track& AddTrack(Track::Kind kind, std::string target, std::string property);
    Track* Find(std::string_view target, std::string_view property);
    float Length() const;
};

struct Sink {
    std::function<void(const Track& track, float value)> onFloat;
    std::function<void(const Track& track, Vec3 value)> onVec3;
    std::function<void(const Track& track, Quat value)> onRotation;
    std::function<void(const Track& track, const EventKey& event)> onEvent;
    std::function<void(const Track& track, std::string_view text)> onText; ///< every update (empty = nothing showing)
};

class SequencePlayer {
public:
    explicit SequencePlayer(const Sequence* sequence = nullptr) : m_seq(sequence) {}
    void SetSequence(const Sequence* sequence) { m_seq = sequence, m_time = 0.0, m_playing = false; }
    float speed = 1.0f;
    bool loop = false;
    void Play() { m_playing = true; }
    void Pause() { m_playing = false; }
    void Stop() { m_playing = false, m_time = 0.0; }
    /// Jumps to `time`; with fireEvents, the events between the old and new time fire (forward jumps only).
    void Seek(double time, Sink& sink, bool fireEvents = false);
    /// Advances by dt * speed (when playing), fires crossed events, then applies every track at the new time.
    void Update(float dt, Sink& sink);
    double Time() const { return m_time; }
    bool Playing() const { return m_playing; }
    bool Finished() const { return m_seq && !loop && m_time >= double(m_seq->Length()); }

private:
    void Fire(double from, double to, Sink& sink) const;
    void Apply(Sink& sink) const;
    const Sequence* m_seq = nullptr;
    double m_time = 0.0;
    bool m_playing = false;
};

/// Moves entities by Name: "position" / "rotation" / "scale" (Vec3 / Rotation tracks) of their Transform3D.
/// Other properties and events go to `fallback` (if given).
Sink WorldSink(World& world, Sink fallback = {});

std::optional<Sequence> ParseSequenceJson(std::string_view json, std::string* error = nullptr);
std::string SaveSequenceJson(const Sequence& sequence);

} // namespace macro::seq
