#include "macro/net/AvatarSync.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace macro::net {

// ---- AvatarParameters ------------------------------------------------------------------------------------------

bool AvatarParameters::Add(std::string name, AvatarParam::Type type, bool synced, bool saved, float initial, std::string* error) {
    if (Index(name) >= 0) {
        if (error) { *error = "a parameter named '" + name + "' exists already"; }
        return false;
    }
    if (synced && m_syncedBits + Bits(type) > kSyncBudgetBits) {
        if (error) { *error = "'" + name + "' does not fit the " + std::to_string(kSyncBudgetBits) + "-bit sync budget (" + std::to_string(m_syncedBits) + " used)"; }
        return false;
    }
    m_params.push_back({std::move(name), type, synced, saved, 0});
    if (synced) { m_syncedBits += Bits(type); }
    Set(int(m_params.size()) - 1, initial);
    return true;
}

int AvatarParameters::Index(std::string_view name) const {
    for (std::size_t i = 0; i < m_params.size(); ++i) {
        if (m_params[i].name == name) { return int(i); }
    }
    return -1;
}

bool AvatarParameters::Set(int index, float v) {
    if (index < 0 || std::size_t(index) >= m_params.size()) { return false; }
    AvatarParam& p = m_params[std::size_t(index)];
    if (!std::isfinite(v)) { v = 0; }
    switch (p.type) {
    case AvatarParam::Type::Bool: v = v != 0 ? 1.0f : 0.0f; break;
    case AvatarParam::Type::Int: v = std::clamp(std::round(v), 0.0f, 255.0f); break;
    case AvatarParam::Type::Float: v = std::clamp(v, -1.0f, 1.0f); break;
    }
    if (v != p.value) { p.value = v, ++m_version; }
    return true;
}

bool AvatarParameters::Set(std::string_view name, float v) { return Set(Index(name), v); }

float AvatarParameters::Get(std::string_view name, float fallback) const {
    const int i = Index(name);
    return i < 0 ? fallback : m_params[std::size_t(i)].value;
}

void AvatarParameters::Write(BitWriter& w) const {
    for (const AvatarParam& p : m_params) {
        if (!p.synced) { continue; }
        if (p.type == AvatarParam::Type::Bool) { w.Bool(p.value != 0); }
        else if (p.type == AvatarParam::Type::Int) { w.Bits(std::uint64_t(p.value), 8); }
        else { w.Float(p.value, -1.0f, 1.0f, 8); }
    }
}

bool AvatarParameters::Read(BitReader& r) {
    for (std::size_t i = 0; i < m_params.size(); ++i) {
        const AvatarParam& p = m_params[i];
        if (!p.synced) { continue; }
        float v = 0;
        if (p.type == AvatarParam::Type::Bool) { v = r.Bool() ? 1.0f : 0.0f; }
        else if (p.type == AvatarParam::Type::Int) { v = float(r.Bits(8)); }
        else { v = r.Float(-1.0f, 1.0f, 8); }
        if (!r.Ok()) { return false; }
        Set(int(i), v);
    }
    return true;
}

// ---- snapshots -------------------------------------------------------------------------------------------------

namespace {
constexpr float kRootRange = 1024.0f, kTargetRange = 2.5f, kVelocityRange = 8.0f;
constexpr int kRootBits = 20, kTargetBits = 12, kVelocityBits = 8;

void WriteQuat(BitWriter& w, Quat q) { const float v[4] = {q.x, q.y, q.z, q.w}; w.Quat(v); }
Quat ReadQuat(BitReader& r) {
    float v[4];
    r.Quat(v);
    return Quat{v[0], v[1], v[2], v[3]}.Normalized();
}
void WriteVec(BitWriter& w, Vec3 v, float range, int bits) { w.Float(v.x, -range, range, bits), w.Float(v.y, -range, range, bits), w.Float(v.z, -range, range, bits); }
Vec3 ReadVec(BitReader& r, float range, int bits) {
    const float x = r.Float(-range, range, bits), y = r.Float(-range, range, bits), z = r.Float(-range, range, bits);
    return {x, y, z};
}
Quat SlerpShort(Quat a, Quat b, float t) { return Slerp(a, b, t).Normalized(); }
} // namespace

void WriteSnapshot(BitWriter& w, const AvatarSnapshot& s, const AvatarParameters* params, Vec3 origin) {
    w.Bits(s.tick, 16);
    w.Bits(s.trackingType & 7u, 3);
    WriteVec(w, s.rootPosition - origin, kRootRange, kRootBits);
    WriteQuat(w, s.rootRotation);
    WriteVec(w, s.velocity, kVelocityRange, kVelocityBits);
    for (const AvatarTarget& t : s.targets) {
        w.Bool(t.tracked);
        if (!t.tracked) { continue; }
        WriteVec(w, t.position, kTargetRange, kTargetBits);
        WriteQuat(w, t.rotation);
    }
    const bool withParams = s.hasParameters && params;
    w.Bool(withParams);
    if (withParams) { params->Write(w); }
}

