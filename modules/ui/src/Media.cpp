// Media elements and the document timeline: embedded players (<video>, <audio>, <model>, <splat>, game views) and
// SMIL-style timing (begin / end / dur / fill) so a scene can be orchestrated in markup alone:
//
//   <video id="intro" src="game://movies/intro.mp4" begin="0s" fill="freeze"></video>
//   <audio id="rain" src="game://audio/rain.ogg" begin="intro.end" loop volume="0.6"></audio>
//   <img id="alice" class="left" src="alice-happy.png" begin="intro.end+0.5s" end="rain.begin+8s">
//   <model id="ship" src="game://models/ship.glb" begin="alice.end" animation="fly"></model>
//
// A script drives the rest with Document::Command ("play rain", "begin alice", "seek intro 3") and listens to
// TakeTimelineEvents ("begin", "end", "ended").
#include <cstdlib>
#include "macro/ui/Ui.hpp"

namespace macro::ui {
namespace {

std::string_view Trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\n' || s.front() == '\r')) { s.remove_prefix(1); }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\n' || s.back() == '\r')) { s.remove_suffix(1); }
    return s;
}

/// "2s", "1.5", "500ms", "1min", "0:01:30" -> seconds.
bool ParseClock(std::string_view t, double& out) {
    t = Trim(t);
    if (t.empty()) { return false; }
    double scale = 1;
    if (t.ends_with("ms")) { scale = 0.001, t.remove_suffix(2); }
    else if (t.ends_with("min")) { scale = 60, t.remove_suffix(3); }
    else if (t.ends_with("h")) { scale = 3600, t.remove_suffix(1); }
    else if (t.ends_with("s")) { t.remove_suffix(1); }
    if (t.find(':') != std::string_view::npos) { // clock value h:m:s / m:s
        double total = 0;
        std::size_t at = 0;
        while (true) {
            const std::size_t colon = t.find(':', at);
            const std::string part(t.substr(at, colon == std::string_view::npos ? std::string_view::npos : colon - at));
            char* end = nullptr;
            const double v = std::strtod(part.c_str(), &end);
            if (part.empty() || end != part.c_str() + part.size()) { return false; }
            total = total * 60 + v;
            if (colon == std::string_view::npos) { break; }
            at = colon + 1;
        }
        out = total * scale;
        return true;
    }
    const std::string s(t);
    char* end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (s.empty() || end != s.c_str() + s.size()) { return false; }
    out = v * scale;
    return true;
}

bool Flag(const Node& n, std::string_view name, std::string* value = nullptr) {
    for (const auto& [k, v] : n.attributes) {
        if (k == name) { if (value) { *value = v; } return true; }
    }
    return false;
}

/// Tags that are players or views (an embed factory may serve them).
bool EmbedTag(const Node& n, std::string* tag) {
    if (n.tag == "video" || n.tag == "audio" || n.tag == "model" || n.tag == "splat") { *tag = n.tag; return true; }
    std::string view;
    if (n.tag == "canvas" && Flag(n, "view", &view) && !view.empty()) { *tag = "view:" + view; return true; }
    std::string embed;
    if (Flag(n, "embed", &embed) && !embed.empty()) { *tag = embed; return true; } // (any element: embed="my-thing")
    return false;
}

} // namespace

void Document::ScanMedia() {
    m_mediaScanned = m_nodes.size();
    for (Node& n : m_nodes) {
        if (n.media || n.tag == "#text") { continue; }
        std::string tag, v;
        const bool embed = EmbedTag(n, &tag);
        const bool timed = Flag(n, "begin") || Flag(n, "end") || Flag(n, "dur");
        if (!embed && !timed) { continue; }
        auto m = std::make_shared<MediaState>();
        m->timed = timed;
        Flag(n, "begin", &m->beginSpec), Flag(n, "end", &m->endSpec), Flag(n, "dur", &m->durSpec);
        if (timed && m->beginSpec.empty()) { m->beginSpec = "0s"; } // (end / dur alone: begins at the start)
        m->active = !timed;
        m->loop = Flag(n, "loop"), m->muted = Flag(n, "muted"), m->autoplay = Flag(n, "autoplay"), m->controls = Flag(n, "controls");
        if (Flag(n, "fill", &v)) { m->freeze = v == "freeze"; }
        if (Flag(n, "enter", &v)) { ParseClock(v.substr(0, v.find(' ')), m->enterDur), m->enterCss = v.find("css") != std::string::npos; }
        if (Flag(n, "exit", &v)) { ParseClock(v.substr(0, v.find(' ')), m->exitDur), m->exitCss = v.find("css") != std::string::npos; }
        if (Flag(n, "volume", &v)) { m->volume = std::clamp(float(std::atof(v.c_str())), 0.0f, 1.0f); }
        if (Flag(n, "playbackrate", &v) || Flag(n, "rate", &v)) { m->rate = std::max(0.0f, float(std::atof(v.c_str()))); }
        m->playing = m->autoplay && !timed; // (timed media start playing at their begin)
        if (embed && n.imageSize.x <= 0) { n.imageSize = {300, 150}; } // (HTML's default replaced size until the content says)
        n.media = std::move(m);
    }
}

