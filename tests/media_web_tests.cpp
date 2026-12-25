// Browser tests for the web image decoder (tools/web/media_web_tests.html, run by run_gfx_web_tests.py --media):
// IMediaCodecs::StartDecodeAnimation through the page's ImageDecoder - the 6-frame animated WebP and AVIF test files
// (24 px, 50 ms then 100 ms frames, as the GIF they were made from), and refusal of a file that is not an image.
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "macro/core/Module.hpp"
#include "macro/core/Services.hpp"
#include "macro/core/media/IMediaCodecs.hpp"
#include "macro/media/MediaModule.hpp"

#define MACRO_WASM_EXPORT(name) extern "C" __attribute__((export_name(#name)))

namespace {
macro::ServiceRegistry g_services;
macro::EngineContext g_ctx;
macro::MediaModule* g_media = nullptr;
struct Case { std::string name; std::vector<std::byte> bytes; std::unique_ptr<macro::IMediaCodecs::AsyncImageDecode> decode; bool done = false; };
std::vector<Case> g_cases;
int g_failures = 0;
std::optional<macro::ImageAnimation> g_reference; ///< dot.gif through the built-in decoder: the pictures to match
void Check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
    std::fflush(stdout);
    g_failures += ok ? 0 : 1;
}
} // namespace

extern "C" MACRO_WASM_EXPORT(macro_web_alloc) void* macro_web_alloc(int size) { return size > 0 ? std::malloc(static_cast<std::size_t>(size)) : nullptr; }
extern "C" MACRO_WASM_EXPORT(macro_web_free) void macro_web_free(void* p) { std::free(p); }

/// The page hands each test file over (name, bytes) before calling media_web_test_start.
extern "C" MACRO_WASM_EXPORT(media_web_test_file) void media_web_test_file(const char* name, int nameLength, const void* data, int size) {
    const auto* b = static_cast<const std::byte*>(data);
    g_cases.push_back({std::string(name, std::size_t(nameLength)), std::vector<std::byte>(b, b + size), nullptr});
}

extern "C" MACRO_WASM_EXPORT(media_web_test_start) void media_web_test_start() {
    g_ctx.services = &g_services;
    g_media = new macro::MediaModule();
    g_media->Initialize(g_ctx);
    const macro::IMediaCodecs* codecs = g_services.Get<macro::IMediaCodecs>();
    Check(codecs != nullptr, "media codecs registered");
    for (Case& c : g_cases) {
        if (c.name.ends_with(".gif")) { // (the reference: the built-in decoder, synchronous)
            g_reference = codecs ? codecs->DecodeAnimation(c.bytes) : std::nullopt;
            Check(g_reference && g_reference->frames.size() == 6, "dot.gif decoded by the built-in decoder (the reference)");
            c.done = true;
            continue;
        }
        c.decode = codecs ? codecs->StartDecodeAnimation(c.bytes, 64u << 20) : nullptr;
        const bool image = c.name != "README.txt";
        Check((c.decode != nullptr) == image, c.name + (image ? ": decoding in the browser" : ": not an image, no decode started"));
        if (!c.decode) { c.done = true; }
    }
}

/// 0 = still running, 1 = passed, 2 = failed.
extern "C" MACRO_WASM_EXPORT(media_web_test_poll) int media_web_test_poll() {
    bool all = true;
    for (Case& c : g_cases) {
        if (c.done) { continue; }
        if (!c.decode->Done()) { all = false; continue; }
        std::string error;
        const auto a = c.decode->Take(&error);
        c.done = true;
        const bool ok = a && a->width == 24 && a->frames.size() == 6 && a->frames[0].durationMs == 50 && a->frames[5].durationMs == 100 &&
                        a->frames[3].rgba.size() == std::size_t(24 * a->height * 4);
        char detail[96];
        std::snprintf(detail, sizeof detail, " (%dx%d, %zu frames, %d / %d ms)", a ? a->width : 0, a ? a->height : 0, a ? a->frames.size() : 0,
                      a && !a->frames.empty() ? a->frames[0].durationMs : 0, a && a->frames.size() > 5 ? a->frames[5].durationMs : 0);
        Check(ok, c.name + ": 6 frames, 24 px, 50 / 100 ms" + (ok ? std::string() : std::string(detail) + " " + error));
        if (ok && g_reference && g_reference->frames.size() == 6 && g_reference->frames[3].rgba.size() == a->frames[3].rgba.size()) {
            long sum = 0, n = 0; // the same pictures as the GIF (lossy AVIF: close, on opaque pixels)
            const auto& ref = g_reference->frames[3].rgba;
            for (std::size_t i = 0; i < ref.size(); ++i) { if ((i & 3) != 3 && ref[i | 3] == 255) { sum += std::abs(int(a->frames[3].rgba[i]) - int(ref[i])), ++n; } }
            Check(n > 0 && sum / n < 8, c.name + ": frame 3 matches the GIF (mean error " + std::to_string(n ? sum / n : -1) + ")");
        }
    }
    if (!all) { return 0; }
    std::printf(g_failures ? "MEDIA TESTS FAILED\n" : "MEDIA TESTS PASSED\n");
    std::fflush(stdout);
    return g_failures ? 2 : 1;
}
