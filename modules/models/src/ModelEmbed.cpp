// <model> and <splat> for UI documents: a glTF model or a Gaussian splat cloud rendered into a view target the size
// of the element, framed from its bounds, with an orbit camera (drag to orbit, wheel to zoom - like <model-viewer>).
//
//   <model src="game://models/ship.glb" animation="fly" loop camera-orbit="30deg 10deg" auto-rotate></model>
//   <splat src="game://scenes/garden.spz" camera-orbit="0deg 5deg" zoom="0.8"></splat>
//
// Timeline: the model's animation advances while the element plays; its length is the media duration (so
// dur="media" and "ship.end" work), ended when it finishes without loop.
#include <cmath>
#include <cstdlib>
#include "macro/models/ModelsModule.hpp"
#include "macro/core/Assets.hpp"
#include "macro/core/FileSystem.hpp"
#include "macro/core/Services.hpp"
#include "macro/core/render/Render3D.hpp"
#include "macro/core/render/Splats.hpp"

namespace macro {
namespace {

float Angle(std::string_view t, float fallback) { // "30deg", "0.5rad", "30"
    if (t.empty()) { return fallback; }
    const std::string s(t);
    char* end = nullptr;
    const float v = std::strtof(s.c_str(), &end);
    if (end == s.c_str()) { return fallback; }
    return std::string_view(end).starts_with("rad") ? v : v * 0.017453292f;
}

class ViewEmbed final : public IEmbed {
public:
    ViewEmbed(IRenderer3D& r, AssetManager* assets, Model3DHandle model, SplatsId splats, Aabb splatBounds, const EmbedRequest& req)
        : m_r(r), m_assets(assets), m_model(model), m_splats(splats), m_splatBounds(splatBounds) {
        const std::string_view orbit = req.Attribute("camera-orbit");
        const std::size_t sp = orbit.find(' ');
        m_yaw = Angle(orbit.substr(0, sp), 0.5f);
        m_pitch = Angle(sp == std::string_view::npos ? std::string_view{} : orbit.substr(sp + 1), 0.2f);
        const std::string zoom(req.Attribute("zoom"));
        if (!zoom.empty()) { m_zoom = std::clamp(std::strtof(zoom.c_str(), nullptr), 0.1f, 10.0f); }
        for (const auto& [k, v] : *req.attributes) { if (k == "auto-rotate") { m_autoRotate = true; } }
        m_animation = std::string(req.Attribute("animation"));
    }
    ~ViewEmbed() override {
        if (m_target.IsValid()) { m_r.DestroyViewTarget(m_target); }
        if (m_splats.IsValid()) { m_r.DestroySplats(m_splats); }
    }

    void Update(const EmbedRequest& req, EmbedFrame& out) override {
        const Model3D* model = m_model.IsValid() && m_assets ? m_assets->Get(m_model) : nullptr;
        const int w = std::clamp(int(std::lround(req.size.x)), 1, 4096), h = std::clamp(int(std::lround(req.size.y)), 1, 4096);
        if (!m_target.IsValid() || w != m_w || h != m_h) {
            if (m_target.IsValid()) { m_r.DestroyViewTarget(m_target); }
            m_target = m_r.CreateViewTarget(w, h), m_w = w, m_h = h;
        }
        // animation
        int anim = -1;
        float length = 0;
        if (model && !model->data.animations.empty()) {
            anim = 0;
            if (!m_animation.empty()) {
                anim = -1;
                for (std::size_t k = 0; k < model->data.animations.size(); ++k) { if (model->data.animations[k].name == m_animation) { anim = int(k); } }
                if (anim < 0 && std::isdigit(static_cast<unsigned char>(m_animation[0]))) { anim = std::atoi(m_animation.c_str()); }
                if (anim >= int(model->data.animations.size())) { anim = -1; }
            }
            if (anim >= 0) { length = model->data.animations[std::size_t(anim)].duration; }
        }
        if (req.seekTo >= 0) { m_time = req.seekTo, m_ended = false; }
        if (req.playing && req.active && !m_ended) { m_time += double(req.dt) * req.rate; }
        if (length > 0 && !req.loop && m_time >= length) { m_time = length, m_ended = true; }
        if (m_autoRotate && req.active && m_dragging == false) { m_yaw += req.dt * 0.35f; }
        if (!req.active || m_target.IsValid() == false) { Report(out, length); return; }
        // framing: the bounds' sphere fills the view at zoom 1
        Aabb b = model ? model->bounds : m_splatBounds;
        if (b.Empty()) { b.Add(Vec3{-1, -1, -1}), b.Add(Vec3{1, 1, 1}); }
        const Vec3 c = b.Center();
        const float radius = std::max(1e-3f, b.Extent().Length());
        Camera3D cam;
        cam.fovY = 0.7f;
        const float dist = radius / std::sin(cam.fovY * 0.5f) / m_zoom;
        cam.rotation = Quat::Euler(m_yaw, -m_pitch);
        cam.position = c + cam.rotation.Rotate(Vec3{0, 0, dist});
        cam.zNear = std::max(1e-3f, dist - radius * 2), cam.zFar = dist + radius * 4;
        m_r.BeginView(m_target, cam, Color{0, 0, 0, 0});
        m_r.SetAmbient(Color{0.55f, 0.58f, 0.65f, 1}, Color{0.25f, 0.22f, 0.2f, 1});
        m_r.AddLight(Light3D::Sun(Vec3{-0.4f, -1.0f, -0.6f}.Normalized(), Color::White(), 2.5f, false));
        if (model) {
            if (anim >= 0) { const_cast<Model3D*>(model)->Animate(anim, float(m_time), req.loop); }
            model->Draw(m_r, Mat4::Identity());
        }
        if (m_splats.IsValid()) { m_r.DrawSplats(m_splats, Mat4::Identity()); }
        m_r.EndView();
        Report(out, length);
        out.ready = model != nullptr || m_splats.IsValid();
    }