/// One begin / end value: "2s", "intro.begin", "intro.end-0.5s", "click", "alice.click+1s", "indefinite".
bool Document::ResolveTime(std::string_view spec, NodeId self, double& out) const {
    bool any = false;
    double best = 1e300;
    std::size_t at = 0;
    while (at <= spec.size()) { // a ';' list: the earliest resolved value
        const std::size_t semi = spec.find(';', at);
        std::string_view one = Trim(spec.substr(at, semi == std::string_view::npos ? std::string_view::npos : semi - at));
        at = semi == std::string_view::npos ? spec.size() + 1 : semi + 1;
        if (one.empty() || one == "indefinite") { continue; }
        double t = 0;
        if (ParseClock(one, t)) { any = true, best = std::min(best, t); continue; }
        // syncbase / event: [id.]begin|end|click [+|- offset]
        double offset = 0;
        std::size_t sign = one.find_first_of("+-", 1);
        if (sign != std::string_view::npos) {
            if (!ParseClock(one.substr(sign + 1), offset)) { continue; }
            if (one[sign] == '-') { offset = -offset; }
            one = Trim(one.substr(0, sign));
        }
        const std::size_t dot = one.rfind('.');
        const std::string_view targetId = dot == std::string_view::npos ? std::string_view{} : one.substr(0, dot);
        const std::string_view what = dot == std::string_view::npos ? one : one.substr(dot + 1);
        const NodeId target = targetId.empty() ? self : FindById(targetId);
        if (target == kNoNode || !m_nodes[target].media) { continue; }
        const MediaState& tm = *m_nodes[target].media;
        double base = -1;
        if (what == "begin" && tm.begun) { base = tm.beginAt; }
        else if (what == "end" && tm.endAt >= 0) { base = tm.endAt; }
        else if (what == "end" && !tm.timed && tm.endedAt >= 0) { base = tm.endedAt; } // (untimed media: when it finished)
        else if (what == "click" && tm.clickedAt >= 0) { base = tm.clickedAt; }
        if (base < 0) { continue; }
        any = true, best = std::min(best, base + offset);
    }
    if (any) { out = best; }
    return any;
}