bool ReadSnapshot(BitReader& r, AvatarSnapshot& s, AvatarParameters* params, Vec3 origin) {
    s.tick = std::uint16_t(r.Bits(16));
    s.trackingType = std::uint8_t(r.Bits(3));
    s.rootPosition = ReadVec(r, kRootRange, kRootBits) + origin;
    s.rootRotation = ReadQuat(r);
    s.velocity = ReadVec(r, kVelocityRange, kVelocityBits);
    for (AvatarTarget& t : s.targets) {
        t.tracked = r.Bool();
        if (!t.tracked) { t = {}; continue; }
        t.position = ReadVec(r, kTargetRange, kTargetBits);
        t.rotation = ReadQuat(r);
    }
    s.hasParameters = r.Bool();
    if (s.hasParameters) {
        if (!params) { return false; } // (the block's length is only known from the parameter list)
        if (!params->Read(r)) { return false; }
    }
    return r.Ok();
}

float AvatarSendInterval(float distance, float nearDistance, float midDistance) {
    return distance <= nearDistance ? 0.1f : distance <= midDistance ? 0.2f : 1.0f;
}

// ---- AvatarSnapshotBuffer --------------------------------------------------------------------------------------

void AvatarSnapshotBuffer::Push(const AvatarSnapshot& s, double now) {
    // Unwrap the 16-bit tick against the newest (the signed 16-bit difference: wraps both ways).
    const std::int64_t tick = m_snaps.empty() ? std::int64_t(s.tick) : m_ticks + std::int16_t(std::uint16_t(s.tick - std::uint16_t(m_ticks)));
    const double sender = double(tick) / double(std::max(tickRate, 1.0f));
    for (const Entry& e : m_snaps) {
        if (std::fabs(e.senderTime - sender) < 1e-9) { return; } // duplicate
    }
    if (!m_snaps.empty() && sender < m_snaps.front().senderTime) { return; } // older than anything kept: useless
    const double offset = now - sender;
    // The least-delayed packet sets the clock (it creeps up slowly so one lucky packet does not stick forever); the
    // offset playback uses follows it at no more than a 10% speed change, so a better packet never makes a jump.
    const double applied = AppliedOffset(now);
    if (!m_haveOffset || offset < m_offset) { m_offset = offset; }
    else { m_offset += std::min(offset - m_offset, 0.0005); }
    m_applied = m_haveOffset ? applied : m_offset, m_appliedAt = now, m_haveOffset = true;
    auto at = std::upper_bound(m_snaps.begin(), m_snaps.end(), sender, [](double t, const Entry& e) { return t < e.senderTime; });
    m_snaps.insert(at, {sender, s});
    m_ticks = m_snaps.size() == 1 ? tick : std::max(m_ticks, tick);
    const double keepFrom = m_snaps.back().senderTime - double(delay) * 4.0 - 1.0;
    while (m_snaps.size() > 2 && m_snaps[1].senderTime < keepFrom) { m_snaps.pop_front(); }
}

double AvatarSnapshotBuffer::AppliedOffset(double now) const {
    if (!m_haveOffset) { return m_offset; }
    const double room = 0.1 * std::max(now - m_appliedAt, 0.0);
    return m_applied + std::clamp(m_offset - m_applied, -room, room);
}

bool AvatarSnapshotBuffer::Sample(double now, AvatarSnapshot& out) const {
    if (m_snaps.empty()) { return false; }
    const double t = now - AppliedOffset(now) - double(delay); // sender time to show
    if (t <= m_snaps.front().senderTime || m_snaps.size() == 1) {
        out = t <= m_snaps.front().senderTime ? m_snaps.front().s : m_snaps.back().s;
        if (m_snaps.size() == 1 && t > m_snaps.front().senderTime) { // extrapolate a single snapshot along its velocity
            out.rootPosition = out.rootPosition + out.velocity * float(std::min(t - m_snaps.front().senderTime, double(maxExtrapolate)));
        }
        return true;
    }
    if (t >= m_snaps.back().senderTime) { // past the newest: extrapolate a little, then hold
        out = m_snaps.back().s;
        out.rootPosition = out.rootPosition + out.velocity * float(std::min(t - m_snaps.back().senderTime, double(maxExtrapolate)));
        return true;
    }
    std::size_t i = 1;
    while (m_snaps[i].senderTime < t) { ++i; }
    const Entry& a = m_snaps[i - 1];
    const Entry& b = m_snaps[i];
    const float w = float((t - a.senderTime) / std::max(b.senderTime - a.senderTime, 1e-9));
    out = b.s; // (discrete values - parameters, tracking type - from the newer one)
    out.rootPosition = a.s.rootPosition + (b.s.rootPosition - a.s.rootPosition) * w;
    out.velocity = a.s.velocity + (b.s.velocity - a.s.velocity) * w;
    out.rootRotation = SlerpShort(a.s.rootRotation, b.s.rootRotation, w);
    for (std::size_t k = 0; k < out.targets.size(); ++k) {
        const AvatarTarget& ta = a.s.targets[k];
        const AvatarTarget& tb = b.s.targets[k];
        if (!ta.tracked || !tb.tracked) { continue; } // (just gained / lost tracking: the newer state)
        out.targets[k].position = ta.position + (tb.position - ta.position) * w;
        out.targets[k].rotation = SlerpShort(ta.rotation, tb.rotation, w);
    }
    return true;
}

