#include "macro/gfx/lib/Autotune.hpp"
#include "macro/core/Utf8Path.hpp"
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <chrono>
#if !defined(__wasm__)
#endif
#include <sstream>

namespace macro::gfx::lib {
namespace {

std::string CacheKey(Renderer& r, const std::string& key) { return key + "|" + r.BackendName(); }

bool ReadCache(const std::string& file, const std::string& key, std::size_t& choice) {
#if defined(__wasm__)
    (void)file, (void)key, (void)choice;
    return false; // (no files in the browser build: always timed)
#else
    std::FILE* in = macro::OpenFileUtf8(file, "rb"); // (UTF-8 paths, also on Windows)
    if (!in) { return false; }
    char buf[1024];
    bool found = false;
    while (!found && std::fgets(buf, sizeof buf, in)) { // "<key>|<backend name>\t<index>"
        std::string line(buf);
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) { line.pop_back(); }
        const std::size_t tab = line.rfind('\t');
        if (tab != std::string::npos && line.compare(0, tab, key) == 0 && tab == key.size()) {
            choice = std::size_t(std::strtoul(line.c_str() + tab + 1, nullptr, 10)), found = true;
        }
    }
    std::fclose(in);
    return found;
#endif
}

} // namespace

std::size_t Autotune(Renderer& renderer, const std::string& key, std::span<const Candidate> candidates, int passes, const std::string& cacheFile,
                     std::vector<double>* times) {
    if (times) { times->clear(); }
    if (candidates.size() < 2) { return 0; }
    const std::string full = CacheKey(renderer, key);
    std::size_t choice = 0;
    if (!cacheFile.empty() && ReadCache(cacheFile, full, choice) && choice < candidates.size()) { return choice; }
    std::vector<double> best(candidates.size(), 1e30);
    for (std::size_t c = 0; c < candidates.size(); ++c) {
        for (int pass = 0; pass < std::max(passes, 3); ++pass) {
            FrameBuilder& f = renderer.BeginFrame();
            candidates[c](f);
            // a 1x1 readback: EndFrame then waits for the whole frame's GPU work
            const Image done = f.Kernel("autotune done", {}, {}, {1, 1, Format::RGBA32F}, [](KernelContext&) { return Expr(0.0f); });
            (void)f.Readback(done);
            f.Present(done);
            const auto t0 = std::chrono::steady_clock::now();
            renderer.EndFrame();
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (pass >= 2) { best[c] = std::min(best[c], ms); }
        }
    }
    choice = std::size_t(std::min_element(best.begin(), best.end()) - best.begin());
    if (times) { *times = best; }
#if !defined(__wasm__)
    if (!cacheFile.empty()) {
        if (std::FILE* out = macro::OpenFileUtf8(cacheFile, "ab")) { std::fprintf(out, "%s\t%zu\n", full.c_str(), choice), std::fclose(out); }
    }
#endif
    return choice;
}

} // namespace macro::gfx::lib
