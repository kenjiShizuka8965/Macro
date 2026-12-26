#include "macro/core/Log.hpp"
#include "PowerSampler.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#if defined(__linux__) && !defined(__wasm__)
#include <dirent.h>
#endif
#if (defined(__linux__) || defined(__APPLE__)) && !defined(__wasm__)
#include <dlfcn.h>
#define MACRO_DLOPEN(name) dlopen(name, RTLD_NOW | RTLD_LOCAL)
#define MACRO_DLSYM(lib, name) dlsym(lib, name)
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#define MACRO_DLOPEN(name) reinterpret_cast<void*>(LoadLibraryA(name))
#define MACRO_DLSYM(lib, name) reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(lib), name))
#endif
#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#endif

namespace macro {

namespace { bool g_powerDebug = false; }
void SetPowerSamplerDebug(bool on) { g_powerDebug = on; }
bool PowerSamplerDebug() { return g_powerDebug; }


namespace {
#if defined(__linux__) && !defined(__wasm__)
bool ReadNumber(const std::string& path, unsigned long long& value) {
    std::FILE* f = std::fopen(path.c_str(), "r");
    if (!f) { return false; }
    const bool ok = std::fscanf(f, "%llu", &value) == 1;
    std::fclose(f);
    return ok;
}
std::string FindGpuPowerFile() { // the first amdgpu/hwmon device with a power reading
    for (int card = 0; card < 8; ++card) {
        const std::string base = "/sys/class/drm/card" + std::to_string(card) + "/device/hwmon";
        DIR* dir = opendir(base.c_str());
        if (!dir) { continue; }
        std::string found;
        while (dirent* e = readdir(dir)) {
            if (std::string(e->d_name).rfind("hwmon", 0) != 0) { continue; }
            for (const char* file : {"/power1_average", "/power1_input"}) {
                unsigned long long v = 0;
                const std::string path = base + "/" + e->d_name + file;
                if (found.empty() && ReadNumber(path, v)) { found = path; }
            }
        }
        closedir(dir);
        if (!found.empty()) { return found; }
    }
    return {};
}
#endif
} // namespace

// ---- NVML (NVIDIA driver): GPU board power in milliwatts ---------------------------------------------------------
// ---- IOReport (macOS): energy counters per power domain, as deltas between two samples ---------------------------
struct PowerSampler::Platform {
#if defined(MACRO_DLOPEN)
    using NvmlInit = int (*)();
    using NvmlHandle = int (*)(unsigned, void**);
    using NvmlPower = int (*)(void*, unsigned*);
    NvmlPower nvmlPower = nullptr;
    void* nvmlDevice = nullptr;
#endif
#if defined(__APPLE__)
    // IOReport is a private framework (no header): the functions powermetrics, asitop and macmon use.
    using CopyChannels = CFMutableDictionaryRef (*)(CFStringRef group, CFStringRef subgroup, std::uint64_t, std::uint64_t, std::uint64_t);
    using Subscribe = void* (*)(void*, CFMutableDictionaryRef channels, CFMutableDictionaryRef* subscribed, std::uint64_t, CFTypeRef);
    using Samples = CFDictionaryRef (*)(void* subscription, CFMutableDictionaryRef subscribed, CFTypeRef);
    using Delta = CFDictionaryRef (*)(CFDictionaryRef previous, CFDictionaryRef current, CFTypeRef);
    using ChannelName = CFStringRef (*)(CFDictionaryRef channel);
    using IntegerValue = std::int64_t (*)(CFDictionaryRef channel, std::int32_t);
    using UnitLabel = CFStringRef (*)(CFDictionaryRef channel);
    Samples samples = nullptr;
    Delta delta = nullptr;
    ChannelName channelName = nullptr;
    IntegerValue integerValue = nullptr;
    UnitLabel unitLabel = nullptr;
    void* subscription = nullptr;
    CFMutableDictionaryRef subscribed = nullptr;
    CFDictionaryRef previous = nullptr;
    struct Window { double seconds, gpu, cpu; };
    std::vector<Window> window; ///< energy deltas of the last ~2 s
    std::chrono::steady_clock::time_point previousTime{};
#endif
};

PowerSampler::~PowerSampler() {
#if defined(__APPLE__)
    if (m_platform && m_platform->previous) { CFRelease(m_platform->previous); }
#endif
    delete m_platform;
}

#if defined(__APPLE__)
namespace {
std::string ToStd(CFStringRef s) {
    char buf[128] = {};
    if (s) { CFStringGetCString(s, buf, sizeof(buf), kCFStringEncodingUTF8); }
    return buf;
}
/// Watts of the GPU and CPU domains between two IOReport samples (energy counters, units per channel).
void ReadIoReport(PowerSampler::Platform& p, double& gpuWatts, double& cpuWatts) {
    const auto now = std::chrono::steady_clock::now();
    CFDictionaryRef current = p.samples(p.subscription, p.subscribed, nullptr);
    if (!current) { return; }
    if (p.previous) {
        const double seconds = std::chrono::duration<double>(now - p.previousTime).count();
        if (CFDictionaryRef d = p.delta(p.previous, current, nullptr)) {
            const auto channels = static_cast<CFArrayRef>(CFDictionaryGetValue(d, CFSTR("IOReportChannels")));
            double gpu = 0, cpu = 0, cpuTotal = -1, gpuEnergy = -1;
            const bool debug = PowerSamplerDebug();
            static int printed = 0; // samples printed (dev.power.debug)
            for (CFIndex i = 0, n = channels ? CFArrayGetCount(channels) : 0; i < n; ++i) {
                const auto ch = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(channels, i));
                const std::string name = ToStd(p.channelName(ch)), unit = ToStd(p.unitLabel(ch));
                const double scale = unit == "nJ" ? 1e-9 : unit == "uJ" ? 1e-6 : unit == "mJ" ? 1e-3 : 0.0;
                const double joules = double(p.integerValue(ch, 0)) * scale;
                if (debug && printed < 4) { LogPrintf(LogLevel::Info, "[power] IOReport channel '%s' (%s): %.4f J since the last sample\n", name.c_str(), unit.c_str(), joules); }
                // Chips report the same energy in several channels (M5: "GPU" and "GPU Energy"; "CPU Energy" and the
                // cluster totals "ECPU" / "PCPU" and their cores): take one of each, best first.
                if (name == "GPU Energy") { gpuEnergy = joules; }
                else if (name == "GPU") { gpu = joules; }
                else if (name == "CPU Energy") { cpuTotal = joules; }
                else if (name == "ECPU" || name == "PCPU") { cpu += joules; }
            }
            ++printed;
            if (gpuEnergy > 0) { gpu = gpuEnergy; }
            if (cpuTotal > 0) { cpu = cpuTotal; }
            // Watts over a rolling ~2 s window: some counters (the M5's CPU energy) only update every second or so,
            // and a single 0.5 s delta then reads 0.
            p.window.push_back({seconds, gpu, cpu});
            double t = 0, g = 0, c = 0;
            for (const auto& w : p.window) { t += w.seconds, g += w.gpu, c += w.cpu; }
            while (p.window.size() > 1 && t - p.window.front().seconds >= 2.0) {
                t -= p.window.front().seconds, g -= p.window.front().gpu, c -= p.window.front().cpu;
                p.window.erase(p.window.begin());
            }
            if (t > 0) { gpuWatts = g / t, cpuWatts = c > 0 ? c / t : -1.0; }
            CFRelease(d);
        }
        CFRelease(p.previous);
    }
    p.previous = current, p.previousTime = now;
}
} // namespace
#endif

