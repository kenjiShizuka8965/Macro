// CRT pipeline demo on the gfx renderer (software, or Vulkan with `vulkan` first): a terminal screen with an expanding "strike" ring, shown through
// gfx/Crt.hpp (Lottes CRTS beam + crt-beans widths + crtemu persistence + halation + hum bar + exposure), and the
// Blur Busters / Lottes rolling-scan beam simulator as it would run on a 240 Hz display.
//
//   zig build gfx-demo -- [frames] [out-dir]
//   zig build gfx-demo -- vulkan window [seconds] [vsync|lowlatency|immediate]
// The window mode runs the CRT live in a window (Vulkan presents it; resizable, letterboxed) and prints the frame
// rate and where each frame's time goes once a second. It stops when the window closes or after `seconds`.
// S saves a 16-bit screenshot without stalling the frame (ReadbackLater); Escape quits.
// Saves screenshots://crt_fused.png and crt_fused16.png (your Pictures/MacroEngine CRT Demo folder, or out-dir
// when given) and prints the compiled plan and timings with fusion on and off. MACRO_RENDER_DEBUG=2 also prints
// the generated Slang.
#include <algorithm>
#include "macro/gfx/Switches.hpp"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include "macro/core/Events.hpp"
#include "macro/core/JobSystem.hpp"
#include "macro/gfx/effects/Crt.hpp"
#include "macro/gfx/Frame.hpp"
#include "macro/platform/IWindow.hpp"
#include "macro/runtime/UserFolders.hpp"

#define STB_EASY_FONT_IMPLEMENTATION
#include "stb_easy_font.h"

using namespace macro;
using namespace macro::gfx;

namespace {

constexpr ImageDesc kSignal{320, 240, Format::RGBA16F};
constexpr ImageDesc kScreen{960, 720, Format::RGBA16F};

/// Text as triangles (stb_easy_font quads; its y axis points down, ours up).
void Text(std::vector<Vertex>& out, const char* text, float x, float y, float scale) {
    static char buffer[64 * 1024];
    const int quads = stb_easy_font_print(0, 0, const_cast<char*>(text), nullptr, buffer, sizeof(buffer));
    const float* v = reinterpret_cast<const float*>(buffer);
    for (int q = 0; q < quads; ++q) {
        Vertex c[4];
        for (int i = 0; i < 4; ++i) {
            const float* p = v + (q * 4 + i) * 4; // x, y, z, colour
            c[i] = {x + p[0] * scale, y - p[1] * scale, 0, 0, 0.25f, 1.0f, 0.45f, 1.0f};
        }
        for (int i : {0, 1, 2, 0, 2, 3}) { out.push_back(c[i]); }
    }
}

/// The terminal: text (raster) + an expanding "strike" ring with a flash, at the signal's low resolution, in
/// linear light. Everything CRT-specific lives in gfx/Crt.hpp.
Image Signal(FrameBuilder& f, int frame, const std::vector<Vertex>& text) {
    const float t = float(frame) / 30.0f;
    Image textImg = f.Raster("terminal text", kSignal, text, {}, Blend::Alpha, {0.0f, 0.0f, 0.0f, 1.0f});
    return f.Kernel("strike", {textImg}, kSignal, [&](KernelContext& k) {
        Expr p = k.Pixel();
        Expr d = p - k.Const(220.0f, 120.0f, 0.0f, 0.0f);
        Expr r = Sqrt(Dot3(d * k.Const(1, 1, 0, 0), d * k.Const(1, 1, 0, 0)));     // distance to the impact
        Expr radius = k.Uniform(4.0f + 30.0f * (1.0f - std::exp(-t * 1.5f)));      // grows, then settles
        Expr ring = Exp(-Abs(r - radius) * 0.6f);                                    // a crisp circle
        Expr core = Exp(-r * 0.25f) * k.Uniform(std::exp(-t * 0.8f));               // fading flash
        Expr glow = (ring + core) * k.Const(1.0f, 0.55f, 0.25f, 0.0f);
        return k.Sample(0) + glow;
    });
}

void RecordFrame(FrameBuilder& f, int frame, const std::vector<Vertex>& text) {
    f.Present(Crt(f, Signal(f, frame, text), kScreen, CrtSettings{}, float(frame) / 30.0f));
}

/// Average ms per frame, not counting the first frame: that one compiles the plan and (on GPU backends) creates
/// every pipeline, which is reported separately as `firstMs` - it is the one-off cost, the rest is the steady state.
double RunFrames(Renderer& r, int frames, const std::vector<Vertex>& text, FrameStats& last, double& firstMs) {
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < frames; ++i) {
        RecordFrame(r.BeginFrame(), i, text);
        last = r.EndFrame();
        if (i == 0) {
            firstMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            t0 = std::chrono::steady_clock::now();
        }
    }
    return frames > 1 ? std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / (frames - 1) : firstMs;
}