void Document::UpdateMedia(float dt) {
    if (m_mediaScanned != m_nodes.size()) { ScanMedia(); }
    m_timeline += double(std::max(0.0f, dt));
    const double now = m_timeline;
    auto event = [&](NodeId id, std::string kind, double t, std::string detail = {}) {
        m_timelineEvents.push_back({id, m_nodes[id].id, std::move(kind), t, std::move(detail)});
    };
    for (NodeId i = 0; i < NodeId(m_nodes.size()); ++i) {
        if (!m_nodes[i].media) { continue; }
        MediaState& m = *m_nodes[i].media;
        // ---- the timeline
        if (m.timed) {
            if (!m.begun) {
                double t = 0;
                if (ResolveTime(m.beginSpec, i, t) && now >= t) {
                    m.begun = true, m.beginAt = t, m.active = true, m.endAt = -1;
                    m.playing = true, m.ended = false, m.seekTo = now - t > 0.1 ? now - t : 0; // (late by more than a frame: catch up)
                    event(i, "begin", t);
                }
            }
            if (m.begun && m.endAt < 0) {
                double end = 1e300, t = 0;
                if (!m.endSpec.empty() && ResolveTime(m.endSpec, i, t) && t >= m.beginAt) { end = std::min(end, t); }
                if (!m.durSpec.empty()) {
                    if (m.durSpec == "media") { if (m.duration >= 0) { end = std::min(end, m.beginAt + m.duration); } }
                    else if (ParseClock(m.durSpec, t)) { end = std::min(end, m.beginAt + t); }
                }
                if (m.endSpec.empty() && m.durSpec.empty() && m.embed && m.ended && !m.loop) { end = std::min(end, m.endedAt); } // (media: its own length)
                if (now >= end) {
                    m.endAt = end, m.playing = false;
                    if (!m.freeze && m.exitDur > 0) { m.exiting = true, m.exitStart = end; } // (leaves after its exit transition)
                    else { m.active = m.freeze; }
                    event(i, "end", end);
                }
            }
            if (m.exiting && now >= m.exitStart + m.exitDur) { m.exiting = false, m.active = false; }
            // the built-in fades
            float fade = 1;
            m.entering = m.begun && m.enterDur > 0 && now < m.beginAt + m.enterDur;
            if (m.entering && !m.enterCss) { fade = float((now - m.beginAt) / m.enterDur); }
            if (m.exiting && !m.exitCss) { fade = std::min(fade, float(1.0 - (now - m.exitStart) / m.exitDur)); }
            m.fade = std::clamp(fade, 0.0f, 1.0f);
        }
        // ---- the player
        std::string tag;
        if (!EmbedTag(m_nodes[i], &tag)) { continue; }
        Node& n = m_nodes[i];
        const Rect b = n.box;
        const Style& st = n.style;
        EmbedRequest req;
        req.tag = tag, req.src = n.src, req.attributes = &n.attributes;
        req.size = {std::max(0.0f, b.max.x - b.min.x - st.padding.Horizontal() - st.border.Horizontal()),
                    std::max(0.0f, b.max.y - b.min.y - st.padding.Vertical() - st.border.Vertical())};
        req.dt = dt, req.active = m.active, req.playing = m.playing && m.active && !m_mediaPaused, req.loop = m.loop, req.muted = m.muted;
        req.volume = m.volume, req.rate = m.rate, req.seekTo = m.seekTo;
        if (!m.embed && !m.embedTried) {
            m.embedTried = true;
            IEmbedFactory* factory = m_embeds ? m_embeds->Find(tag) : nullptr;
            if (factory) { m.embed = factory->Create(req); }
            if (!m.embed) {
                m.error = factory ? "cannot play '" + n.src + "'" : "no player for <" + tag + "> (is its module added?)";
                event(i, "error", now, m.error);
            }
        }
        if (!m.embed) { continue; }
        EmbedFrame frame;
        frame.time = m.time, frame.duration = m.duration;
        m.embed->Update(req, frame);
        m.seekTo = -1;
        m.time = frame.time, m.duration = frame.duration, m.ready = frame.ready;
        n.image = frame.texture;
        if (frame.natural.x > 0 && frame.natural.y > 0) { n.imageSize = frame.natural; }
        if (!frame.error.empty() && frame.error != m.error) { m.error = frame.error, event(i, "error", now, m.error); }
        if (frame.ended && !m.ended && !m.loop) {
            m.ended = true, m.playing = false, m.endedAt = now;
            event(i, "ended", now);
        }
        if (!frame.ended) { m.ended = m.ended && !m.playing; }
    }
}

void Document::RestartTimeline() {
    m_timeline = 0;
    for (Node& n : m_nodes) {
        if (!n.media) { continue; }
        MediaState& m = *n.media;
        if (m.timed) { m.begun = false, m.active = false, m.beginAt = m.endAt = -1, m.playing = false, m.exiting = false, m.fade = 1; }
        m.clickedAt = m.endedAt = -1, m.ended = false, m.seekTo = 0;
    }
}

bool Document::Play(NodeId id) {
    if (id >= m_nodes.size() || !m_nodes[id].media) { return false; }
    MediaState& m = *m_nodes[id].media;
    if (m.timed && !m.begun) { return Begin(id); }
    if (m.ended) { m.seekTo = 0, m.ended = false; } // (play after the end: from the start, like a browser)
    m.playing = true;
    return true;
}

bool Document::Pause(NodeId id) {
    if (id >= m_nodes.size() || !m_nodes[id].media) { return false; }
    m_nodes[id].media->playing = false;
    return true;
}

bool Document::Seek(NodeId id, double seconds) {
    if (id >= m_nodes.size() || !m_nodes[id].media) { return false; }
    MediaState& m = *m_nodes[id].media;
    m.seekTo = std::max(0.0, seconds), m.ended = false;
    return true;
}

bool Document::SetMediaVolume(NodeId id, float volume) {
    if (id >= m_nodes.size() || !m_nodes[id].media) { return false; }
    m_nodes[id].media->volume = std::clamp(volume, 0.0f, 1.0f);
    return true;
}

