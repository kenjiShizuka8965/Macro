#include "macro/render/RenderModule.hpp"
#include "gfx/GfxSwitchSettings.hpp"
#include "macro/core/Events.hpp"
#include "macro/gfx/Switches.hpp"
#include "macro/core/media/SpriteSheet.hpp"
#include "macro/core/Tilemap.hpp"
#include "macro/core/Utf8Path.hpp" // OpenFileUtf8 (--screenshot-at)
#include "macro/core/Profiler.hpp"
#include "macro/core/Settings.hpp"
#include "macro/core/ThreadBudget.hpp"
#include "macro/gfx/Frame.hpp" // EncodePng (screenshots)
#include "macro/core/media/IMediaCodecs.hpp"
#include "macro/render/Renderer3D.hpp"
#include "macro/core/DebugDraw.hpp"
#include "macro/core/Subtitles.hpp"
#include <algorithm>
#include <chrono>
#include <thread>
#include <climits>
#include <cmath>
#include <ctime>
#include "macro/core/Format.hpp"
#include "macro/core/PlatformEvents.hpp"
#include <cstdint>
#include <memory>
#include "macro/core/Components.hpp"
#include "macro/core/render/RenderComponents.hpp"
#include "macro/core/render/Font.hpp"
#include "macro/render/FontBaker.hpp"
#include "macro/core/Log.hpp"
#include <array>
#include <vector>

namespace macro {

namespace {
/// Input poll -> the present call returned (the display adds its scan-out / compositor time on top: ~0.5-1 frame).
double LatencyMs(double inputSeconds, std::chrono::steady_clock::time_point presented) {
    if (inputSeconds <= 0) { return 0.0; }
    return (std::chrono::duration<double>(presented.time_since_epoch()).count() - inputSeconds) * 1000.0;
}
} // namespace

namespace {

/// Bakes TrueType / OpenType fonts into an MTSDF glyph atlas (core/text: Latin-1 now, other characters when first drawn).
class FontLoader final : public IAssetLoader {
public:
    explicit FontLoader(IRenderDevice& device) : m_device(device) {}
    TypeId AssetType() const override { return TypeIdOf<Font>(); }
    std::string_view DebugName() const override { return "FontLoader"; }
    std::vector<std::string> Extensions() const override { return {"ttf", "otf"}; }

    std::shared_ptr<void> Load(const ByteBuffer& bytes, const Uri&) override {
        auto font = std::make_unique<Font>();
        std::vector<std::uint32_t> rgba;
        if (!BakeFont(bytes, *font, rgba)) { return nullptr; }
        TextureDesc desc{font->atlasWidth, font->atlasHeight};
        desc.filter = TextureFilter::Linear;
        desc.srgb = false; // distances, not colours (an sRGB texture would bend them)
        font->texture = m_device.CreateTexture(desc, rgba.data());
        AttachFontTexture(*font, &m_device); // other characters: baked when first drawn, the texture updated then
        IRenderDevice* device = &m_device;
        return std::shared_ptr<Font>(font.release(), [device](Font* f) {
            device->DestroyTexture(f->texture);
            delete f;
        });
    }

    /// No texture: IRenderer2D draws a fallback font's text with the built-in debug font.
    std::shared_ptr<void> CreateFallback(const Uri&) override {
        auto font = std::make_shared<Font>();
        font->isFallback = true;
        return font;
    }

private:
    IRenderDevice& m_device;
};

/// Decodes PNG/JPG/BMP/TGA into device textures; generates the Source-style checkerboard on failure.
class TextureLoader final : public IAssetLoader {
public:
    TextureLoader(IRenderDevice& device, ServiceRegistry& services, Logger* log) : m_device(device), m_services(services), m_log(log) {}
    TypeId AssetType() const override { return TypeIdOf<Texture>(); }
    std::string_view DebugName() const override { return "TextureLoader"; }
    std::vector<std::string> Extensions() const override { return {"png", "jpg", "jpeg", "bmp", "tga", "gif", "psd", "hdr"}; }

    std::shared_ptr<void> Load(const ByteBuffer& bytes, const Uri& uri) override {
        // Decoding is the media service's job (looked up now, so module order doesn't matter).
        const IMediaCodecs* codecs = m_services.Get<IMediaCodecs>();
        if (!codecs) {
            if (m_log) { m_log->Error("Render", "{}: no IMediaCodecs service to decode it (add the media module)", uri.ToString()); }
            return nullptr;
        }
        std::string error;
        const auto image = codecs->DecodeImage(bytes, &error);
        if (!image) {
            if (m_log) { m_log->Warn("Render", "{}: {}", uri.ToString(), error); }
            return nullptr; // the checkerboard fallback is used
        }
        return MakeTexture(image->width, image->height, image->rgba.data(), false);
    }

    // Background loading: the image is decoded on the loader thread, only the GPU upload waits for the main thread.
    std::shared_ptr<void> Decode(const ByteBuffer& bytes, const Uri& uri) override {
        const IMediaCodecs* codecs = m_services.Get<IMediaCodecs>();
        if (!codecs) { return nullptr; } // (Load reports it)
        std::string error;
        auto image = codecs->DecodeImage(bytes, &error);
        if (!image) {
            if (m_log) { m_log->Warn("Render", "{}: {}", uri.ToString(), error); }
            return nullptr;
        }
        return std::make_shared<ImageRgba8>(std::move(*image));
    }
    std::shared_ptr<void> Finish(std::shared_ptr<void> decoded, const Uri&) override {
        const auto* image = static_cast<const ImageRgba8*>(decoded.get());
        return MakeTexture(image->width, image->height, image->rgba.data(), false);
    }

