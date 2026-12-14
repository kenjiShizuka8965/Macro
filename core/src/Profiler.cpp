#include <cstdlib>
#include "macro/core/Profiler.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#elif defined(__APPLE__)
#include <mach/mach.h>
#elif defined(__linux__)
#include <unistd.h>
#endif

namespace macro {

std::size_t ProcessResidentBytes() {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS pmc{};
    return GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)) ? std::size_t(pmc.WorkingSetSize) : 0;
#elif defined(__APPLE__)
    mach_task_basic_info info{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    return task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS ? std::size_t(info.resident_size) : 0;
#elif defined(__linux__)
    long pages = 0, resident = 0;
    if (std::FILE* f = std::fopen("/proc/self/statm", "r")) {
        if (std::fscanf(f, "%ld %ld", &pages, &resident) != 2) { resident = 0; }
        std::fclose(f);
    }
    return std::size_t(resident) * std::size_t(sysconf(_SC_PAGESIZE));
#else
    return 0; // Web: the wasm memory size is the closest thing (not tracked here)
#endif
}

const char* ToString(FrameProfiler::Kind kind) {
    switch (kind) {
        case FrameProfiler::Kind::Cpu: return "cpu";
        case FrameProfiler::Kind::Gpu: return "gpu";
        case FrameProfiler::Kind::Wait: return "wait";
        case FrameProfiler::Kind::Value: return "value";
        case FrameProfiler::Kind::Thread: return "thread";
    }
    return "cpu";
}

FrameProfiler::FrameProfiler() : m_frames(kFrames), m_origin(std::chrono::steady_clock::now()), m_frameStart(m_origin) {}

void FrameProfiler::BeginFrame() {
    const auto now = std::chrono::steady_clock::now();
    LockGuard lock(m_mutex);
    if (m_open) { // close the previous frame: its interval ends here
        Frame& previous = m_frames[m_next % kFrames];
        previous.ms = float(std::chrono::duration<double, std::milli>(now - m_frameStart).count());
        ++m_next;
    }
    m_open = true;
    m_frameStart = now;
    Frame& f = m_frames[m_next % kFrames];
    f.index = m_next;
    f.start = std::chrono::duration<double>(now - m_origin).count();
    f.ms = 0.0f, f.cpuMs = 0.0f;
    m_ended = false, m_waitedMs = 0.0;
    f.samples.clear(); // keeps its capacity: no allocation in a steady state
}

void FrameProfiler::EndFrame() {
    const auto now = std::chrono::steady_clock::now();
    LockGuard lock(m_mutex);
    if (m_open) {
        const double busy = std::chrono::duration<double, std::milli>(now - m_frameStart).count() - m_waitedMs;
        m_frames[m_next % kFrames].cpuMs = float(std::max(0.0, busy));
        m_ended = true;
    }
}

std::uint16_t FrameProfiler::Intern(std::string_view name) {
    auto it = m_ids.find(std::string(name));
    if (it != m_ids.end()) { return it->second; }
    if (m_names.size() >= 0xFFFF) { return 0xFFFF; } // out of names: lumped together
    const auto id = std::uint16_t(m_names.size());
    m_names.emplace_back(name);
    m_ids.emplace(std::string(name), id);
    return id;
}

void FrameProfiler::Add(std::string_view name, Kind kind, double value) {
    if (!enabled) { return; }
    LockGuard lock(m_mutex);
    if (!m_open) { return; }
    if (kind == Kind::Wait && !m_ended) { m_waitedMs += value; }
    const std::uint16_t id = Intern(name);
    auto& samples = m_frames[m_next % kFrames].samples;
    for (Sample& s : samples) { // the same name twice in a frame (a system run per fixed step): summed
        if (s.name == id && s.kind == kind) {
            s.value = kind == Kind::Value ? float(value) : s.value + float(value);
            return;
        }
    }
    samples.push_back({id, kind, float(value)});
}

std::string FrameProfiler::NameOf(std::uint16_t id) const {
    LockGuard lock(m_mutex);
    return id < m_names.size() ? m_names[id] : std::string("(other)");
}