bool Document::Begin(NodeId id) {
    if (m_mediaScanned != m_nodes.size()) { ScanMedia(); }
    if (id >= m_nodes.size()) { return false; }
    if (!m_nodes[id].media) { // (any element: becomes timed, shown from now)
        m_nodes[id].media = std::make_shared<MediaState>();
        m_nodes[id].media->timed = true;
    }
    MediaState& m = *m_nodes[id].media;
    m.timed = true, m.begun = true, m.beginAt = m_timeline, m.endAt = -1, m.active = true, m.exiting = false;
    m.playing = true, m.ended = false, m.seekTo = 0;
    m_timelineEvents.push_back({id, m_nodes[id].id, "begin", m_timeline, {}});
    return true;
}

bool Document::End(NodeId id) {
    if (m_mediaScanned != m_nodes.size()) { ScanMedia(); }
    if (id >= m_nodes.size()) { return false; }
    if (!m_nodes[id].media) { m_nodes[id].media = std::make_shared<MediaState>(); } // (any element: hidden from now)
    MediaState& m = *m_nodes[id].media;
    if (!m.timed) { m.timed = true, m.begun = true, m.beginAt = m_timeline; }
    if (m.endAt >= 0) { return true; }
    m.endAt = m_timeline, m.playing = false;
    if (!m.freeze && m.exitDur > 0) { m.exiting = true, m.exitStart = m_timeline; } else { m.active = m.freeze; }
    m_timelineEvents.push_back({id, m_nodes[id].id, "end", m_timeline, {}});
    return true;
}

bool Document::Command(std::string_view line) {
    std::vector<std::string_view> w;
    for (std::size_t at = 0; at < line.size();) {
        while (at < line.size() && line[at] == ' ') { ++at; }
        const std::size_t sp = line.find(' ', at);
        if (at < line.size()) { w.push_back(line.substr(at, sp == std::string_view::npos ? std::string_view::npos : sp - at)); }
        at = sp == std::string_view::npos ? line.size() : sp;
    }
    if (w.empty()) { return false; }
    if (w[0] == "restart" && w.size() == 1) { RestartTimeline(); return true; }
    if (w.size() < 2) { return false; }
    if (m_mediaScanned != m_nodes.size()) { ScanMedia(); }
    const NodeId id = FindById(w[1]);
    if (id == kNoNode) { return false; }
    double v = 0;
    if (w[0] == "play") { return Play(id); }
    if (w[0] == "pause" || w[0] == "stop") { const bool ok = Pause(id); if (ok && w[0] == "stop") { Seek(id, 0); } return ok; }
    if (w[0] == "seek" && w.size() == 3 && ParseClock(w[2], v)) { return Seek(id, v); }
    if (w[0] == "volume" && w.size() == 3 && ParseClock(w[2], v)) { return SetMediaVolume(id, float(v)); }
    if ((w[0] == "mute" || w[0] == "unmute") && m_nodes[id].media) { m_nodes[id].media->muted = w[0] == "mute"; return true; }
    if (w[0] == "loop" && m_nodes[id].media) { m_nodes[id].media->loop = w.size() < 3 || w[2] == "on" || w[2] == "true"; return true; }
    if (w[0] == "begin" || w[0] == "show") { return Begin(id); }
    if (w[0] == "end" || w[0] == "hide") { return End(id); }
    return false;
}

void Document::MediaPointer(NodeId id, Vec2 p, bool down, bool pressed, bool released, float wheel) {
    for (NodeId k = id; k != kNoNode; k = m_nodes[k].parent) { // the element under the pointer, or one of its ancestors
        Node& n = m_nodes[k];
        if (!n.media) { continue; }
        MediaState& m = *n.media;
        if (released && m.controls) { if (m.playing) { Pause(k); } else { Play(k); } } // (controls: click toggles)
        if (m.embed) {
            EmbedPointer e;
            e.position = {p.x - n.box.min.x - n.style.border.left - n.style.padding.left, p.y - n.box.min.y - n.style.border.top - n.style.padding.top};
            e.down = down, e.pressed = pressed, e.released = released, e.wheel = wheel;
            m.embed->Pointer(e);
        }
        if (pressed) { m.clickedAt = m_timeline; } // (begin="x.click")
        if (m.embed || m.controls) { return; }
    }
}

} // namespace macro::ui