    std::shared_ptr<void> CreateFallback(const Uri&) override {
        constexpr int kSize = 64, kCell = 8;
        std::vector<std::uint32_t> pixels(kSize * kSize);
        for (int y = 0; y < kSize; ++y) {
            for (int x = 0; x < kSize; ++x) {
                const bool odd = ((x / kCell) + (y / kCell)) % 2 != 0;
                pixels[static_cast<std::size_t>(y * kSize + x)] = odd ? 0xFF000000u : 0xFFFF00FFu; // black / magenta (ABGR in memory)
            }
        }
        return MakeTexture(kSize, kSize, pixels.data(), true);
    }

private:
    ServiceRegistry& m_services;
    Logger* m_log;
    std::shared_ptr<Texture> MakeTexture(int w, int h, const void* pixels, bool fallback) {
        const TextureId id = m_device.CreateTexture(TextureDesc{w, h}, pixels);
        IRenderDevice* device = &m_device;
        return std::shared_ptr<Texture>(new Texture{id, w, h, fallback}, [device](Texture* t) {
            device->DestroyTexture(t->id);
            delete t;
        });
    }
    IRenderDevice& m_device;
};

Transform2D Interpolate(const WorldTransform& wt, float alpha) { return wt.Interpolated(alpha); }

} // namespace

void RenderModule::ApplyHdr() {
    if (!m_device || !m_settings) { return; }
    m_device->SetHdrOutput(m_settings->GetBool("display.hdr"), float(m_settings->Get("display.hdr_paper_white")), float(m_settings->Get("display.hdr_peak")));
}

bool RenderModule::Initialize(EngineContext& ctx) {
    m_settings = ctx.settings;
    if (ctx.settings) {
        ctx.settings->Define({.key = "render.frame_pacing", .label = "Low-latency frame pacing", .category = "Display",
                              .help = "With vsync: start each frame just in time for the display, so what you see is newer (less input lag)",
                              .kind = SettingKind::Toggle, .defaultValue = 1});
        ctx.settings->Define({.key = "render.bloom", .label = "Bloom", .category = "Graphics",
                              .help = "Bright light bleeds a soft glow (gfx renderer; costs ~0.3 ms at 1080p on a laptop GPU)",
                              .kind = SettingKind::Toggle, .defaultValue = 0});
        ctx.settings->Define({.key = "render.scale", .label = "Render scale", .category = "Graphics",
                              .help = "Draw 3D at a lower resolution and upscale (with TAA: temporal upscaling) - less GPU work and power",
                              .kind = SettingKind::Number, .defaultValue = 100, .min = 50, .max = 100, .step = 5, .unit = "%"});
        ctx.settings->Define({.key = "render.dynamic_resolution", .label = "Dynamic resolution", .category = "Graphics",
                              .help = "Lower the render scale while frames take longer than the target, raise it again when there is room",
                              .kind = SettingKind::Toggle, .defaultValue = 0});
        ctx.settings->Define({.key = "render.target_fps", .label = "Dynamic resolution target", .category = "Graphics",
                              .help = "Frame rate dynamic resolution aims for", .kind = SettingKind::Number, .defaultValue = 60, .min = 30, .max = 240, .step = 10, .unit = "fps"});
        ctx.settings->Define({.key = "access.color_vision", .label = "Colour vision", .category = "Accessibility",
                              .help = "Adjust colours for colour-blindness: detail you cannot see is moved into colours you can (3D views, gfx renderer)",
                              .kind = SettingKind::Choice, .defaultValue = 0, .choices = {"Off", "Protanopia (red-weak)", "Deuteranopia (green-weak)", "Tritanopia (blue-weak)", "Achromatopsia (no colour)"}});
        ctx.settings->Define({.key = "access.color_vision_strength", .label = "Colour vision strength", .category = "Accessibility",
                              .help = "How strong the adjustment is (lower for milder colour weakness)", .kind = SettingKind::Number, .defaultValue = 100, .min = 0, .max = 100, .step = 10, .unit = "%"});
        ctx.settings->Define({.key = "access.color_vision_simulate", .label = "Simulate instead of correct", .category = "Accessibility",
                              .help = "For designers: show how the game looks to someone with this colour vision", .kind = SettingKind::Toggle, .defaultValue = 0});
        ctx.settings->Define({.key = "display.hdr", .label = "HDR output", .category = "Display", .help = "Brighter highlights on an HDR display (SDR elsewhere)",
                              .kind = SettingKind::Toggle, .defaultValue = 0});
        ctx.settings->Define({.key = "display.hdr_paper_white", .label = "HDR paper white", .category = "Display", .help = "How bright white text and UI are on an HDR display",
                              .kind = SettingKind::Number, .defaultValue = 200, .min = 80, .max = 500, .step = 10, .unit = "nits"});
        ctx.settings->Define({.key = "display.hdr_peak", .label = "HDR peak brightness", .category = "Display", .help = "Your display's peak brightness (its HDR spec)",
                              .kind = SettingKind::Number, .defaultValue = 1000, .min = 400, .max = 10000, .step = 50, .unit = "nits"});
        DefineGfxSwitchSettings(*ctx.settings);
        ApplyGfxSwitchSettings(*ctx.settings);
        if (ctx.events) {
            m_settingsSubscription = ctx.events->Subscribe<SettingChangedEvent>([this, settings = ctx.settings](const SettingChangedEvent& e) {
                if (e.key.starts_with("dev.gfx.")) { ApplyGfxSwitchSettings(*settings); }
                if (e.key.starts_with("display.hdr") && m_device) { ApplyHdr(); }
            });
        }
    }
    if (const IMediaCodecs* codecs = ctx.services->Get<IMediaCodecs>()) { // colour emoji are PNGs: decode them with the media module
        SetFontImageDecoder([codecs](std::span<const std::uint8_t> png, int& w, int& h, std::vector<std::uint8_t>& rgba) {
            auto image = codecs->DecodeImage(std::as_bytes(png));
            if (!image) { return false; }
            w = image->width, h = image->height, rgba = std::move(image->rgba);
            return true;
        });
    }
    m_context = ctx.services->Get<IGraphicsContext>();
    const GraphicsApi api = m_context ? m_context->Api() : GraphicsApi::None;
    m_device = CreateRenderDevice(api);
    if (!m_device) {
        ctx.log->Error("Render", "No render device for this graphics API");
        return false;
    }
    struct NoContext final : IGraphicsContext {
        GraphicsApi Api() const override { return GraphicsApi::None; }
        void MakeCurrent() override {}
        void Present() override {}
        void SetVSync(bool) override {}
        Vec2 FramebufferSize() const override { return {1280, 720}; }
        ProcAddress GetProcAddress(const char*) const override { return nullptr; }
        void* NativeSurface() const override { return nullptr; }
    };
    static NoContext s_noContext;
    // The software rasteriser is the one heavy parallel user here: its own thread budget (calibrated during play).
    { // Backend::Default in gfx (bakes, tools inside the engine): the same API as the window's renderer
        gfx::Switches w = gfx::GetSwitches();
        w.defaultBackend = api == GraphicsApi::Vulkan ? "vulkan" : api == GraphicsApi::Metal ? "metal" : "";
        gfx::SetSwitches(w);
    }
    ApplyHdr();
    m_device->SetFiles(ctx.files);
    m_device->SetJobSystem(api == GraphicsApi::Software && ctx.threads ? &ctx.threads->Get("software-render").Jobs() : ctx.jobs);
    if (!m_device->Initialize(m_context ? *m_context : s_noContext)) {
        const std::string why = m_device->TakeError();
        ctx.log->Error("Render", "Render device failed to initialise{}{}", why.empty() ? "" : ": ", why);
        return false;
    }
    if (const std::string what = m_device->Description(); !what.empty()) { ctx.log->Info("Render", "Drawing with {}", what); }
    if (const std::string gpu = m_device->GpuSummary(); !gpu.empty()) { ctx.log->Info("Render", "GPU: {}", gpu); }
    m_renderer = std::make_unique<BatchRenderer2D>(*m_device);
    m_renderer->SetReferenceResolution(m_options.reference);
    ctx.assets->RegisterLoader(std::make_unique<TextureLoader>(*m_device, *ctx.services, ctx.log));
    ctx.assets->RegisterLoader(std::make_unique<FontLoader>(*m_device));
    ctx.services->Provide<IRenderer2D>(m_renderer.get(), ctx.owner);
    m_renderer3D = std::make_unique<Renderer3D>(*m_device);
    ctx.services->Provide<IRenderer3D>(m_renderer3D.get(), ctx.owner);
    ctx.services->Provide<IRenderHooks>(this, ctx.owner);

    EngineContext moduleCtx = ctx;
    ctx.scheduler->Add("Render.Animate", Phase::Update, [](World& world, const FrameTime& time) {
        world.Each<Sprite, SpriteAnimation>([&](Entity, Sprite& sprite, SpriteAnimation& anim) {
            if (anim.frameCount <= 1 || !(anim.frameDuration > 0.0f)) { return; } // 0 / NaN duration would loop forever
            anim.timer += time.deltaTime;
            while (anim.timer >= anim.frameDuration) {
                anim.timer -= anim.frameDuration;
                anim.currentFrame = static_cast<std::uint16_t>(anim.loop ? (anim.currentFrame + 1) % anim.frameCount
                                                                          : std::min<int>(anim.currentFrame + 1, anim.frameCount - 1));
            }
            const float w = 1.0f / anim.frameCount;
            sprite.uv = Rect{{w * anim.currentFrame, 0.0f}, {w * (anim.currentFrame + 1), 1.0f}};
        });
        world.Each<Sprite, SpriteClip>([&](Entity, Sprite& sprite, SpriteClip& play) {
            if (!play.clip || play.clip->frames.empty()) { return; }
            if (play.playing) { play.time += double(time.deltaTime) * double(play.speed); }
            play.frame = std::uint32_t(play.clip->FrameAt(play.time, play.loop));
            const sprites::ClipFrame& f = play.clip->frames[play.frame];
            sprite.uv = f.uv;
            if (play.baseSize.x > 0.0f && play.baseSize.y > 0.0f) {
                sprite.size = {play.baseSize.x * f.size.x, play.baseSize.y * f.size.y};
                // (offsets count from the top-left like the image; pivots from the bottom-left)
                const float bottom = 1.0f - f.offset.y - f.size.y;
                sprite.pivot = {f.size.x > 0 ? (play.basePivot.x - f.offset.x) / f.size.x : 0.5f, f.size.y > 0 ? (play.basePivot.y - bottom) / f.size.y : 0.5f};
            }
        });
    }, ctx.owner);
    ctx.scheduler->Add("Render.Begin", Phase::Render, [this](World&, const FrameTime& time) {
        if (m_settings && m_renderer3D) { // (cheap: the LUT is only rebaked when these change)
            m_renderer3D->SetColorVisionFilter(std::uint8_t(m_settings->Get("access.color_vision")), float(m_settings->Get("access.color_vision_strength")) / 100.0f,
                                               m_settings->GetBool("access.color_vision_simulate"));
            // Render scale: the setting is the ceiling; dynamic resolution moves below it by frame time (smoothed):
            // over the budget by 5%: 5% less, under it by 15%: 2.5% more (slow up, quick down: no pumping)
            const float ceiling = std::clamp(float(m_settings->Get("render.scale")) / 100.0f, 0.5f, 1.0f);
            if (m_settings->GetBool("render.dynamic_resolution")) {
                const float budget = 1.0f / std::max(float(m_settings->Get("render.target_fps")), 1.0f);
                m_frameSeconds += (std::min(time.unscaledDeltaTime, 0.25f) - m_frameSeconds) * 0.1f;
                if (++m_scaleCooldown >= 8) {
                    if (m_frameSeconds > budget * 1.05f) { m_dynamicScale -= 0.05f, m_scaleCooldown = 0; }
                    else if (m_frameSeconds < budget * 0.85f) { m_dynamicScale += 0.025f, m_scaleCooldown = 0; }
                }
                m_dynamicScale = std::clamp(m_dynamicScale, 0.5f, ceiling);
            } else {
                m_dynamicScale = ceiling;
            }
            m_renderer3D->SetRenderScale(m_dynamicScale);
        }
        m_renderer->BeginFrame(m_context ? m_context->FramebufferSize() : Vec2{1280, 720}, static_cast<float>(time.elapsed));
        m_frameInputSeconds = time.inputSeconds;
    }, ctx.owner, -100000);
    ctx.scheduler->Add("Render.Sprites", Phase::Render, [this, moduleCtx](World& world, const FrameTime& time) mutable {
        RecordWorld(moduleCtx, world, time);
    }, ctx.owner, 0);
    ctx.scheduler->Add("Render.Submit", Phase::Render, [this, moduleCtx](World&, const FrameTime&) mutable { Submit(moduleCtx); },
                       ctx.owner, 100000);

    // Frame-time tool: Ctrl+Shift+O shows the overlay, Ctrl+Shift+L saves the last ~17 s to logs://.
    m_overlay = m_autoSave = ctx.config && ctx.config->profileOverlay;
    m_debugDraw = ctx.debugDraw;
    ctx.events->Subscribe<KeyEvent>([this, log = ctx.log](const KeyEvent& e) {
        if (e.key == Key::F12 && e.down && !e.repeat) { // screenshots://
            m_screenshotRequested = true;
            if (log) { log->Info("Render", "Capture: request received (F12)"); } // (not "Screenshot": render_fixed.tas waits for that word)
        }
        if (e.key == Key::LeftControl || e.key == Key::RightControl) { m_ctrl = e.down; }
        if (e.key == Key::LeftShift || e.key == Key::RightShift) { m_shift = e.down; }
        if (!e.down || e.repeat || !m_ctrl || !m_shift) { return; }
        if (e.key == Key::O) {
            m_overlay = !m_overlay;
            log->Info("Profiler", "Frame-time overlay {}", m_overlay ? "on" : "off");
        }
        if (e.key == Key::L) { m_saveRequested = true; }
        if (e.key == Key::V && m_debugDraw) {
            m_debugDraw->enabled = !m_debugDraw->enabled;
            log->Info("Render", "Visualiser (physics shapes, debug lines) {}", m_debugDraw->enabled ? "on" : "off");
        }
    }, ctx.owner);

#if MACRO_HAS_STD_THREADS
    // Hand the graphics context to a render thread (only with a real context and when enabled).
    if (ctx.config && ctx.config->renderThread && m_context && api != GraphicsApi::None) {
        StartRenderThread();
        ctx.log->Info("Render", "Render thread started (GPU commands execute off the main thread)");
    }
#endif
    return true;
}

void RenderModule::SaveScreenshot(EngineContext& ctx) {
    // 1. Pixels read back -> encode the PNG on a helper thread (100+ ms at 1080p; the game keeps running).
    if (!m_shotEncoding) {
        std::unique_ptr<gfx::ImageData> shot;
        {
            LockGuard lock(m_shotMutex);
            shot = std::move(m_shot);
        }
        if (!shot) {
            if (m_shotWaitFrames > 0 && ++m_shotWaitFrames % 30 == 0) { // (diagnosis: a capture that never arrives)
                ctx.log->Warn("Render", "Capture: still waiting for the captured frame after {} frames", m_shotWaitFrames); // (not "Screenshot": render_fixed.tas waits for that word)
            }
            return;
        }
        m_shotWaitFrames = 0;
        m_shotEncoding = true;
        m_shotWidth = shot->desc.width, m_shotHeight = shot->desc.height;
        const IMediaCodecs* codecs = ctx.services ? ctx.services->Get<IMediaCodecs>() : nullptr;
        auto encode = [this, codecs](std::unique_ptr<gfx::ImageData> image) {
            const auto t0 = std::chrono::steady_clock::now();
            m_shotPng.clear();
            // Through the media service (the engine's one place for codecs) when there is one: 8-bit sRGB, top row first.
            if (codecs) {
                ImageRgba8 rgba;
                rgba.width = int(image->desc.width), rgba.height = int(image->desc.height);
                rgba.rgba.resize(std::size_t(rgba.width) * std::size_t(rgba.height) * 4);
                auto srgb = [](float v) { v = std::clamp(v, 0.0f, 1.0f); return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f; };
                for (int y = 0; y < rgba.height && image->rgba.size() >= rgba.rgba.size(); ++y) {
                    const float* p = image->rgba.data() + std::size_t(rgba.height - 1 - y) * std::size_t(rgba.width) * 4; // (gfx: row 0 at the bottom)
                    std::uint8_t* o = rgba.rgba.data() + std::size_t(y) * std::size_t(rgba.width) * 4;
                    for (int x = 0; x < rgba.width * 4; ++x) { o[x] = std::uint8_t(std::lround((x % 4 == 3 ? std::clamp(p[x], 0.0f, 1.0f) : srgb(p[x])) * 255.0f)); }
                }
                m_shotPng = codecs->EncodeImage(rgba, "png");
            }
            if (m_shotPng.empty()) { m_shotPng = gfx::EncodePng(*image); }
            m_shotEncodeMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            m_shotEncoded.store(true, std::memory_order_release);
        };
#if MACRO_HAS_STD_THREADS
        m_shotThread = std::thread(encode, std::move(shot));
#else
        encode(std::move(shot));
#endif
    }
    // 2. Encoded -> write it through the file system on the main thread.
    if (!m_shotEncoded.load(std::memory_order_acquire)) { return; }
#if MACRO_HAS_STD_THREADS
    if (m_shotThread.joinable()) { m_shotThread.join(); }
#endif
    m_shotEncoded.store(false), m_shotEncoding = false;
    if (ctx.config && !ctx.config->screenshotFile.empty()) { // --screenshot-at N FILE: the caller picks the path
        if (std::FILE* f = OpenFileUtf8(ctx.config->screenshotFile, "wb")) {
            std::fwrite(m_shotPng.data(), 1, m_shotPng.size(), f), std::fclose(f);
            ctx.log->Info("Render", "Screenshot {}x{} saved to {} (encoded in {:.0f} ms off the main thread)", m_shotWidth, m_shotHeight,
                          LinkPath(ctx.config->screenshotFile), m_shotEncodeMs);
        } else {
            ctx.log->Warn("Render", "--screenshot-at: could not write {}", ctx.config->screenshotFile);
        }
        m_shotPng.clear();
        return;
    }
    const std::time_t now = std::time(nullptr);
    char stamp[48] = "screenshot";
    if (const std::tm* t = std::localtime(&now)) { std::strftime(stamp, sizeof(stamp), "screenshot-%Y%m%d-%H%M%S", t); }
    std::string name = stamp;
    for (int i = 2; ctx.files->Exists(Uri("screenshots://" + name + ".png")); ++i) { name = std::string(stamp) + "-" + std::to_string(i); }
    const Uri uri("screenshots://" + name + ".png");
    if (ctx.files->Write(uri, m_shotPng.data(), m_shotPng.size())) {
        const std::string path = ctx.files->NativePath(uri);
        ctx.log->Info("Render", "Screenshot {}x{} saved to {} (encoded in {:.0f} ms off the main thread)", m_shotWidth, m_shotHeight,
                      path.empty() ? uri.ToString() : LinkPath(path), m_shotEncodeMs);
    } else {
        ctx.log->Warn("Render", "Could not write {}", uri.ToString());
    }
    m_shotPng.clear();
}

void RenderModule::Submit(EngineContext& ctx) {
    if (m_screenshotRequested && ++m_requestSubmits == 2) { ctx.log->Info("Render", "Capture: Submit runs with the request pending"); } // (diagnosis)
    if (ctx.profiler && m_saveRequested) { m_saveRequested = false, SaveRecording(ctx, "saved with Ctrl+Shift+L", true); }
    SaveScreenshot(ctx); // one requested earlier and now read back
    if (ctx.subtitles && !ctx.subtitles->Visible().empty()) {
        m_renderer->SetDrawSource("subtitles");
        DrawSubtitles(*ctx.subtitles);
        m_renderer->SetDrawSource({});
    }
    if (m_debugDraw && m_debugDraw->enabled && !m_debugDraw->Lines().empty()) {
        m_renderer->SetDrawSource("visualiser");
        const Camera2D& cam = m_renderer->GetCamera();
        const float width = cam.referenceExtent.y / std::max(cam.zoom, 1e-4f) / 450.0f; // ~2 px at 900 px tall
        for (const DebugDraw::Line& l : m_debugDraw->Lines()) { m_renderer->DrawLine(l.a, l.b, width, l.color, 29000, DrawSpace::World); }
        m_renderer->SetDrawSource({});
    }
    if (ctx.profiler && m_overlay) {
        m_renderer->SetDrawSource("profiler overlay"); // its own line in the counts (it is not the game's drawing)
        DrawProfilerOverlay(*ctx.profiler);
        m_renderer->SetDrawSource({});
    }
    {
        FrameProfiler::Scope scope(ctx.profiler, "render: sort + batch the frame's draws");
        m_renderer->EndFrame(m_recorded);
        m_recorded.inputSeconds = m_frameInputSeconds;
        m_renderer3D->TakeViews(m_recorded.views3D);
        m_recorded.afterExecute.swap(m_hooks), m_hooks.clear();
        m_recorded.beforeExecute.swap(m_beforeHooks), m_beforeHooks.clear();
        if (m_screenshotRequested) {
            m_screenshotRequested = false, m_requestSubmits = 0;
            if (m_device->CanCapture()) {
                m_shotWaitFrames = 1;
                ctx.log->Info("Render", "Capture: frame recorded with a capture request"); // (not "Screenshot": render_fixed.tas waits for that word)
                m_recorded.capture = [this](gfx::ImageData&& image) {
                    LockGuard lock(m_shotMutex);
                    m_shot = std::make_unique<gfx::ImageData>(std::move(image));
                };
            } else {
                ctx.log->Warn("Render", "This renderer cannot take screenshots");
            }
        }
    }
#if MACRO_HAS_STD_THREADS
    if (m_threaded) {
        // Wait until the render thread has finished the previous frame (one frame in flight), then
        // swap buffers: the recorded frame goes to the render thread, its storage comes back for reuse.
        const auto t0 = std::chrono::steady_clock::now();
        std::unique_lock lock(m_mutex);
        m_wake.wait(lock, [this] { return !m_frameReady; });
        if (ctx.profiler) {
            ctx.profiler->Add("wait for the render thread", FrameProfiler::Kind::Wait,
                              std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
            ctx.profiler->Add("render thread: execute", FrameProfiler::Kind::Thread, m_executeMs);
            ctx.profiler->Add("render thread: present (vsync waits here)", FrameProfiler::Kind::Thread, m_presentMs);
            if (m_latencyMs > 0) { ctx.profiler->Add("latency: input -> present (ms)", FrameProfiler::Kind::Value, m_latencyMs); }
        }
        std::swap(m_recorded, m_executing);
        m_frameReady = true;
        lock.unlock();
        m_wake.notify_all();
        ReportTimings(ctx); // the render thread's device timings (its waits count as that thread's, not ours)
    } else
#endif
    {
        const auto t0 = std::chrono::steady_clock::now();
        for (auto& fn : m_recorded.beforeExecute) { fn(*m_device); }
        m_recorded.beforeExecute.clear();
        m_device->Execute(m_recorded);
        for (auto& fn : m_recorded.afterExecute) { fn(*m_device); }
        m_recorded.afterExecute.clear();
        const auto t1 = std::chrono::steady_clock::now();
        if (m_context) { m_context->Present(); }
        const auto t2 = std::chrono::steady_clock::now();
        const double waited = ReportTimings(ctx); // the device's own waits (Metal: next drawable) are not work
        if (ctx.profiler) {
            using ms = std::chrono::duration<double, std::milli>;
            ctx.profiler->Add("render: execute (without waits)", FrameProfiler::Kind::Cpu, std::max(0.0, ms(t1 - t0).count() - waited));
            ctx.profiler->Add("render: present (OpenGL vsync waits here)", FrameProfiler::Kind::Wait, ms(t2 - t1).count());
            if (const double latency = LatencyMs(m_recorded.inputSeconds, t2); latency > 0) {
                ctx.profiler->Add("latency: input -> present (ms)", FrameProfiler::Kind::Value, latency);
            }
        }
        { // the present call started when the device stopped working: its own vsync waits (gfx) count as presenting
            const double ret = std::chrono::duration<double>(t2.time_since_epoch()).count();
            const double call = std::chrono::duration<double>(t1.time_since_epoch()).count() - waited / 1000.0;
            Pace(ctx, call, ret);
        }
    }
    if (const std::string error = m_device->TakeError(); !error.empty()) { ctx.log->Error("Render", "{}", error); }
}

#if MACRO_HAS_STD_THREADS
void RenderModule::StartRenderThread() {
    m_context->ReleaseCurrent(); // the render thread makes it current
    m_stop = false;
    m_frameReady = false;
    m_threaded = true;
    m_renderThread = std::thread([this] {
        m_context->MakeCurrent();
        for (;;) {
            std::unique_lock lock(m_mutex);
            m_wake.wait(lock, [this] { return m_frameReady || m_stop; });
            if (!m_frameReady && m_stop) { break; }
            lock.unlock();
            const auto t0 = std::chrono::steady_clock::now();
            for (auto& fn : m_executing.beforeExecute) { fn(*m_device); }
            m_executing.beforeExecute.clear();
            m_device->Execute(m_executing); // the main thread does not touch m_executing meanwhile
            for (auto& fn : m_executing.afterExecute) { fn(*m_device); }
            m_executing.afterExecute.clear();
            const auto t1 = std::chrono::steady_clock::now();
            m_context->Present();
            const auto t2 = std::chrono::steady_clock::now();
            lock.lock();
            m_executeMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
            m_presentMs = std::chrono::duration<double, std::milli>(t2 - t1).count();
            m_latencyMs = LatencyMs(m_executing.inputSeconds, t2);
            m_frameReady = false;
            lock.unlock();
            m_wake.notify_all();
        }
        // GPU objects must be released on the thread that owns the context.
        m_device->Shutdown();
        m_context->ReleaseCurrent();
    });
}

void RenderModule::StopRenderThread() {
    {
        std::lock_guard lock(m_mutex);
        m_stop = true;
    }
    m_wake.notify_all();
    if (m_renderThread.joinable()) { m_renderThread.join(); }
    m_threaded = false;
    if (m_context) { m_context->MakeCurrent(); } // back to the main thread (e.g. for window teardown)
}
#else
void RenderModule::StartRenderThread() {}
void RenderModule::StopRenderThread() {}
#endif

#if defined(NDEBUG)
constexpr const char* kBuildKind = "release build";
#else
constexpr const char* kBuildKind = "DEBUG build (zig build -Doptimize=fast for real numbers)";
#endif

/// The device's own timings (gfx: GPU per step, backend CPU) into the profiler; hitch recordings with --profile.
/// Low-latency pacing (FramePacer.hpp): after a present that waited for vsync, sleep so the next frame polls input
/// as late as still meets the next vsync. Sleeps coarsely to 2 ms before the target, then yields to it (Windows'
/// default timer can overshoot a plain sleep by ~15 ms).
void RenderModule::Pace(EngineContext& ctx, double presentCall, double presentReturn) {
#if !MACRO_HAS_STD_THREADS
    (void)ctx, (void)presentCall, (void)presentReturn; // the browser paces frames (requestAnimationFrame)
#else
    if (!m_settings || !m_settings->GetBool("render.frame_pacing")) { return; }
    m_pacer.Record(m_recorded.inputSeconds, presentCall, presentReturn);
    const double sleep = m_pacer.SleepSeconds();
    if (sleep <= 0.0) { return; }
    using clock = std::chrono::steady_clock;
    const auto until = clock::now() + std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(sleep));
    if (sleep > 0.003) { std::this_thread::sleep_for(std::chrono::duration<double>(sleep - 0.002)); }
    while (clock::now() < until) { std::this_thread::yield(); }
    if (ctx.profiler) { ctx.profiler->Add("frame pacing: wait before input (ms)", FrameProfiler::Kind::Wait, sleep * 1000.0); }
#endif
}

double RenderModule::ReportTimings(EngineContext& ctx) {
    if (!ctx.profiler) { m_device->TakeTimings(); return 0.0; }
    double waited = 0.0;
    for (auto& [name, ms] : m_device->TakeTimings()) {
        // "[cpu] x": backend work, "[wait] x": the backend waiting (vsync), anything else: GPU time. On the render
        // thread both are that thread's time (Kind::Thread), not the main thread's.
        const bool cpu = name.rfind("[cpu]", 0) == 0, wait = name.rfind("[wait]", 0) == 0;
        FrameProfiler::Kind kind = FrameProfiler::Kind::Gpu;
        std::string label;
        if (cpu || wait) {
            label = "gfx:" + name.substr(cpu ? 5 : 6);
            kind = m_threaded ? FrameProfiler::Kind::Thread : wait ? FrameProfiler::Kind::Wait : FrameProfiler::Kind::Cpu;
            if (wait) { waited += ms; }
        } else {
            label = name.rfind("[gpu] ", 0) == 0 ? "gpu: " + name.substr(6) : "gpu: " + name;
        }
        ctx.profiler->Add(label, kind, ms);
    }
    // What the frame contained (pipeline introspection): counts as values, next to the timings.
    const RenderStats stats = m_device->LastStats();
    ctx.profiler->Add("render: draw calls", FrameProfiler::Kind::Value, stats.drawCalls);
    ctx.profiler->Add("render: instances (sprites, shapes, text quads)", FrameProfiler::Kind::Value, stats.instances);
    ctx.profiler->Add("render: mesh vertices", FrameProfiler::Kind::Value, stats.vertices);
    ctx.profiler->Add("memory: textures (MB)", FrameProfiler::Kind::Value, double(m_renderer->TextureBytes()) / (1024.0 * 1024.0));
    ctx.profiler->Add("render: textures", FrameProfiler::Kind::Value, double(m_renderer->TextureCount()));
    for (const auto& [system, draws] : m_renderer->DrawsBySystem()) { ctx.profiler->Add("draws from " + system, FrameProfiler::Kind::Value, draws); }
    if (m_autoSave && ctx.time && ctx.time->elapsed > 5.0) { // a hitch: a frame over 100 ms (at most one file per 30 s)
        const auto last = ctx.profiler->Recent(1);
        if (!last.empty() && last.back().ms > 100.0f && ctx.time->elapsed - m_lastAutoSave > 30.0) {
            m_lastAutoSave = ctx.time->elapsed;
            SaveRecording(ctx, Format("a {:.0f} ms hitch", last.back().ms).c_str());
        }
    }
    return waited;
}

void RenderModule::SaveRecording(EngineContext& ctx, const char* why, bool requested) {
    char stamp[32] = "profile";
    const std::time_t now = std::time(nullptr);
    if (const std::tm* t = std::localtime(&now)) { std::strftime(stamp, sizeof(stamp), "profile-%Y%m%d-%H%M%S", t); }
#if defined(__EMSCRIPTEN__) || defined(__wasm__)
    // In a browser logs:// is page storage nobody can open: a save the player asked for becomes a download.
    const char* folder = requested ? "exports://" : "logs://";
#else
    (void)requested;
    const char* folder = "logs://";
#endif
    const std::string uri = std::string(folder) + stamp + ".json";
    const std::string info = ctx.profiler->Info(); // display mode, threads
    const std::string title = Format("{} - {} - {} - {}{}{}", ctx.config ? ctx.config->appName : std::string("MacroEngine"), m_device->Description(),
                                     kBuildKind, why, info.empty() ? "" : " - ", info);
    if (ctx.files && ctx.files->WriteText(Uri(uri), ctx.profiler->ToJson(FrameProfiler::kFrames, title))) {
        const std::string path = ctx.files->NativePath(Uri(uri));
        ctx.log->Info("Profiler", "Frame recording ({}) saved to {} - open it with tools/profiler/viewer.html", why, path.empty() ? uri : LinkPath(path));
    } else {
        ctx.log->Warn("Profiler", "Could not save the frame recording to {}", uri);
    }
}

/// Top right, over the game: frame-time graph of the last 240 frames, percentiles, the most expensive work.
void RenderModule::DrawSubtitles(const Subtitles& subtitles) {
    // Bottom centre, newest lowest; each line wrapped to 80 % of the width on its own rounded backdrop.
    const float W = float(m_options.reference.width), H = float(m_options.reference.height);
    const float size = 34.0f * subtitles.scale, h = size / H, pad = size * 0.4f, maxWidth = W * 0.8f;
    constexpr std::int16_t kLayer = 28000;
    const auto width = [&](std::string_view s) { return m_renderer->MeasureText(s, h, DrawSpace::Canvas) * W; };
    float bottom = H * 0.07f;
    const auto lines = subtitles.Visible();
    for (std::size_t i = lines.size(); i-- > 0;) {
        const Subtitles::Line& line = lines[i];
        const std::string text = line.speaker.empty() ? line.text : line.speaker + ": " + line.text;
        // Greedy word wrap.
        std::vector<std::string> rows;
        std::string row;
        std::size_t start = 0;
        while (start <= text.size()) {
            std::size_t end = text.find(' ', start);
            if (end == std::string::npos) { end = text.size(); }
            const std::string word = text.substr(start, end - start);
            const std::string candidate = row.empty() ? word : row + " " + word;
            if (!row.empty() && width(candidate) > maxWidth) { rows.push_back(row), row = word; }
            else { row = candidate; }
            start = end + 1;
        }
        if (!row.empty()) { rows.push_back(row); }
        const float lineHeight = size * 1.25f, blockH = lineHeight * float(rows.size()) + pad;
        float blockW = 0;
        for (const std::string& r : rows) { blockW = std::max(blockW, width(r)); }
        // Fade in and out over 0.15 s.
        const double now = subtitles.Now();
        const float alpha = float(std::clamp(std::min(now - line.shown, line.expires - now) / 0.15, 0.0, 1.0));
        if (subtitles.background > 0) {
            m_renderer->DrawRoundedRect({0.5f, (bottom + blockH / 2) / H}, {(blockW + pad * 2) / W, blockH / H}, size * 0.3f / H,
                                        Color::Black().WithAlpha(subtitles.background * alpha), 0.0f, kLayer, DrawSpace::Canvas);
        }
        float top = bottom + blockH - pad / 2;
        for (const std::string& r : rows) {
            const Color c = line.color.WithAlpha(line.color.a * alpha);
            m_renderer->DrawText(r, {(W - width(r)) / 2 / W, (top - (lineHeight - size) / 2) / H}, h, c, kLayer + 1, DrawSpace::Canvas);
            top -= lineHeight;
        }
        bottom += blockH + size * 0.25f;
    }
}

void RenderModule::DrawProfilerOverlay(const FrameProfiler& profiler) {
    const ReferenceResolution ref = m_options.reference;
    const float W = float(ref.width), H = float(ref.height);
    auto P = [&](float x, float y) { return Vec2{x / W, y / H}; }; // reference pixels -> canvas units
    auto S = [&](float w, float h) { return Vec2{w / W, h / H}; };
    constexpr std::int16_t kLayer = 30000;
    const float left = 1160.0f, right = 1900.0f, top = 1060.0f, line = 19.0f, text = 15.0f;
    const FrameProfiler::Summary s = profiler.Summarize(240);
    const std::vector<FrameProfiler::Frame> frames = profiler.Recent(240);
    const std::size_t rows = std::min<std::size_t>(s.rows.size(), 16);
    const float graphH = 150.0f, panelH = 64.0f + graphH + line * float(rows + 2);
    m_renderer->DrawRect(P((left + right) / 2, top - panelH / 2), S(right - left + 20, panelH), 0, Color::Black().WithAlpha(0.72f), kLayer, DrawSpace::Canvas);
    auto Text = [&](const std::string& str, float x, float y, Color c) { m_renderer->DrawText(str, P(x, y), text / H, c, kLayer + 2, DrawSpace::Canvas); };
    const auto fps = [](double ms) { return ms > 0 ? 1000.0 / ms : 0.0; };
    Text(Format("FRAME {:.2f} MS  {:.0f} FPS   1% LOW {:.0f}   0.1% LOW {:.0f}   MAX {:.1f} MS", s.averageMs, s.fps, fps(s.p99Ms), fps(s.p999Ms), s.maxMs),
         left, top - 6, Color::White());
    Text(Format("MAIN THREAD WORK {:.2f} MS (BLUE)   {} FRAMES{}", s.cpuAverageMs, s.frames,
                s.overruns.empty() ? std::string() : Format("   {} OVER BUDGET", s.overruns.size())),
         left, top - 6 - line, s.overruns.empty() ? Color::White().WithAlpha(0.7f) : Color::FromHex(0xE5383BFF));
    // Graph: one bar per frame, scaled to 33.3 ms (lines at 16.7 and 33.3); blue = the main thread's own work.
    const float gTop = top - 52.0f, gBottom = gTop - graphH, gw = (right - left) / 240.0f;
    for (float ms : {16.667f, 33.333f}) {
        const float y = gBottom + graphH * ms / 33.333f;
        m_renderer->DrawRect(P((left + right) / 2, y), S(right - left, 1.5f), 0, Color::White().WithAlpha(0.25f), kLayer + 1, DrawSpace::Canvas);
    }
    for (std::size_t i = 0; i < frames.size(); ++i) {
        const float x = left + gw * (float(i + 240 - frames.size()) + 0.5f);
        const float h = graphH * std::min(frames[i].ms, 33.333f) / 33.333f, cpu = graphH * std::min(frames[i].cpuMs, 33.333f) / 33.333f;
        const Color c = frames[i].ms <= 17.5f ? Color::FromHex(0x52D273FF) : frames[i].ms <= 34.0f ? Color::FromHex(0xF2C14EFF) : Color::FromHex(0xE5383BFF);
        m_renderer->DrawRect(P(x, gBottom + h / 2), S(gw * 0.8f, h), 0, c.WithAlpha(0.85f), kLayer + 1, DrawSpace::Canvas);
        m_renderer->DrawRect(P(x, gBottom + cpu / 2), S(gw * 0.8f, cpu), 0, Color::FromHex(0x2A6FDBFF), kLayer + 2, DrawSpace::Canvas);
    }
    float y = gBottom - 10.0f;
    Text("MS/FRAME  KIND   WHAT (AVERAGE OVER THE GRAPH)", left, y, Color::White().WithAlpha(0.6f));
    for (std::size_t i = 0; i < rows; ++i) {
        const FrameProfiler::Row& r = s.rows[i];
        y -= line;
        const Color c = r.kind == FrameProfiler::Kind::Gpu ? Color::FromHex(0xF4A261FF)
                      : r.kind == FrameProfiler::Kind::Wait || r.kind == FrameProfiler::Kind::Thread ? Color::White().WithAlpha(0.55f)
                      : r.kind == FrameProfiler::Kind::Value ? Color::FromHex(0x8ECAE6FF) : Color::White();
        std::string name = r.name;
        if (r.budget > 0) { name += Format(" / {:g}", r.budget); }
        if (name.size() > 48) { name = name.substr(0, 47) + "~"; }
        Text(Format("{:8.3f}  {:6} {}", r.average, ToString(r.kind), name), left, y, r.overBudget ? Color::FromHex(0xE5383BFF) : c);
    }
#if defined(NDEBUG)
    Text("CTRL+SHIFT+O HIDE   CTRL+SHIFT+L SAVE RECORDING", left, y - line - 4, Color::White().WithAlpha(0.5f));
#else
    Text("DEBUG BUILD: TIMES ARE NOT REPRESENTATIVE   CTRL+SHIFT+L SAVE", left, y - line - 4, Color::FromHex(0xF2C14EFF));
#endif
}

void RenderModule::RecordWorld(EngineContext& ctx, World& world, const FrameTime& time) {
    // Camera follows the active camera entity.
    world.Each<CameraComponent, WorldTransform>([&](Entity, CameraComponent& cam, WorldTransform& wt) {
        if (!cam.active) { return; }
        Camera2D c = cam.camera;
        c.center = Interpolate(wt, time.interpolation).position;
        m_renderer->SetCamera(c);
    });

    {   // tilemaps: the camera's view (its rotated extent's bounding box) picks the chunks
        const Camera2D& cam = m_renderer->GetCamera();
        const Vec2 ext = cam.VisibleExtent(m_renderer->ViewportPixels()) * 0.5f;
        const float cs = std::fabs(std::cos(cam.rotation)), sn = std::fabs(std::sin(cam.rotation));
        const Vec2 half{ext.x * cs + ext.y * sn, ext.x * sn + ext.y * cs};
        const Rect view{cam.center - half, cam.center + half};
        world.Each<TilemapLayer>([&](Entity, TilemapLayer& t) {
            if (t.visible && t.map) { t.map->Draw(*m_renderer, view, time.elapsed, t.layer, t.drawLayer, t.tileSet); }
        });
    }

    world.Each<Sprite, WorldTransform>([&](Entity, Sprite& sprite, WorldTransform& wt) {
        if (!sprite.visible) { return; }
        const Texture* tex = ctx.assets->Get(sprite.texture);
        SpriteDraw draw;
        draw.texture = tex ? tex->id : m_renderer->WhiteTexture();
        draw.uv = sprite.uv;
        draw.transform = Interpolate(wt, time.interpolation);
        draw.size = sprite.size * draw.transform.scale;
        draw.transform.scale = {1, 1};
        draw.pivot = sprite.pivot;
        draw.tint = sprite.tint;
        draw.layer = sprite.layer;
        m_renderer->DrawSprite(draw);
        if (m_options.drawMissingAssetMarkers && (!tex || tex->isFallback)) {
            // Floating, bobbing "ERROR" marker above anything drawn with a missing texture.
            const float bob = 0.15f * std::sin(static_cast<float>(time.elapsed) * 4.0f);
            const float h = std::max(0.4f, sprite.size.y * 0.35f);
            m_renderer->DrawText("ERROR", draw.transform.position + Vec2{-h * 1.6f, sprite.size.y * 0.75f + h + bob}, h,
                                 Color::Red(), 1000, DrawSpace::World);
        }
    });
}

void RenderModule::Shutdown(EngineContext& ctx) {
    if (ctx.events && m_settingsSubscription.IsValid()) { ctx.events->Unsubscribe(m_settingsSubscription), m_settingsSubscription = {}; }
    SetFontImageDecoder({}); // (it holds the media module's codecs)
#if MACRO_HAS_STD_THREADS
    if (m_shotThread.joinable()) { m_shotThread.join(); } // a screenshot still encoding: finish it (not written)
#endif
    ctx.services->Revoke<IRenderer2D>();
    ctx.services->Revoke<IRenderHooks>();
    ctx.assets->UnregisterLoader(TypeIdOf<Texture>());
    ctx.assets->UnregisterLoader(TypeIdOf<Font>());
    m_renderer3D.reset();
    m_renderer.reset(); // queues the deletion of its own GPU objects
    if (m_threaded) {
        StopRenderThread(); // the render thread draws what is pending, then shuts the device down
    } else if (m_device) {
        m_device->Shutdown();
    }
    m_device.reset();
}

} // namespace macro