void PowerSampler::Sample(FrameProfiler& profiler) {
#if !defined(__wasm__)
    const auto now = std::chrono::steady_clock::now();
    if (!m_searched) {
        m_searched = true;
        m_platform = new Platform();
#if defined(__linux__)
        m_gpuFile = FindGpuPowerFile();
        unsigned long long v = 0;
        if (ReadNumber("/sys/class/powercap/intel-rapl:0/energy_uj", v)) {
            m_cpuEnergyFile = "/sys/class/powercap/intel-rapl:0/energy_uj", m_lastEnergy = v, m_lastEnergyTime = now;
        }
#endif
#if defined(MACRO_DLOPEN) && !defined(__APPLE__)
        if (m_gpuFile.empty()) { // NVIDIA: NVML
#if defined(_WIN32)
            void* lib = MACRO_DLOPEN("nvml.dll");
#else
            void* lib = MACRO_DLOPEN("libnvidia-ml.so.1");
#endif
            auto init = lib ? reinterpret_cast<Platform::NvmlInit>(MACRO_DLSYM(lib, "nvmlInit_v2")) : nullptr;
            auto handle = lib ? reinterpret_cast<Platform::NvmlHandle>(MACRO_DLSYM(lib, "nvmlDeviceGetHandleByIndex_v2")) : nullptr;
            auto power = lib ? reinterpret_cast<Platform::NvmlPower>(MACRO_DLSYM(lib, "nvmlDeviceGetPowerUsage")) : nullptr;
            if (init && handle && power && init() == 0 && handle(0, &m_platform->nvmlDevice) == 0) { m_platform->nvmlPower = power; }
        }
#endif
#if defined(__APPLE__)
        if (void* lib = MACRO_DLOPEN("/usr/lib/libIOReport.dylib")) {
            auto copy = reinterpret_cast<Platform::CopyChannels>(MACRO_DLSYM(lib, "IOReportCopyChannelsInGroup"));
            auto subscribe = reinterpret_cast<Platform::Subscribe>(MACRO_DLSYM(lib, "IOReportCreateSubscription"));
            Platform& p = *m_platform;
            p.samples = reinterpret_cast<Platform::Samples>(MACRO_DLSYM(lib, "IOReportCreateSamples"));
            p.delta = reinterpret_cast<Platform::Delta>(MACRO_DLSYM(lib, "IOReportCreateSamplesDelta"));
            p.channelName = reinterpret_cast<Platform::ChannelName>(MACRO_DLSYM(lib, "IOReportChannelGetChannelName"));
            p.integerValue = reinterpret_cast<Platform::IntegerValue>(MACRO_DLSYM(lib, "IOReportSimpleGetIntegerValue"));
            p.unitLabel = reinterpret_cast<Platform::UnitLabel>(MACRO_DLSYM(lib, "IOReportChannelGetUnitLabel"));
            if (copy && subscribe && p.samples && p.delta && p.channelName && p.integerValue && p.unitLabel) {
                if (CFMutableDictionaryRef channels = copy(CFSTR("Energy Model"), nullptr, 0, 0, 0)) {
                    p.subscription = subscribe(nullptr, channels, &p.subscribed, 0, nullptr);
                    CFRelease(channels);
                }
            }
        }
#endif
    }
    if (now - m_last >= std::chrono::milliseconds(500)) {
        m_last = now;
#if defined(__linux__)
        unsigned long long v = 0;
        if (!m_gpuFile.empty() && ReadNumber(m_gpuFile, v)) { m_gpuWatts = double(v) / 1e6; }
        if (!m_cpuEnergyFile.empty() && ReadNumber(m_cpuEnergyFile, v)) {
            const double seconds = std::chrono::duration<double>(now - m_lastEnergyTime).count();
            if (v >= m_lastEnergy && seconds > 0) { m_cpuWatts = double(v - m_lastEnergy) / 1e6 / seconds; }
            m_lastEnergy = v, m_lastEnergyTime = now;
        }
#endif
#if defined(MACRO_DLOPEN) && !defined(__APPLE__)
        unsigned mw = 0;
        if (m_platform->nvmlPower && m_platform->nvmlPower(m_platform->nvmlDevice, &mw) == 0) { m_gpuWatts = mw / 1000.0; }
#endif
#if defined(__APPLE__)
        if (m_platform->subscription) { ReadIoReport(*m_platform, m_gpuWatts, m_cpuWatts); }
#endif
    }
    if (m_gpuWatts >= 0) { profiler.Add("GPU power (W)", FrameProfiler::Kind::Value, m_gpuWatts); }
    if (m_cpuWatts >= 0) { profiler.Add("CPU power (W)", FrameProfiler::Kind::Value, m_cpuWatts); }
#else
    (void)profiler;
#endif
}

} // namespace macro