// ---- OSC -------------------------------------------------------------------------------------------------------

namespace {
void PadTo4(std::vector<std::byte>& out) { while (out.size() & 3) { out.push_back(std::byte{0}); } }
void PutString(std::vector<std::byte>& out, std::string_view s) {
    for (char c : s) { out.push_back(std::byte(c)); }
    out.push_back(std::byte{0});
    PadTo4(out);
}
void PutU32(std::vector<std::byte>& out, std::uint32_t v) {
    for (int i = 3; i >= 0; --i) { out.push_back(std::byte((v >> (i * 8)) & 0xff)); }
}
bool GetString(std::span<const std::byte> p, std::size_t& at, std::string& s) {
    s.clear();
    while (at < p.size() && p[at] != std::byte{0}) { s.push_back(char(p[at++])); }
    if (at >= p.size()) { return false; }
    at = (at + 4) & ~std::size_t(3); // past the NUL, to the next multiple of 4
    return at <= p.size();
}
bool GetU32(std::span<const std::byte> p, std::size_t& at, std::uint32_t& v) {
    if (at + 4 > p.size()) { return false; }
    v = std::uint32_t(p[at]) << 24 | std::uint32_t(p[at + 1]) << 16 | std::uint32_t(p[at + 2]) << 8 | std::uint32_t(p[at + 3]);
    at += 4;
    return true;
}
bool Decode(std::span<const std::byte> p, std::vector<OscMessage>& out, int depth) {
    if (depth > 8 || p.empty() || (p.size() & 3)) { return false; }
    std::size_t at = 0;
    std::string head;
    if (!GetString(p, at, head)) { return false; }
    if (head == "#bundle") {
        std::uint32_t hi, lo; // time tag: ignored (applied on arrival)
        if (!GetU32(p, at, hi) || !GetU32(p, at, lo)) { return false; }
        while (at < p.size()) {
            std::uint32_t size;
            if (!GetU32(p, at, size) || size > p.size() - at) { return false; }
            if (!Decode(p.subspan(at, size), out, depth + 1)) { return false; }
            at += size;
        }
        return true;
    }
    if (head.empty() || head[0] != '/') { return false; }
    OscMessage m;
    m.address = head;
    std::string tags;
    if (at < p.size()) {
        if (!GetString(p, at, tags) || tags.empty() || tags[0] != ',') { return false; }
    }
    for (std::size_t i = 1; i < tags.size(); ++i) {
        switch (tags[i]) {
        case 'i': { std::uint32_t v; if (!GetU32(p, at, v)) { return false; } m.args.emplace_back(std::int32_t(v)); break; }
        case 'f': { std::uint32_t v; if (!GetU32(p, at, v)) { return false; } float f; std::memcpy(&f, &v, 4); m.args.emplace_back(f); break; }
        case 's': { std::string s; if (!GetString(p, at, s)) { return false; } m.args.emplace_back(std::move(s)); break; }
        case 'T': m.args.emplace_back(true); break;
        case 'F': m.args.emplace_back(false); break;
        case 'N': case 'I': break; // nil / impulse: no data
        default: return false;     // (blobs, doubles, ...: not used for avatar parameters)
        }
    }
    out.push_back(std::move(m));
    return true;
}
} // namespace

std::vector<std::byte> EncodeOsc(const OscMessage& m) {
    std::vector<std::byte> out;
    PutString(out, m.address);
    std::string tags = ",";
    for (const OscMessage::Arg& a : m.args) {
        if (std::holds_alternative<std::int32_t>(a)) { tags += 'i'; }
        else if (std::holds_alternative<float>(a)) { tags += 'f'; }
        else if (std::holds_alternative<std::string>(a)) { tags += 's'; }
        else { tags += std::get<bool>(a) ? 'T' : 'F'; }
    }
    PutString(out, tags);
    for (const OscMessage::Arg& a : m.args) {
        if (const auto* i = std::get_if<std::int32_t>(&a)) { PutU32(out, std::uint32_t(*i)); }
        else if (const auto* f = std::get_if<float>(&a)) { std::uint32_t v; std::memcpy(&v, f, 4); PutU32(out, v); }
        else if (const auto* s = std::get_if<std::string>(&a)) { PutString(out, *s); }
    }
    return out;
}

bool DecodeOsc(std::span<const std::byte> packet, std::vector<OscMessage>& out) {
    const std::size_t before = out.size();
    if (Decode(packet, out, 0)) { return true; }
    out.resize(before);
    return false;
}

} // namespace macro::net
