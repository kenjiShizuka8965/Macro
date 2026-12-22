// GGUF reader / writer (Gguf.hpp).
#include "macro/core/Gguf.hpp"

#include <algorithm>
#include <cstring>
#include <type_traits>

namespace macro {

namespace {

struct TypeInfo { GgmlType t; const char* name; std::uint32_t elements, bytes; };
constexpr TypeInfo kTypes[] = {
    {GgmlType::F32, "f32", 1, 4}, {GgmlType::F16, "f16", 1, 2}, {GgmlType::BF16, "bf16", 1, 2}, {GgmlType::F64, "f64", 1, 8},
    {GgmlType::I8, "i8", 1, 1}, {GgmlType::I16, "i16", 1, 2}, {GgmlType::I32, "i32", 1, 4}, {GgmlType::I64, "i64", 1, 8},
    {GgmlType::Q4_0, "q4_0", 32, 18}, {GgmlType::Q4_1, "q4_1", 32, 20}, {GgmlType::Q5_0, "q5_0", 32, 22}, {GgmlType::Q5_1, "q5_1", 32, 24},
    {GgmlType::Q8_0, "q8_0", 32, 34}, {GgmlType::Q8_1, "q8_1", 32, 36}, {GgmlType::Q2_K, "q2_K", 256, 84}, {GgmlType::Q3_K, "q3_K", 256, 110},
    {GgmlType::Q4_K, "q4_K", 256, 144}, {GgmlType::Q5_K, "q5_K", 256, 176}, {GgmlType::Q6_K, "q6_K", 256, 210}, {GgmlType::Q8_K, "q8_K", 256, 292},
    {GgmlType::IQ2_XXS, "iq2_xxs", 256, 66}, {GgmlType::IQ2_XS, "iq2_xs", 256, 74}, {GgmlType::IQ3_XXS, "iq3_xxs", 256, 98},
    {GgmlType::IQ1_S, "iq1_s", 256, 50}, {GgmlType::IQ4_NL, "iq4_nl", 32, 18}, {GgmlType::IQ3_S, "iq3_s", 256, 110},
    {GgmlType::IQ2_S, "iq2_s", 256, 82}, {GgmlType::IQ4_XS, "iq4_xs", 256, 136}, {GgmlType::IQ1_M, "iq1_m", 256, 56},
    {GgmlType::TQ1_0, "tq1_0", 256, 54}, {GgmlType::TQ2_0, "tq2_0", 256, 66}, {GgmlType::MXFP4, "mxfp4", 32, 17}, {GgmlType::NVFP4, "nvfp4", 64, 36},
};
const TypeInfo* Info(GgmlType t) {
    for (const TypeInfo& i : kTypes) { if (i.t == t) { return &i; } }
    return nullptr;
}

/// A bounds-checked little-endian cursor.
struct Reader {
    std::span<const std::uint8_t> b;
    std::size_t at = 0;
    bool ok = true;
    template <class T> T Get() {
        T v{};
        if (!ok || b.size() - at < sizeof(T) || at > b.size()) { ok = false; return v; }
        std::memcpy(&v, b.data() + at, sizeof(T)); // (GGUF is little-endian; so is every platform the engine runs on)
        at += sizeof(T);
        return v;
    }
    std::string String() {
        const std::uint64_t n = Get<std::uint64_t>();
        if (!ok || n > b.size() - at) { ok = false; return {}; }
        std::string s(reinterpret_cast<const char*>(b.data() + at), std::size_t(n));
        at += std::size_t(n);
        return s;
    }
};

enum : std::uint32_t { kU8, kI8, kU16, kI16, kU32, kI32, kF32, kBool, kString, kArray, kU64, kI64, kF64 };

bool Scalar(Reader& r, std::uint32_t type, std::variant<std::uint64_t, std::int64_t, double, bool, std::string>& out) {
    switch (type) {
        case kU8: out = std::uint64_t(r.Get<std::uint8_t>()); break;
        case kI8: out = std::int64_t(r.Get<std::int8_t>()); break;
        case kU16: out = std::uint64_t(r.Get<std::uint16_t>()); break;
        case kI16: out = std::int64_t(r.Get<std::int16_t>()); break;
        case kU32: out = std::uint64_t(r.Get<std::uint32_t>()); break;
        case kI32: out = std::int64_t(r.Get<std::int32_t>()); break;
        case kF32: out = double(r.Get<float>()); break;
        case kBool: out = r.Get<std::uint8_t>() != 0; break;
        case kString: out = r.String(); break;
        case kU64: out = r.Get<std::uint64_t>(); break;
        case kI64: out = r.Get<std::int64_t>(); break;
        case kF64: out = r.Get<double>(); break;
        default: return false;
    }
    return r.ok;
}

bool Fail(std::string* error, std::string message) {
    if (error) { *error = std::move(message); }
    return false;
}

} // namespace

const char* GgmlTypeName(GgmlType t) { const TypeInfo* i = Info(t); return i ? i->name : "unknown"; }
std::uint32_t GgmlBlockElements(GgmlType t) { const TypeInfo* i = Info(t); return i ? i->elements : 0; }
std::uint32_t GgmlBlockBytes(GgmlType t) { const TypeInfo* i = Info(t); return i ? i->bytes : 0; }

std::uint64_t GgufTensor::Elements() const {
    std::uint64_t n = 1;
    for (std::uint64_t d : dims) { n *= d; }
    return n;
}

const GgufTensor* GgufFile::Find(std::string_view name) const {
    for (const GgufTensor& t : tensors) { if (t.name == name) { return &t; } }
    return nullptr;
}
const GgufValue* GgufFile::Value(std::string_view key) const {
    for (const auto& [k, v] : metadata) { if (k == key) { return &v; } }
    return nullptr;
}
std::string GgufFile::String(std::string_view key) const {
    const GgufValue* v = Value(key);
    return v && std::holds_alternative<std::string>(*v) ? std::get<std::string>(*v) : std::string();
}
std::uint64_t GgufFile::Unsigned(std::string_view key, std::uint64_t fallback) const {
    const GgufValue* v = Value(key);
    if (!v) { return fallback; }
    if (const auto* u = std::get_if<std::uint64_t>(v)) { return *u; }
    if (const auto* i = std::get_if<std::int64_t>(v); i && *i >= 0) { return std::uint64_t(*i); }
    return fallback;
}

bool ParseGguf(std::span<const std::uint8_t> bytes, GgufFile& out, std::string* error) {
    out = {};
    Reader r{bytes};
    if (bytes.size() < 4 || std::memcmp(bytes.data(), "GGUF", 4) != 0) { return Fail(error, "not a GGUF file (no GGUF magic)"); }
    r.at = 4;
    out.version = r.Get<std::uint32_t>();
    if (out.version < 2 || out.version > 3) { return Fail(error, "unsupported GGUF version " + std::to_string(out.version)); }
    const std::uint64_t tensorCount = r.Get<std::uint64_t>(), kvCount = r.Get<std::uint64_t>();
    if (!r.ok || tensorCount > bytes.size() || kvCount > bytes.size()) { return Fail(error, "truncated or corrupt GGUF header"); }
    for (std::uint64_t i = 0; i < kvCount; ++i) {
        std::string key = r.String();
        const std::uint32_t type = r.Get<std::uint32_t>();
        if (!r.ok) { return Fail(error, "truncated GGUF metadata"); }
        if (type == kArray) {
            const std::uint32_t elem = r.Get<std::uint32_t>();
            const std::uint64_t n = r.Get<std::uint64_t>();
            if (!r.ok || n > bytes.size() || elem == kArray) { return Fail(error, "bad GGUF array in '" + key + "'"); }
            GgufArray a;
            a.reserve(std::size_t(std::min<std::uint64_t>(n, 1u << 20)));
            for (std::uint64_t j = 0; j < n; ++j) {
                std::variant<std::uint64_t, std::int64_t, double, bool, std::string> v;
                if (!Scalar(r, elem, v)) { return Fail(error, "bad GGUF array element in '" + key + "'"); }
                a.push_back(std::move(v));
            }
            out.metadata.emplace_back(std::move(key), std::move(a));
        } else {
            std::variant<std::uint64_t, std::int64_t, double, bool, std::string> v;
            if (!Scalar(r, type, v)) { return Fail(error, "bad GGUF value type " + std::to_string(type) + " for '" + key + "'"); }
            GgufValue gv;
            std::visit([&](auto&& x) { gv = std::move(x); }, v);
            out.metadata.emplace_back(std::move(key), std::move(gv));
        }
    }
    out.alignment = std::uint32_t(out.Unsigned("general.alignment", 32));
    if (out.alignment == 0 || (out.alignment & (out.alignment - 1)) != 0) { return Fail(error, "GGUF alignment is not a power of two"); }
    for (std::uint64_t i = 0; i < tensorCount; ++i) {
        GgufTensor t;
        t.name = r.String();
        const std::uint32_t dims = r.Get<std::uint32_t>();
        if (!r.ok || dims > 8) { return Fail(error, "bad GGUF tensor info"); }
        for (std::uint32_t d = 0; d < dims; ++d) { t.dims.push_back(r.Get<std::uint64_t>()); }
        t.type = GgmlType(r.Get<std::uint32_t>());
        t.offset = r.Get<std::uint64_t>();
        if (!r.ok) { return Fail(error, "truncated GGUF tensor table"); }
        out.tensors.push_back(std::move(t));
    }
    const std::uint64_t dataStart = (std::uint64_t(r.at) + out.alignment - 1) / out.alignment * out.alignment;
    for (GgufTensor& t : out.tensors) {
        const TypeInfo* info = Info(t.type);
        if (!info) { return Fail(error, "tensor '" + t.name + "' has an unknown ggml type " + std::to_string(std::uint32_t(t.type))); }
        const std::uint64_t elements = t.Elements();
        if (elements % info->elements != 0) { return Fail(error, "tensor '" + t.name + "' is not a whole number of blocks"); }
        const std::uint64_t size = elements / info->elements * info->bytes;
        if (dataStart > bytes.size() || t.offset > bytes.size() - dataStart || size > bytes.size() - dataStart - t.offset) {
            return Fail(error, "tensor '" + t.name + "' runs past the end of the file");
        }
        t.data = bytes.subspan(std::size_t(dataStart + t.offset), std::size_t(size));
    }
    return true;
}

std::vector<std::uint8_t> WriteGguf(const std::vector<std::pair<std::string, GgufValue>>& metadata, std::span<const GgufWriteTensor> tensors, std::uint32_t alignment) {
    std::vector<std::uint8_t> o;
    auto put = [&](const void* p, std::size_t n) { o.insert(o.end(), static_cast<const std::uint8_t*>(p), static_cast<const std::uint8_t*>(p) + n); };
    auto u32 = [&](std::uint32_t v) { put(&v, 4); };
    auto u64 = [&](std::uint64_t v) { put(&v, 8); };
    auto str = [&](const std::string& s) { u64(s.size()), put(s.data(), s.size()); };
    auto scalar = [&](const auto& v) {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, std::uint64_t>) { u32(kU64), u64(v); }
        else if constexpr (std::is_same_v<T, std::int64_t>) { u32(kI64), u64(std::uint64_t(v)); }
        else if constexpr (std::is_same_v<T, double>) { u32(kF64), put(&v, 8); }
        else if constexpr (std::is_same_v<T, bool>) { u32(kBool); const std::uint8_t b = v ? 1 : 0; put(&b, 1); }
        else if constexpr (std::is_same_v<T, std::string>) { u32(kString), str(v); }
    };
    put("GGUF", 4), u32(3), u64(tensors.size());
    const bool needAlign = alignment != 32;
    u64(metadata.size() + (needAlign ? 1 : 0));
    if (needAlign) { str("general.alignment"), u32(kU32), u32(alignment); }
    for (const auto& [k, v] : metadata) {
        str(k);
        if (const auto* a = std::get_if<GgufArray>(&v)) {
            u32(kArray);
            std::uint32_t elem = kString;
            if (!a->empty()) { elem = std::visit([](const auto& x) -> std::uint32_t {
                using T = std::decay_t<decltype(x)>;
                return std::is_same_v<T, std::uint64_t> ? kU64 : std::is_same_v<T, std::int64_t> ? kI64 : std::is_same_v<T, double> ? kF64 : std::is_same_v<T, bool> ? kBool : kString;
            }, (*a)[0]); }
            u32(elem), u64(a->size());
            for (const auto& x : *a) {
                std::visit([&](const auto& y) {
                    using T = std::decay_t<decltype(y)>;
                    if constexpr (std::is_same_v<T, std::string>) { str(y); }
                    else if constexpr (std::is_same_v<T, bool>) { const std::uint8_t b = y ? 1 : 0; put(&b, 1); }
                    else { put(&y, 8); }
                }, x);
            }
        } else {
            std::visit([&](const auto& x) { if constexpr (!std::is_same_v<std::decay_t<decltype(x)>, GgufArray>) { scalar(x); } }, v);
        }
    }
    std::uint64_t offset = 0;
    std::vector<std::uint64_t> offsets;
    for (const GgufWriteTensor& t : tensors) {
        str(t.name), u32(std::uint32_t(t.dims.size()));
        for (std::uint64_t d : t.dims) { u64(d); }
        u32(std::uint32_t(t.type)), u64(offset);
        offsets.push_back(offset);
        offset += (t.data.size() + alignment - 1) / alignment * alignment;
    }
    o.resize((o.size() + alignment - 1) / alignment * alignment, 0);
    const std::size_t base = o.size();
    for (std::size_t i = 0; i < tensors.size(); ++i) {
        o.resize(base + std::size_t(offsets[i]), 0);
        put(tensors[i].data.data(), tensors[i].data.size());
    }
    return o;
}

} // namespace macro