std::vector<Vertex> TerminalText() {
    std::vector<Vertex> text;
    const char* lines[] = {"LOGON: ********", "", "STRATEGIC SIMULATION READY", "> RUN SCENARIO 7", "", "IMPACT DETECTED  SECTOR 4",
                           "ESTIMATED YIELD   ######", "", "> _"};
    for (int i = 0; i < 9; ++i) { Text(text, lines[i], 14.0f, 222.0f - float(i) * 22.0f, 1.6f); }
    return text;
}

int RunWindow(int argc, char** argv) {
    const double seconds = argc > 2 ? std::atof(argv[2]) : 0.0; // 0: until the window is closed
    const std::string modeName = argc > 3 ? argv[3] : "vsync";
    const PresentMode mode = modeName == "immediate" ? PresentMode::Immediate : modeName == "lowlatency" ? PresentMode::LowLatency : PresentMode::VSync;
    std::unique_ptr<IWindow> window = CreateDefaultWindow();
    WindowDesc desc;
    desc.title = "MacroEngine - CRT demo";
    desc.width = int(kScreen.width), desc.height = int(kScreen.height);
    desc.api = GraphicsApi::Vulkan; // no OpenGL context: the renderer makes its own surface
    if (!window->Create(desc)) { std::fprintf(stderr, "could not open a window (no display?)\n"); return 1; }

    VirtualFileSystem files;
    MountUserFolders(files, ResolveUserFolders("MacroEngine", "CRT Demo"));
    std::unique_ptr<IJobSystem> jobs = CreateJobSystem(-1);
    Renderer r(jobs.get(), CompileOptions{.debug = 0});
    std::printf("backend: %s%s%s\n", r.BackendName().c_str(), r.BackendError().empty() ? "" : " - requested backend unavailable: ", r.BackendError().c_str());
    if (r.UseProgramCache(files)) { std::printf("compiled GPU programs kept in %s\n", files.NativePath(Uri("cache://gpu/")).c_str()); }
    NativeWindow native = window->Native();
    if (!r.AttachWindow(native, mode)) {
        std::fprintf(stderr, "cannot show frames in a window: %s\n(`vulkan` as the first argument selects the Vulkan backend)\n", r.WindowError().c_str());
        return 1;
    }
    const std::vector<Vertex> text = TerminalText();
    EventBus events;
    events.Subscribe<WindowResizedEvent>([&](const WindowResizedEvent&) { // not polled: asking X11 is a server round trip
        native = window->Native();
        r.ResizeWindow(native.width, native.height);
    });
    bool shoot = false, quit = false;
    int shots = 0;
    events.Subscribe<KeyEvent>([&](const KeyEvent& e) {
        if (e.down && !e.repeat && e.key == Key::S) { shoot = true; }
        if (e.down && e.key == Key::Escape) { quit = true; }
    });
    const auto start = std::chrono::steady_clock::now();
    auto second = start;
    int frame = 0, framesThisSecond = 0;
    FrameStats stats;
    while (!window->ShouldClose() && !quit) {
        window->PollEvents(events);
        FrameBuilder& f = r.BeginFrame();
        Image screen = Crt(f, Signal(f, frame, text), kScreen, CrtSettings{}, float(frame) / 30.0f);
        f.Present(screen);
        if (shoot) { // the pixels arrive a couple of frames later; the window never waits for them
            const Uri uri("screenshots://crt_window_" + std::to_string(++shots) + ".png");
            f.ReadbackLater(screen, [&files, uri](ImageData&& image) {
                const bool ok = SaveImage(files, uri, image, {.sixteenBit = true});
                std::printf("%s %s\n", ok ? "saved" : "FAILED to save", files.NativePath(uri).c_str());
            });
            shoot = false;
        }
        ++frame;
        stats = r.EndFrame();
        if (frame == 1) {
            std::printf("first frame, incl. compiling: %.1f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        }
        ++framesThisSecond;
        const auto t = std::chrono::steady_clock::now();
        if (t - second >= std::chrono::seconds(1)) {
            const double elapsed = std::chrono::duration<double>(t - second).count();
            std::printf("%.1f fps (%s, %ux%u window)\n", framesThisSecond / elapsed, modeName.c_str(), native.width, native.height);
            double gpu = 0;
            for (const auto& st : stats.steps) {
                if (st.name.rfind("[cpu]", 0) != 0) { gpu += st.ms; }
            }
            std::printf("  gpu steps %.3f ms;", gpu);
            for (const auto& st : stats.steps) {
                if (st.name.rfind("[cpu]", 0) == 0) { std::printf(" %s %.3f ms;", st.name.c_str() + 6, st.ms); }
            }
            std::printf("\n");
            second = t, framesThisSecond = 0;
        }
        if (seconds > 0 && std::chrono::duration<double>(t - start).count() >= seconds) { break; }
    }
    std::printf("%d frames shown\n", frame);
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && (std::string(argv[1]) == "vulkan" || std::string(argv[1]) == "metal")) { // (first: the backend; the rest as before)
        gfx::Switches w = gfx::GetSwitches();
        w.defaultBackend = argv[1], gfx::SetSwitches(w);
        --argc, ++argv;
    }
    if (argc > 1 && std::string(argv[1]) == "window") { return RunWindow(argc, argv); }
    const int frames = argc > 1 ? std::max(1, std::atoi(argv[1])) : 45;
    // Files go through the virtual file system: screenshots:// is the user's Pictures folder unless an output
    // folder was given on the command line (then that folder is mounted as screenshots:// instead).
    VirtualFileSystem files;
    if (argc > 2) { files.Mount("screenshots", std::make_unique<DirectoryMount>(argv[2], true, FileVisibility::Public)); }
    MountUserFolders(files, ResolveUserFolders("MacroEngine", "CRT Demo"));
    const std::vector<Vertex> text = TerminalText();

    std::unique_ptr<IJobSystem> jobs = CreateJobSystem(-1);
    FrameStats fusedStats, plainStats;
    Renderer fused(jobs.get(), CompileOptions{.debug = 0});
    fused.UseProgramCache(files);
    double fusedFirst = 0, plainFirst = 0;
    const double fusedMs = RunFrames(fused, frames, text, fusedStats, fusedFirst);
    std::puts(fused.LastPlanText().c_str());
    for (const auto& st : fusedStats.steps) { std::printf("  step %-40s %7.2f ms\n", st.name.c_str(), st.ms); }
    const Uri shot8("screenshots://crt_fused.png"), shot16("screenshots://crt_fused16.png");
    const auto te = std::chrono::steady_clock::now();
    const bool saved = SaveImage(files, shot8, fused.Presented()) && SaveImage(files, shot16, fused.Presented(), {.sixteenBit = true});
    std::printf("%s %s and %s -> %s (%.0f ms to encode both)\n", saved ? "saved" : "FAILED to save", shot8.ToString().c_str(),
                shot16.ToString().c_str(), files.NativePath(shot8).c_str(),
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - te).count());

    Renderer plain(jobs.get(), CompileOptions{.fusion = false, .debug = 0});
    const double plainMs = RunFrames(plain, frames, text, plainStats, plainFirst);
    std::printf("fused:   %u kernels per frame, %u images in %u buffers, %.2f ms/frame (first frame, incl. compiling: %.0f ms)\n",
                fusedStats.executedKernels, fusedStats.transientImages, fusedStats.transientBuffers, fusedMs, fusedFirst);
    std::printf("unfused: %u kernels per frame, %u images in %u buffers, %.2f ms/frame (first frame, incl. compiling: %.0f ms)\n",
                plainStats.executedKernels, plainStats.transientImages, plainStats.transientBuffers, plainMs, plainFirst);
    std::printf("backend: %s%s%s\n", fused.BackendName().c_str(), fused.BackendError().empty() ? "" : " - requested backend unavailable: ",
                fused.BackendError().c_str());
    std::printf("%u worker threads, %d frames; replayed plans after the first frame: %s\n", jobs->WorkerCount(), frames,
                fusedStats.compiled ? "no" : "yes");

    // Mask variants, same frame.
    for (const auto& [mask, file] : {std::pair{CrtMask::SlotMask, "crt_slotmask.png"}, std::pair{CrtMask::ShadowMask, "crt_shadowmask.png"}}) {
        Renderer r(jobs.get(), CompileOptions{.debug = 0});
        for (int i = 0; i < frames; ++i) {
            FrameBuilder& f = r.BeginFrame();
            CrtSettings cs;
            cs.mask = mask;
            f.Present(Crt(f, Signal(f, i, text), kScreen, cs, float(i) / 30.0f));
            r.EndFrame();
        }
        SaveImage(files, Uri(std::string("screenshots://") + file), r.Presented());
    }

    // Beam simulator: a 60 Hz tube on a 240 Hz display (4 refreshes per CRT frame). Four consecutive refreshes side
    // by side, then their average (what the eye integrates): it should look like the plain CRT, a little dimmer.
    {
        Renderer r(jobs.get(), CompileOptions{.debug = 0});
        BeamSimulatorSettings bs;
        CrtSettings cs;
        for (float& p : cs.persistence) { p = 0.0f; } // the simulator models the phosphor fade itself
        const ImageDesc strip{kScreen.width * 4, kScreen.height, kScreen.format};
        ImageData strips{strip, std::vector<float>(std::size_t(strip.width) * strip.height * 4)}, average{kScreen, {}};
        average.rgba.assign(std::size_t(kScreen.width) * kScreen.height * 4, 0.0f);
        const int refreshes = 4 * 12;
        for (int i = 0; i < refreshes; ++i) {
            FrameBuilder& f = r.BeginFrame();
            Image signal = Signal(f, i / 4, text);
            f.Present(Crt(f, CrtBeamSimulator(f, signal, bs, std::uint64_t(i)), kScreen, cs, float(i) / 120.0f));
            r.EndFrame();
            if (i >= refreshes - 4) {
                const auto& px = r.Presented().rgba;
                const int slot = i - (refreshes - 4);
                for (std::uint32_t y = 0; y < kScreen.height; ++y) {
                    std::copy_n(px.data() + std::size_t(y) * kScreen.width * 4, kScreen.width * 4,
                                strips.rgba.data() + (std::size_t(y) * strip.width + std::size_t(slot) * kScreen.width) * 4);
                }
                for (std::size_t k = 0; k < px.size(); ++k) { average.rgba[k] += px[k] * 0.25f; }
            }
        }
        SaveImage(files, Uri("screenshots://crt_beam_refreshes.png"), strips);
        SaveImage(files, Uri("screenshots://crt_beam_average.png"), average);
        std::printf("beam simulator: saved 4 refreshes of one CRT frame + their average (%s)\n", files.NativePath(Uri("screenshots://crt_beam_average.png")).c_str());
    }
    return 0;
}
