#pragma once
// Reads power draw where the OS exposes it without special rights, twice a second, into the profiler as
// "GPU power (W)" / "CPU package power (W)" values. Watts are the headline number for performance per watt: a
// "% busy" figure is relative to the current clock speed and misleads.
//   Linux: amdgpu hwmon power1_average / power1_input (microwatts), Intel/AMD RAPL energy counters (microjoules,
//          readable only when the system allows it).
//   macOS: IOReport "Energy Model" counters (what powermetrics reads; no sudo), loaded at run time.
//   NVIDIA (Windows, Linux): NVML from the driver (nvml.dll / libnvidia-ml.so.1), loaded at run time.
//   Not yet: AMD and Intel GPUs on Windows (ADLX / IGCL SDKs).
#include <chrono>
#include <string>
#include "macro/core/Profiler.hpp"

namespace macro {

/// dev.power.debug: log the raw power channels (macOS IOReport) for the first samples.
void SetPowerSamplerDebug(bool on);
bool PowerSamplerDebug();

class PowerSampler {
public:
    struct Platform; ///< macOS IOReport / NVML state (PowerSampler.cpp)
    ~PowerSampler();
    void Sample(FrameProfiler& profiler);

private:
    bool m_searched = false;
    [[maybe_unused]] std::string m_gpuFile, m_cpuEnergyFile; // Linux only
    double m_gpuWatts = -1.0, m_cpuWatts = -1.0;
    [[maybe_unused]] unsigned long long m_lastEnergy = 0;
    std::chrono::steady_clock::time_point m_last{}, m_lastEnergyTime{};
    Platform* m_platform = nullptr;
};

} // namespace macro
