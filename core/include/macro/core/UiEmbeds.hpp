#pragma once
// Embedded content in UI documents: <video>, <audio>, <model>, <splat>, <canvas view="..."> and any other tag a
// module chooses to serve. The UI module owns the elements (layout, timing, styling, input); the module that can
// play / render the content registers a factory here, so the UI never depends on audio, media or 3D code.
//
//   // in a module's Initialize (the media module does this for "video"):
//   ctx.embeds->Register("video", &m_videoFactory, ctx.owner);
//
//   // a game drawing its own view into <canvas view="minimap">:
//   ctx.embeds->Register("view:minimap", &minimapFactory, ctx.owner);
//
// Each frame the UI calls IEmbed::Update on every live element with what the document wants (playing, time,
// volume, the element's size) and draws the texture it returns like an <img> (object-fit, clip-path, transforms).
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "macro/core/Math.hpp"
#include "macro/core/Events.hpp" // OwnerId
#include "macro/core/render/RenderIds.hpp"

namespace macro {

/// What the document asks of an embedded element this frame.
struct EmbedRequest {
    std::string_view tag, src;                                       ///< "video", "game://movies/intro.mp4"
    const std::vector<std::pair<std::string, std::string>>* attributes = nullptr; ///< all of the element's attributes
    Vec2 size{};              ///< the element's content box in px (render targets should match it)
    float dt = 0;             ///< seconds since the last Update
    bool active = true;       ///< false: the element left the timeline (hidden) - release voices, keep the decoder
    bool playing = false;     ///< media: should advance
    bool loop = false, muted = false;
    float volume = 1, rate = 1;
    double seekTo = -1;       ///< >= 0: jump there (seconds) this frame
    std::string_view Attribute(std::string_view name) const {
        if (attributes) { for (const auto& [k, v] : *attributes) { if (k == name) { return v; } } }
        return {};
    }
};

/// What the embedded element reports back.
struct EmbedFrame {
    TextureId texture{};      ///< drawn in the element's box (invalid: nothing yet)
    Vec2 natural{};           ///< intrinsic size in px (video frame size); 0 = none (fills the box)
    double time = 0;          ///< media: current position (seconds)
    double duration = -1;     ///< media: length; -1 unknown / not media
    bool ended = false;       ///< media: reached the end (not looping)
    bool ready = false;       ///< loaded enough to show / play
    bool clock = false;       ///< media: `time` follows a real output clock (an audio device): others may sync to it
    std::string error;        ///< why it cannot play (shown in the log once)
};

/// Pointer input inside an embedded element, in its own px (0,0 = top-left of the content box).
struct EmbedPointer {
    Vec2 position{};
    bool down = false, pressed = false, released = false;
    float wheel = 0;
};

/// One live element.
class IEmbed {
public:
    virtual ~IEmbed() = default;
    virtual void Update(const EmbedRequest& request, EmbedFrame& frame) = 0;
    /// Pointer over the element (orbiting a model, clicking in a game view). Default: ignored.
    virtual void Pointer(const EmbedPointer& pointer) { (void)pointer; }
};

/// Makes elements of one tag.
class IEmbedFactory {
public:
    virtual ~IEmbedFactory() = default;
    /// A new element for `request.src` (null: this factory cannot play it - the UI shows nothing and logs why).
    virtual std::unique_ptr<IEmbed> Create(const EmbedRequest& request) = 0;
};

/// Tag -> factory. Owned by the engine (EngineContext::embeds); modules register in Initialize and are removed with
/// their owner.
class EmbedRegistry {
public:
    void Register(std::string tag, IEmbedFactory* factory, OwnerId owner = kEngineOwner) {
        Unregister(tag);
        m_entries.push_back({std::move(tag), factory, owner});
    }
    void Unregister(std::string_view tag) { std::erase_if(m_entries, [&](const Entry& e) { return e.tag == tag; }); }
    void RemoveOwner(OwnerId owner) { std::erase_if(m_entries, [&](const Entry& e) { return e.owner == owner; }); }
    IEmbedFactory* Find(std::string_view tag) const {
        for (const Entry& e : m_entries) { if (e.tag == tag) { return e.factory; } }
        return nullptr;
    }

private:
    struct Entry { std::string tag; IEmbedFactory* factory; OwnerId owner; };
    std::vector<Entry> m_entries;
};

} // namespace macro