std::vector<FrameProfiler::Frame> FrameProfiler::Recent(std::size_t count) const {
    LockGuard lock(m_mutex);
    const std::uint64_t ended = m_next; // frames 0 .. m_next - 1 are complete
    const std::uint64_t n = std::min<std::uint64_t>({count, ended, kFrames - 1});
    std::vector<Frame> out;
    out.reserve(std::size_t(n));
    for (std::uint64_t i = ended - n; i < ended; ++i) { out.push_back(m_frames[i % kFrames]); }
    return out;
}

FrameProfiler::Summary FrameProfiler::Summarize(std::size_t count) const {
    const std::vector<Frame> frames = Recent(count);
    Summary s;
    s.frames = std::uint32_t(frames.size());
    if (frames.empty()) { return s; }
    std::vector<float> times;
    times.reserve(frames.size());
    double total = 0.0, cpu = 0.0;
    struct Acc { Kind kind; double sum = 0.0, max = 0.0; std::uint32_t frames = 0; };
    std::map<std::uint16_t, Acc> acc;
    for (const Frame& f : frames) {
        times.push_back(f.ms);
        total += f.ms, cpu += f.cpuMs;
        for (const Sample& x : f.samples) {
            Acc& a = acc[x.name];
            a.kind = x.kind, a.sum += x.value, a.max = std::max(a.max, double(x.value)), ++a.frames;
        }
    }
    std::sort(times.begin(), times.end());
    auto percentile = [&](double p) { return double(times[std::min(times.size() - 1, std::size_t(std::ceil(p * double(times.size()))) - (p > 0 ? 1 : 0))]); };
    s.averageMs = total / double(frames.size());
    s.fps = s.averageMs > 0 ? 1000.0 / s.averageMs : 0.0;
    s.p50Ms = percentile(0.5), s.p99Ms = percentile(0.99), s.p999Ms = percentile(0.999), s.maxMs = times.back();
    s.cpuAverageMs = cpu / double(frames.size());
    for (const auto& [id, a] : acc) {
        // Times are averaged over all frames (a step that ran in half of them costs half); values over their own.
        const double average = a.kind == Kind::Value ? a.sum / a.frames : a.sum / double(frames.size());
        s.rows.push_back({NameOf(id), a.kind, average, a.max, a.frames});
    }
    for (const Budget& b : Budgets()) {
        double value = 0.0;
        bool found = true;
        if (b.name == "frame") { value = b.peak ? s.maxMs : s.averageMs; }
        else if (b.name == "cpu") {
            value = s.cpuAverageMs;
            if (b.peak) { value = 0; for (const Frame& f : frames) { value = std::max(value, double(f.cpuMs)); } }
        } else {
            found = false;
            for (Row& r : s.rows) {
                if (r.name != b.name) { continue; }
                found = true;
                value = b.peak ? r.max : r.average;
                if (!b.peak) { r.budget = b.limit; }
                if (value > b.limit) { r.overBudget = true; }
            }
        }
        if (found && value > b.limit) { s.overruns.push_back({b.name, value, b.limit, b.peak}); }
    }
    std::sort(s.rows.begin(), s.rows.end(), [](const Row& a, const Row& b) {
        if ((a.kind == Kind::Value) != (b.kind == Kind::Value)) { return b.kind == Kind::Value; }
        return a.average > b.average;
    });
    return s;
}

namespace {
void AppendEscaped(std::string& out, std::string_view text) {
    out += '"';
    for (char c : text) {
        if (c == '"' || c == '\\') { out += '\\', out += c; }
        else if (static_cast<unsigned char>(c) < 0x20) { char buf[8]; std::snprintf(buf, sizeof(buf), "\\u%04x", c); out += buf; }
        else { out += c; }
    }
    out += '"';
}
void AppendNumber(std::string& out, double v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.4g", std::isfinite(v) ? v : 0.0);
    out += buf;
}
} // namespace