    void Pointer(const EmbedPointer& p) override { // drag: orbit; wheel: zoom
        if (p.pressed) { m_dragging = true, m_last = p.position; }
        if (m_dragging && p.down) {
            m_yaw -= (p.position.x - m_last.x) * 0.01f;
            m_pitch = std::clamp(m_pitch + (p.position.y - m_last.y) * 0.01f, -1.5f, 1.5f);
            m_last = p.position;
        }
        if (p.released) { m_dragging = false; }
        if (p.wheel != 0) { m_zoom = std::clamp(m_zoom * std::pow(1.1f, p.wheel), 0.1f, 10.0f); }
    }

private:
    void Report(EmbedFrame& out, float length) const {
        out.texture = m_target, out.time = m_time, out.duration = length > 0 ? length : -1, out.ended = m_ended;
    }
    IRenderer3D& m_r;
    AssetManager* m_assets;
    Model3DHandle m_model;
    SplatsId m_splats{};
    Aabb m_splatBounds;
    TextureId m_target{};
    int m_w = 0, m_h = 0;
    float m_yaw = 0.5f, m_pitch = 0.2f, m_zoom = 1.0f;
    bool m_autoRotate = false, m_dragging = false, m_ended = false;
    Vec2 m_last{};
    double m_time = 0;
    std::string m_animation;
};

} // namespace

std::unique_ptr<IEmbed> ViewEmbedFactory::Create(const EmbedRequest& req) {
    IRenderer3D* r = m_services ? m_services->Get<IRenderer3D>() : nullptr;
    if (!r || req.src.empty()) { return nullptr; }
    if (req.tag == "splat") {
        const IMediaCodecs* codecs = m_services->Get<IMediaCodecs>();
        auto bytes = m_files ? m_files->ReadBytes(Uri(req.src)) : std::nullopt;
        if (!bytes) { return nullptr; }
        const std::size_t dot = req.src.rfind('.');
        const std::string_view ext = dot == std::string_view::npos ? std::string_view{} : req.src.substr(dot + 1);
        auto cloud = codecs ? LoadGaussianCloud(*bytes, ext, *codecs) : LoadGaussianCloud(*bytes, ext);
        if (!cloud) { return nullptr; }
        const SplatsId id = r->CreateSplats(*cloud);
        if (!id.IsValid()) { return nullptr; } // (this render device cannot draw splats)
        return std::make_unique<ViewEmbed>(*r, m_assets, Model3DHandle{}, id, cloud->coreBounds.Empty() ? cloud->bounds : cloud->coreBounds, req);
    }
    if (!m_assets) { return nullptr; }
    return std::make_unique<ViewEmbed>(*r, m_assets, m_assets->Load<Model3D>(req.src), SplatsId{}, Aabb{}, req);
}

} // namespace macro
