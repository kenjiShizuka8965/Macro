#include "macro/core/Sequencer.hpp"

#include <algorithm>
#include <cmath>
#include <memory>

#include "macro/core/Components.hpp"
#include "macro/core/Ecs.hpp"
#include "macro/core/Json.hpp"

namespace macro::seq {
namespace {

float Ease(Interp i, float t) {
    switch (i) {
    case Interp::Step: return 0.0f;
    case Interp::EaseIn: return t * t;
    case Interp::EaseOut: return 1.0f - (1.0f - t) * (1.0f - t);
    case Interp::EaseInOut: return t * t * (3.0f - 2.0f * t);
    case Interp::Linear:
    case Interp::Smooth: break;
    }
    return t;
}
void SortKeys(std::vector<Key>& keys) { std::stable_sort(keys.begin(), keys.end(), [](const Key& a, const Key& b) { return a.time < b.time; }); }

} // namespace

const char* InterpName(Interp i) {
    static const char* kNames[] = {"step", "linear", "smooth", "easeIn", "easeOut", "easeInOut"};
    return kNames[int(i)];
}

Track& Track::Add(float time, float v, Interp i) { keys.push_back({time, {v, 0, 0, 0}, i}), SortKeys(keys); return *this; }
Track& Track::Add(float time, Vec3 v, Interp i) { keys.push_back({time, {v.x, v.y, v.z, 0}, i}), SortKeys(keys); return *this; }
Track& Track::Add(float time, Quat q, Interp i) { keys.push_back({time, {q.x, q.y, q.z, q.w}, i}), SortKeys(keys); return *this; }
Track& Track::AddEvent(float time, std::string name, std::string payload) {
    events.push_back({time, std::move(name), std::move(payload)});
    std::stable_sort(events.begin(), events.end(), [](const EventKey& a, const EventKey& b) { return a.time < b.time; });
    return *this;
}
Track& Track::AddText(float time, float duration, std::string text) {
    texts.push_back({time, duration, std::move(text)});
    std::stable_sort(texts.begin(), texts.end(), [](const TextKey& a, const TextKey& b) { return a.time < b.time; });
    return *this;
}

Vec4 Track::Sample(float time) const {
    if (keys.empty()) { return {}; }
    if (time <= keys.front().time) { return keys.front().value; }
    if (time >= keys.back().time) { return keys.back().value; }
    const auto it = std::upper_bound(keys.begin(), keys.end(), time, [](float t, const Key& k) { return t < k.time; });
    const std::size_t i = std::size_t(it - keys.begin()) - 1;
    const Key& a = keys[i];
    const Key& b = keys[i + 1];
    const float span = b.time - a.time;
    const float u = span > 0 ? (time - a.time) / span : 1.0f;
    if (a.interp == Interp::Step) { return a.value; }
    const float e = Ease(a.interp, u);
    if (kind == Kind::Rotation) {
        const Quat q = Slerp(Quat{a.value.x, a.value.y, a.value.z, a.value.w}, Quat{b.value.x, b.value.y, b.value.z, b.value.w}, e);
        return {q.x, q.y, q.z, q.w};
    }
    if (a.interp == Interp::Smooth) { // cubic Hermite with Catmull-Rom tangents (uneven key spacing respected)
        const Key& p = i > 0 ? keys[i - 1] : a;
        const Key& n = i + 2 < keys.size() ? keys[i + 2] : b;
        const float dta = std::max(b.time - p.time, 1e-6f), dtb = std::max(n.time - a.time, 1e-6f);
        const Vec4 ma = (b.value - p.value) * (span / dta), mb = (n.value - a.value) * (span / dtb);
        const float u2 = u * u, u3 = u2 * u;
        return a.value * (2 * u3 - 3 * u2 + 1) + ma * (u3 - 2 * u2 + u) + b.value * (-2 * u3 + 3 * u2) + mb * (u3 - u2);
    }
    return a.value + (b.value - a.value) * e;
}

std::string_view Track::TextAt(float time) const {
    std::string_view shown;
    for (const TextKey& t : texts) {
        if (t.time > time) { break; }
        if (time < t.time + t.duration) { shown = t.text; } // (the latest one that is still on)
    }
    return shown;
}

float Track::End() const {
    float e = 0.0f;
    if (!keys.empty()) { e = std::max(e, keys.back().time); }
    if (!events.empty()) { e = std::max(e, events.back().time); }
    for (const TextKey& t : texts) { e = std::max(e, t.time + t.duration); }
    return e;
}

Track& Sequence::AddTrack(Track::Kind kind, std::string target, std::string property) {
    Track t;
    t.kind = kind, t.target = std::move(target), t.property = std::move(property);
    tracks.push_back(std::move(t));
    return tracks.back();
}
Track* Sequence::Find(std::string_view target, std::string_view property) {
    for (Track& t : tracks) { if (t.target == target && t.property == property) { return &t; } }
    return nullptr;
}
float Sequence::Length() const {
    if (length > 0.0f) { return length; }
    float e = 0.0f;
    for (const Track& t : tracks) { e = std::max(e, t.End()); }
    return e;
}

// --- player -----------------------------------------------------------------------------------------------------------
void SequencePlayer::Fire(double from, double to, Sink& sink) const {
    if (!sink.onEvent) { return; }
    for (const Track& t : m_seq->tracks) {
        if (t.muted || t.kind != Track::Kind::Event) { continue; }
        for (const EventKey& e : t.events) {
            if (double(e.time) > from && double(e.time) <= to) { sink.onEvent(t, e); }
        }
    }
}

void SequencePlayer::Apply(Sink& sink) const {
    const float t = float(m_time);
    for (const Track& tr : m_seq->tracks) {
        if (tr.muted) { continue; }
        switch (tr.kind) {
        case Track::Kind::Float: if (sink.onFloat && !tr.keys.empty()) { sink.onFloat(tr, tr.Sample(t).x); } break;
        case Track::Kind::Vec3: if (sink.onVec3 && !tr.keys.empty()) { sink.onVec3(tr, tr.Sample(t).Xyz()); } break;
        case Track::Kind::Rotation:
            if (sink.onRotation && !tr.keys.empty()) { const Vec4 q = tr.Sample(t); sink.onRotation(tr, Quat{q.x, q.y, q.z, q.w}.Normalized()); }
            break;
        case Track::Kind::Text: if (sink.onText) { sink.onText(tr, tr.TextAt(t)); } break;
        case Track::Kind::Event: break;
        }
    }
}

void SequencePlayer::Seek(double time, Sink& sink, bool fireEvents) {
    if (!m_seq) { return; }
    const double len = double(m_seq->Length());
    time = std::clamp(time, 0.0, len);
    if (fireEvents && time > m_time) { Fire(m_time, time, sink); }
    m_time = time;
    Apply(sink);
}

void SequencePlayer::Update(float dt, Sink& sink) {
    if (!m_seq) { return; }
    const double len = double(m_seq->Length());
    if (m_playing && dt > 0.0f && speed != 0.0f) {
        double next = m_time + double(dt) * double(speed);
        if (speed > 0.0f) {
            if (loop && len > 0.0) {
                // (an event at exactly 0 fires when a loop wraps onto it; the very first start does not fire it)
                while (next > len) { Fire(m_time, len, sink), Fire(-1.0, 0.0, sink), m_time = 0.0, next -= len; }
                Fire(m_time, next, sink);
            } else {
                next = std::min(next, len);
                Fire(m_time, next, sink);
                if (next >= len) { m_playing = false; }
            }
        } else { // backwards: no events
            if (loop && len > 0.0) { while (next < 0.0) { next += len; } } else { next = std::max(next, 0.0); if (next <= 0.0) { m_playing = false; } }
        }
        m_time = next;
    }
    Apply(sink);
}

// --- world binding ----------------------------------------------------------------------------------------------------
Sink WorldSink(World& world, Sink fallback) {
    auto cache = std::make_shared<std::unordered_map<std::string, Entity>>();
    auto find = [&world, cache](const std::string& name) -> Transform3D* {
        auto it = cache->find(name);
        if (it == cache->end() || !world.IsAlive(it->second)) {
            cache->erase(name);
            world.Each<Name>([&](Entity e, Name& n) { if (n.View() == name) { (*cache)[name] = e; } });
            it = cache->find(name);
            if (it == cache->end()) { return nullptr; }
        }
        return world.Get<Transform3D>(it->second);
    };
    Sink s = fallback;
    s.onVec3 = [find, fb = fallback.onVec3](const Track& t, Vec3 v) {
        Transform3D* tr = (t.property == "position" || t.property == "scale") ? find(t.target) : nullptr;
        if (tr) { (t.property == "position" ? tr->position : tr->scale) = v; } else if (fb) { fb(t, v); }
    };
    s.onRotation = [find, fb = fallback.onRotation](const Track& t, Quat q) {
        Transform3D* tr = t.property == "rotation" ? find(t.target) : nullptr;
        if (tr) { tr->rotation = q; } else if (fb) { fb(t, q); }
    };
    return s;
}

// --- JSON -------------------------------------------------------------------------------------------------------------
namespace {
const char* KindName(Track::Kind k) {
    static const char* kNames[] = {"float", "vec3", "rotation", "event", "text"};
    return kNames[int(k)];
}
} // namespace

std::optional<Sequence> ParseSequenceJson(std::string_view text, std::string* error) {
    auto fail = [&](std::string m) -> std::optional<Sequence> { if (error) { *error = std::move(m); } return std::nullopt; };
    std::string err;
    const Json doc = Json::Parse(text, &err);
    if (!doc.IsObject()) { return fail(err.empty() ? "not a sequence" : err); }
    Sequence s;
    s.name = std::string(doc["name"].String(""));
    s.length = std::max(0.0f, doc["length"].Float(0.0f));
    for (const Json& jt : doc["tracks"].Items()) {
        const std::string_view kind = jt["kind"].String("float");
        Track::Kind k;
        if (kind == "float") { k = Track::Kind::Float; } else if (kind == "vec3") { k = Track::Kind::Vec3; }
        else if (kind == "rotation") { k = Track::Kind::Rotation; } else if (kind == "event") { k = Track::Kind::Event; }
        else if (kind == "text") { k = Track::Kind::Text; } else { return fail("unknown track kind " + std::string(kind)); }
        Track& t = s.AddTrack(k, std::string(jt["target"].String("")), std::string(jt["property"].String("")));
        t.muted = jt["muted"].Bool(false);
        for (const Json& jk : jt["keys"].Items()) {
            const float time = std::max(0.0f, jk["t"].Float(0.0f));
            if (k == Track::Kind::Event) { t.AddEvent(time, std::string(jk["name"].String("")), std::string(jk["payload"].String(""))); continue; }
            if (k == Track::Kind::Text) { t.AddText(time, std::max(0.0f, jk["duration"].Float(2.0f)), std::string(jk["text"].String(""))); continue; }
            Key key;
            key.time = time;
            const std::string_view in = jk["interp"].String("linear");
            for (int i = 0; i < 6; ++i) { if (in == InterpName(Interp(i))) { key.interp = Interp(i); } }
            const Json& v = jk["v"];
            if (v.IsNumber()) { key.value = {v.Float(), 0, 0, 0}; }
            else { key.value = {v[0].Float(), v[1].Float(), v[2].Float(), k == Track::Kind::Rotation ? v[3].Float(1.0f) : 0.0f}; }
            t.keys.push_back(key);
        }
        SortKeys(t.keys);
    }
    return s;
}

std::string SaveSequenceJson(const Sequence& s) {
    std::vector<Json> tracks;
    for (const Track& t : s.tracks) {
        std::vector<Json> keys;
        if (t.kind == Track::Kind::Event) {
            for (const EventKey& e : t.events) { keys.push_back(Json::MakeObject({{"t", Json::MakeNumber(e.time)}, {"name", Json::MakeString(e.name)}, {"payload", Json::MakeString(e.payload)}})); }
        } else if (t.kind == Track::Kind::Text) {
            for (const TextKey& e : t.texts) { keys.push_back(Json::MakeObject({{"t", Json::MakeNumber(e.time)}, {"duration", Json::MakeNumber(e.duration)}, {"text", Json::MakeString(e.text)}})); }
        } else {
            for (const Key& k : t.keys) {
                Json v;
                if (t.kind == Track::Kind::Float) { v = Json::MakeNumber(k.value.x); }
                else {
                    std::vector<Json> c = {Json::MakeNumber(k.value.x), Json::MakeNumber(k.value.y), Json::MakeNumber(k.value.z)};
                    if (t.kind == Track::Kind::Rotation) { c.push_back(Json::MakeNumber(k.value.w)); }
                    v = Json::MakeArray(std::move(c));
                }
                keys.push_back(Json::MakeObject({{"t", Json::MakeNumber(k.time)}, {"v", std::move(v)}, {"interp", Json::MakeString(InterpName(k.interp))}}));
            }
        }
        std::vector<Json::Member> m = {{"kind", Json::MakeString(KindName(t.kind))}, {"target", Json::MakeString(t.target)}, {"property", Json::MakeString(t.property)}};
        if (t.muted) { m.push_back({"muted", Json::MakeBool(true)}); }
        m.push_back({"keys", Json::MakeArray(std::move(keys))});
        tracks.push_back(Json::MakeObject(std::move(m)));
    }
    return Json::MakeObject({{"name", Json::MakeString(s.name)}, {"length", Json::MakeNumber(s.length)}, {"tracks", Json::MakeArray(std::move(tracks))}}).Dump();
}

} // namespace macro::seq
