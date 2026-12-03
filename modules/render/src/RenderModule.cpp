#include "macro/render/RenderModule.hpp"
#include <cmath>
#include "macro/core/Components.hpp"
#include "macro/render/RenderComponents.hpp"

extern "C" {
unsigned char* stbi_load_from_memory(const unsigned char* buffer, int len, int* x, int* y, int* channels, int desired);
void stbi_image_free(void* data);
}

namespace macro {
namespace {

/// Decodes PNG/JPG/BMP/TGA into device textures; generates the Source-style checkerboard on failure.
class TextureLoader final : public IAssetLoader {
public:
    explicit TextureLoader(IRenderDevice& device) : m_device(device) {}
    TypeId AssetType() const override { return TypeIdOf<Texture>(); }
    std::string_view DebugName() const override { return "TextureLoader"; }
    std::vector<std::string> Extensions() const override { return {"png", "jpg", "jpeg", "bmp", "tga"}; }

    std::shared_ptr<void> Load(const ByteBuffer& bytes, const Uri&) override {
        int w = 0, h = 0, n = 0;
        unsigned char* pixels = stbi_load_from_memory(reinterpret_cast<const unsigned char*>(bytes.data()),
                                                      static_cast<int>(bytes.size()), &w, &h, &n, 4);
        if (!pixels) { return nullptr; }
        auto tex = MakeTexture(w, h, pixels, false);
        stbi_image_free(pixels);
        return tex;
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

Transform2D Interpolate(const WorldTransform& wt, float alpha) {
    Transform2D t = wt.value;
    t.position = Lerp(wt.previous.position, wt.value.position, alpha);
    t.rotation = wt.previous.rotation + WrapAngle(wt.value.rotation - wt.previous.rotation) * alpha;
    return t;
}

} // namespace

bool RenderModule::Initialize(EngineContext& ctx) {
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
    if (!m_device->Initialize(m_context ? *m_context : s_noContext)) {
        ctx.log->Error("Render", "Render device failed to initialise");
        return false;
    }
    m_renderer = std::make_unique<BatchRenderer2D>(*m_device);
    m_renderer->SetReferenceResolution(m_options.reference);
    ctx.assets->RegisterLoader(std::make_unique<TextureLoader>(*m_device));
    ctx.services->Provide<IRenderer2D>(m_renderer.get(), ctx.owner);

    EngineContext moduleCtx = ctx;
    ctx.scheduler->Add("Render.Animate", Phase::Update, [](World& world, const FrameTime& time) {
        world.Each<Sprite, SpriteAnimation>([&](Entity, Sprite& sprite, SpriteAnimation& anim) {
            if (anim.frameCount <= 1) { return; }
            anim.timer += time.deltaTime;
            while (anim.timer >= anim.frameDuration) {
                anim.timer -= anim.frameDuration;
                anim.currentFrame = static_cast<std::uint16_t>(anim.loop ? (anim.currentFrame + 1) % anim.frameCount
                                                                          : std::min<int>(anim.currentFrame + 1, anim.frameCount - 1));
            }
            const float w = 1.0f / anim.frameCount;
            sprite.uv = Rect{{w * anim.currentFrame, 0.0f}, {w * (anim.currentFrame + 1), 1.0f}};
        });
    }, ctx.owner);
    ctx.scheduler->Add("Render.Begin", Phase::Render, [this](World&, const FrameTime&) {
        m_renderer->BeginFrame(m_context ? m_context->FramebufferSize() : Vec2{1280, 720});
    }, ctx.owner, -100000);
    ctx.scheduler->Add("Render.Sprites", Phase::Render, [this, moduleCtx](World& world, const FrameTime& time) mutable {
        RenderFrame(moduleCtx, world, time);
    }, ctx.owner, 0);
    ctx.scheduler->Add("Render.Submit", Phase::Render, [this](World&, const FrameTime&) { m_renderer->EndFrame(); }, ctx.owner, 100000);
    return true;
}

void RenderModule::RenderFrame(EngineContext& ctx, World& world, const FrameTime& time) {
    // Camera follows the active camera entity.
    world.Each<CameraComponent, WorldTransform>([&](Entity, CameraComponent& cam, WorldTransform& wt) {
        if (!cam.active) { return; }
        Camera2D c = cam.camera;
        c.center = Interpolate(wt, time.interpolation).position;
        m_renderer->SetCamera(c);
    });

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
    ctx.services->Revoke<IRenderer2D>();
    ctx.assets->UnregisterLoader(TypeIdOf<Texture>());
    m_renderer.reset();
    if (m_device) { m_device->Shutdown(); }
    m_device.reset();
}

} // namespace macro
