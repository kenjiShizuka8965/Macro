#pragma once
#include <atomic>
#include <memory>
#include "macro/core/Events.hpp"
#include "macro/core/FramePacer.hpp"
#include "macro/core/Module.hpp"
#include "macro/core/render/IRenderHooks.hpp"
#include "macro/core/SpinLock.hpp"
#include "macro/core/Threading.hpp"
#include "macro/render/BatchRenderer2D.hpp"
#include "macro/render/Renderer3D.hpp"
#if MACRO_HAS_STD_THREADS
#include <condition_variable>
#include <mutex>
#include <thread>
#endif

namespace macro {

/// Creates the device for whatever IGraphicsContext the platform provided, registers the Texture
/// loader, publishes IRenderer2D, and runs the Render-phase systems (sprites, animation, camera).
///
/// Frame pipeline: during the Render phase everything is *recorded* into a RenderFrame (plain data).
/// At the end of the phase the frame is handed to the device. With EngineConfig::renderThread the
/// device executes it - and presents - on a dedicated render thread that owns the graphics context,
/// while the main thread already simulates and records the next frame (one frame in flight).
/// Without it (single-threaded, Web, macOS default) the same frame is executed inline.
class RenderModule final : public IModule, public IRenderHooks {
public:
    struct Options {
        ReferenceResolution reference{1920, 1080};
        bool drawMissingAssetMarkers = true; ///< floating "ERROR" label over sprites with fallback textures
    };
    RenderModule() = default;
    explicit RenderModule(Options options) : m_options(options) {}
    std::string_view Name() const override { return "Render"; }
    bool Initialize(EngineContext& ctx) override;
    void AfterExecute(std::function<void(IRenderDevice&)> fn) override { m_hooks.push_back(std::move(fn)); }
    void BeforeExecute(std::function<void(IRenderDevice&)> fn) override { m_beforeHooks.push_back(std::move(fn)); }
    void Shutdown(EngineContext& ctx) override;

private:
    void ApplyHdr(); ///< display.hdr* -> the render device
    SubscriptionId m_settingsSubscription; ///< (dev.gfx.* / display.hdr* changes)
    void RecordWorld(EngineContext& ctx, World& world, const FrameTime& time);
    void Submit(EngineContext& ctx);
    void StartRenderThread();
    void StopRenderThread();
    /// Device timings into the profiler; returns the device's waits (ms) on the thread that executed.
    double ReportTimings(EngineContext& ctx);
    void DrawProfilerOverlay(const FrameProfiler& profiler);
    void SaveRecording(EngineContext& ctx, const char* why, bool requested = false);

    Options m_options{};
    std::unique_ptr<IRenderDevice> m_device;
    std::unique_ptr<BatchRenderer2D> m_renderer;
    std::unique_ptr<Renderer3D> m_renderer3D;
    IGraphicsContext* m_context = nullptr;
    std::vector<std::function<void(IRenderDevice&)>> m_hooks; ///< AfterExecute calls for the frame being recorded
    std::vector<std::function<void(IRenderDevice&)>> m_beforeHooks; ///< BeforeExecute calls, same
    macro::RenderFrame m_recorded;  ///< filled by the main thread
    macro::RenderFrame m_executing; ///< owned by whoever executes it (render thread or inline)
#if MACRO_HAS_STD_THREADS
    std::thread m_renderThread;
    std::mutex m_mutex;
    std::condition_variable m_wake;
    bool m_frameReady = false; ///< m_executing holds a frame the render thread has not drawn yet
    bool m_stop = false;
#endif
    bool m_threaded = false;
    // Frame-time overlay (Ctrl+Shift+O) and recordings (Ctrl+Shift+L, or automatically on a hitch with --profile).
    void DrawSubtitles(const Subtitles& subtitles);
    DebugDraw* m_debugDraw = nullptr; ///< visualiser lines (Ctrl+Shift+V)
    bool m_overlay = false, m_autoSave = false, m_ctrl = false, m_shift = false, m_saveRequested = false;
    double m_lastAutoSave = -1e9;
    // Screenshots (F12): the frame carries a capture callback; the pixels come back from the executing thread and
    // are written as PNG on the main thread.
    void SaveScreenshot(EngineContext& ctx);
    bool m_screenshotRequested = false;
    SpinLock m_shotMutex;
    std::unique_ptr<gfx::ImageData> m_shot; ///< guarded by m_shotMutex
    ByteBuffer m_shotPng;                   ///< encoded off the main thread
    double m_shotEncodeMs = 0;
    std::uint32_t m_shotWidth = 0, m_shotHeight = 0;
    std::atomic<bool> m_shotEncoded{false};
    bool m_shotEncoding = false;
    int m_shotWaitFrames = 0; ///< frames since a screenshot capture was requested (0: none pending)
    int m_requestSubmits = 0; ///< Submit calls while a capture request waits (diagnosis)
#if MACRO_HAS_STD_THREADS
    std::thread m_shotThread;
#endif
    FramePacer m_pacer;            ///< low-latency vsync pacing (render.frame_pacing), main-thread path only
    Settings* m_settings = nullptr;
    void Pace(EngineContext& ctx, double presentCallSeconds, double presentReturnSeconds);
    double m_latencyMs = 0.0;          ///< input -> present of the frame the render thread finished last (m_mutex)
    double m_frameInputSeconds = 0.0;
    float m_dynamicScale = 1.0f, m_frameSeconds = 1.0f / 60.0f; ///< dynamic resolution: current scale, smoothed frame time
    int m_scaleCooldown = 0;  ///< FrameTime::inputSeconds of the frame being recorded
    double m_executeMs = 0.0, m_presentMs = 0.0; ///< measured on whichever thread executes (guarded by m_mutex when threaded)
};

} // namespace macro