std::vector<Budget> ParseBudgets(std::string_view text, std::vector<std::string>* errors) {
    std::vector<Budget> out;
    std::size_t lineNo = 0;
    while (!text.empty()) {
        ++lineNo;
        const std::size_t nl = text.find('\n');
        std::string_view line = text.substr(0, nl);
        text = nl == std::string_view::npos ? std::string_view{} : text.substr(nl + 1);
        if (const auto hash = line.find('#'); hash != std::string_view::npos) { line = line.substr(0, hash); }
        auto trim = [](std::string_view v) {
            while (!v.empty() && (v.front() == ' ' || v.front() == '\t' || v.front() == '\r')) { v.remove_prefix(1); }
            while (!v.empty() && (v.back() == ' ' || v.back() == '\t' || v.back() == '\r')) { v.remove_suffix(1); }
            return v;
        };
        line = trim(line);
        if (line.empty() || line.starts_with("asset ")) { continue; }
        const auto eq = line.rfind('=');
        Budget b;
        std::string_view name = eq == std::string_view::npos ? std::string_view{} : trim(line.substr(0, eq));
        if (name.starts_with("peak ")) { b.peak = true, name = trim(name.substr(5)); }
        const std::string value(eq == std::string_view::npos ? std::string_view{} : trim(line.substr(eq + 1)));
        char* end = nullptr;
        b.limit = value.empty() ? 0.0 : std::strtod(value.c_str(), &end);
        if (name.empty() || value.empty() || end == value.c_str() || !(b.limit >= 0)) {
            if (errors) { errors->push_back("line " + std::to_string(lineNo) + ": expected \"name = number\""); }
            continue;
        }
        b.name = std::string(name);
        out.push_back(std::move(b));
    }
    return out;
}

void FrameProfiler::SetBudgets(std::vector<Budget> budgets) {
    LockGuard lock(m_mutex);
    m_budgets = std::move(budgets);
}

std::vector<Budget> FrameProfiler::Budgets() const {
    LockGuard lock(m_mutex);
    return m_budgets;
}

void FrameProfiler::SetInfo(std::string_view key, std::string value) {
    LockGuard lock(m_mutex);
    for (auto& [k, v] : m_info) {
        if (k == key) {
            v = std::move(value);
            return;
        }
    }
    m_info.emplace_back(std::string(key), std::move(value));
}

std::string FrameProfiler::Info() const {
    LockGuard lock(m_mutex);
    std::string out;
    for (const auto& [k, v] : m_info) { out += (out.empty() ? "" : "; ") + k + ": " + v; }
    return out;
}

std::string FrameProfiler::ToJson(std::size_t count, std::string_view title) const {
    // {"format":"macro-profile-1","title":..,"names":[..],"kinds":["cpu",..],
    //  "frames":[[start,ms,cpuMs,[[name,kind,value],..]],..]}
    const std::vector<Frame> frames = Recent(count);
    std::vector<std::string> names;
    {
        LockGuard lock(m_mutex);
        names = m_names;
    }
    std::string out = "{\"format\":\"macro-profile-1\",\"title\":";
    AppendEscaped(out, title);
    {
        LockGuard lock(m_mutex);
        out += ",\"info\":{";
        for (std::size_t i = 0; i < m_info.size(); ++i) {
            if (i) { out += ','; }
            AppendEscaped(out, m_info[i].first);
            out += ':';
            AppendEscaped(out, m_info[i].second);
        }
        out += "},\"budgets\":[";
        for (std::size_t i = 0; i < m_budgets.size(); ++i) {
            if (i) { out += ','; }
            out += '[';
            AppendEscaped(out, m_budgets[i].name);
            out += ',';
            AppendNumber(out, m_budgets[i].limit);
            out += m_budgets[i].peak ? ",1]" : ",0]";
        }
        out += ']';
    }
    out += ",\"kinds\":[\"cpu\",\"gpu\",\"wait\",\"value\",\"thread\"],\"names\":[";
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (i) { out += ','; }
        AppendEscaped(out, names[i]);
    }
    out += "],\"frames\":[";
    for (std::size_t i = 0; i < frames.size(); ++i) {
        const Frame& f = frames[i];
        if (i) { out += ",\n"; }
        out += '[';
        AppendNumber(out, f.start), out += ',', AppendNumber(out, f.ms), out += ',', AppendNumber(out, f.cpuMs), out += ",[";
        for (std::size_t k = 0; k < f.samples.size(); ++k) {
            if (k) { out += ','; }
            out += '[' + std::to_string(f.samples[k].name) + ',' + std::to_string(int(f.samples[k].kind)) + ',';
            AppendNumber(out, f.samples[k].value);
            out += ']';
        }
        out += "]]";
    }
    out += "]}\n";
    return out;
}

} // namespace macro
