#include "macro/core/Utf8Path.hpp"
#include "macro/core/Replay.hpp"

namespace macro {

namespace {
constexpr char kMagic[8] = {'M', 'A', 'C', 'R', 'O', 'R', 'P', 'L'};
constexpr std::uint32_t kVersion = 1;
constexpr std::uint32_t kMaxChunk = 64u << 20; // a corrupt size must not allocate gigabytes

template <typename T>
void Put(std::FILE* f, const T& v) { std::fwrite(&v, sizeof(T), 1, f); }
template <typename T>
bool Get(std::FILE* f, T& v) { return std::fread(&v, sizeof(T), 1, f) == 1; }
} // namespace

bool Replay::StartRecording(const std::string& path, std::uint64_t seed, double fixedHz) {
    Stop();
    m_file = OpenFileUtf8(path, "wb");
    if (!m_file) { m_error = "cannot write " + path; return false; }
    std::fwrite(kMagic, 1, 8, m_file);
    Put(m_file, kVersion), Put(m_file, seed), Put(m_file, fixedHz);
    m_mode = Mode::Record;
    m_frame = m_desyncs = m_firstDesync = 0;
    return true;
}

bool Replay::StartPlayback(const std::string& path, std::uint64_t& seed, double& fixedHz) {
    Stop();
    m_file = OpenFileUtf8(path, "rb");
    if (!m_file) { m_error = "cannot read " + path; return false; }
    char magic[8] = {};
    std::uint32_t version = 0;
    if (std::fread(magic, 1, 8, m_file) != 8 || std::memcmp(magic, kMagic, 8) != 0 || !Get(m_file, version) || version != kVersion || !Get(m_file, seed) ||
        !Get(m_file, fixedHz) || !(fixedHz >= 1.0 && fixedHz <= 1000.0)) { // also rejects NaN
        m_error = path + " is not a MacroEngine replay (or a different version)";
        std::fclose(m_file), m_file = nullptr;
        return false;
    }
    m_mode = Mode::Play;
    m_frame = m_desyncs = m_firstDesync = 0;
    return true;
}

void Replay::Stop() {
    if (m_file) { std::fclose(m_file), m_file = nullptr; }
    m_mode = Mode::Off;
    m_chunks.clear();
}

bool Replay::BeginFrame() {
    m_chunks.clear();
    if (m_mode != Mode::Play) { return true; }
    std::uint32_t count = 0;
    if (!Get(m_file, count)) { return false; } // end of the recording
    if (count > 4096) { m_error = "corrupt replay (chunk count)"; return false; }
    for (std::uint32_t i = 0; i < count; ++i) {
        Chunk c;
        std::uint32_t size = 0;
        if (!Get(m_file, c.tag) || !Get(m_file, size) || size > kMaxChunk) { m_error = "truncated replay"; return false; }
        c.bytes.resize(size);
        if (size && std::fread(c.bytes.data(), 1, size, m_file) != size) { m_error = "truncated replay"; return false; }
        m_chunks.push_back(std::move(c));
    }
    ++m_frame;
    return true;
}

void Replay::EndFrame() {
    if (m_mode != Mode::Record) { return; }
    Put(m_file, std::uint32_t(m_chunks.size()));
    for (const Chunk& c : m_chunks) {
        Put(m_file, c.tag), Put(m_file, std::uint32_t(c.bytes.size()));
        if (!c.bytes.empty()) { std::fwrite(c.bytes.data(), 1, c.bytes.size(), m_file); }
    }
    m_chunks.clear();
    ++m_frame;
}

void Replay::Write(std::uint32_t tag, const void* data, std::size_t size) {
    if (m_mode != Mode::Record) { return; }
    Chunk c{tag, std::vector<std::byte>(size)};
    if (size) { std::memcpy(c.bytes.data(), data, size); }
    m_chunks.push_back(std::move(c));
}

std::span<const std::byte> Replay::Read(std::uint32_t tag) const {
    for (const Chunk& c : m_chunks) {
        if (c.tag == tag) { return c.bytes; }
    }
    return {};
}

void Replay::Check(std::uint32_t tag, std::uint64_t hash) {
    if (m_mode == Mode::Record) { WriteValue(tag, hash); }
    if (m_mode == Mode::Play) {
        std::uint64_t recorded = 0;
        if (ReadValue(tag, recorded) && recorded != hash) {
            if (m_desyncs++ == 0) { m_firstDesync = m_frame; }
        }
    }
}

} // namespace macro
