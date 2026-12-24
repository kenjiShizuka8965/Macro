#include "macro/core/Reflect.hpp"
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include "macro/core/Components.hpp"

namespace macro::reflect {

Registry& Registry::Get() {
    static Registry r;
    return r;
}

void Registry::Add(TypeInfo info) {
    for (auto& t : m_types) {
        if (t->id == info.id) { *t = std::move(info); return; } // (re-registration: last wins)
    }
    m_types.push_back(std::make_unique<TypeInfo>(std::move(info)));
}

const TypeInfo* Registry::Find(std::string_view name) const {
    for (const auto& t : m_types) { if (t->name == name) { return t.get(); } }
    return nullptr;
}

const TypeInfo* Registry::Find(TypeId id) const {
    for (const auto& t : m_types) { if (t->id == id) { return t.get(); } }
    return nullptr;
}

namespace {
template <typename T> T Load(const void* p) { T v; std::memcpy(&v, p, sizeof(T)); return v; }
template <typename T> void Store(void* p, T v) { std::memcpy(p, &v, sizeof(T)); }
int Floats(FieldType t) {
    switch (t) {
    case FieldType::Vec2: return 2;
    case FieldType::Vec3: return 3;
    case FieldType::Vec4: case FieldType::Quat: case FieldType::Color: return 4;
    default: return 0;
    }
}
} // namespace

Json ToJson(const TypeInfo& type, const void* value) {
    std::vector<Json::Member> members;
    const auto* base = static_cast<const std::uint8_t*>(value);
    for (const Field& f : type.fields) {
        const void* p = base + f.offset;
        Json j;
        switch (f.type) {
        case FieldType::Bool: j = Json::MakeBool(Load<bool>(p)); break;
        case FieldType::I32: j = Json::MakeNumber(Load<std::int32_t>(p)); break;
        case FieldType::U32: j = Json::MakeNumber(Load<std::uint32_t>(p)); break;
        case FieldType::I64: j = Json::MakeNumber(double(Load<std::int64_t>(p))); break;
        case FieldType::U64: j = Json::MakeNumber(double(Load<std::uint64_t>(p))); break;
        case FieldType::F32: j = Json::MakeNumber(Load<float>(p)); break;
        case FieldType::F64: j = Json::MakeNumber(Load<double>(p)); break;
        case FieldType::Vec2: case FieldType::Vec3: case FieldType::Vec4: case FieldType::Quat: case FieldType::Color: {
            std::vector<Json> items;
            for (int k = 0; k < Floats(f.type); ++k) { items.push_back(Json::MakeNumber(Load<float>(static_cast<const float*>(p) + k))); }
            j = Json::MakeArray(std::move(items));
            break;
        }
        case FieldType::Entity: j = Json::MakeNumber(double(Load<Entity>(p).Packed())); break; // (scene files remap these)
        case FieldType::Text: {
            const char* s = static_cast<const char*>(p);
            j = Json::MakeString(std::string(s, strnlen(s, f.size)));
            break;
        }
        case FieldType::Struct: j = f.nested ? ToJson(*f.nested, p) : Json(); break;
        }
        members.emplace_back(std::string(f.name), std::move(j));
    }
    return Json::MakeObject(std::move(members));
}

bool FromJson(const TypeInfo& type, const Json& json, void* value) {
    if (!json.IsObject()) { return false; }
    auto* base = static_cast<std::uint8_t*>(value);
    for (const Field& f : type.fields) {
        if (!json.Has(f.name)) { continue; }
        const Json& j = json[f.name];
        void* p = base + f.offset;
        switch (f.type) {
        case FieldType::Bool: if (j.IsBool()) { Store(p, j.Bool()); } break;
        case FieldType::I32: if (j.IsNumber()) { Store(p, std::int32_t(j.Int())); } break;
        case FieldType::U32: if (j.IsNumber()) { Store(p, std::uint32_t(std::min<double>(std::max(j.Number(), 0.0), 4294967295.0))); } break;
        case FieldType::I64: if (j.IsNumber()) { Store(p, std::int64_t(j.Number())); } break;
        case FieldType::U64: if (j.IsNumber()) { Store(p, std::uint64_t(std::max(j.Number(), 0.0))); } break;
        case FieldType::F32: if (j.IsNumber()) { Store(p, j.Float()); } break;
        case FieldType::F64: if (j.IsNumber()) { Store(p, j.Number()); } break;
        case FieldType::Vec2: case FieldType::Vec3: case FieldType::Vec4: case FieldType::Quat: case FieldType::Color:
            for (int k = 0; k < Floats(f.type) && std::size_t(k) < j.Size(); ++k) {
                if (j[std::size_t(k)].IsNumber()) { Store(static_cast<float*>(p) + k, j[std::size_t(k)].Float()); }
            }
            break;
        case FieldType::Entity: if (j.IsNumber()) { Store(p, Entity::FromPacked(std::uint64_t(j.Number()))); } break;
        case FieldType::Text:
            if (j.IsString()) {
                char* s = static_cast<char*>(p);
                std::memset(s, 0, f.size);
                std::memcpy(s, j.String().data(), std::min(j.String().size(), f.size - 1));
            }
            break;
        case FieldType::Struct: if (f.nested) { FromJson(*f.nested, j, p); } break;
        }
    }
    return true;
}

std::string FieldToString(const Field& f, const void* object) {
    const void* p = static_cast<const std::uint8_t*>(object) + f.offset;
    char buf[160];
    switch (f.type) {
    case FieldType::Bool: return Load<bool>(p) ? "true" : "false";
    case FieldType::I32: return std::to_string(Load<std::int32_t>(p));
    case FieldType::U32: return std::to_string(Load<std::uint32_t>(p));
    case FieldType::I64: return std::to_string(Load<std::int64_t>(p));
    case FieldType::U64: return std::to_string(Load<std::uint64_t>(p));
    case FieldType::F32: std::snprintf(buf, sizeof buf, "%g", double(Load<float>(p))); return buf;
    case FieldType::F64: std::snprintf(buf, sizeof buf, "%.17g", Load<double>(p)); return buf;
    case FieldType::Vec2: case FieldType::Vec3: case FieldType::Vec4: case FieldType::Quat: case FieldType::Color: {
        std::string s;
        for (int k = 0; k < Floats(f.type); ++k) {
            std::snprintf(buf, sizeof buf, "%s%g", k ? " " : "", double(Load<float>(static_cast<const float*>(p) + k)));
            s += buf;
        }
        return s;
    }
    case FieldType::Entity: { const Entity e = Load<Entity>(p); std::snprintf(buf, sizeof buf, "%u:%u", e.index, e.generation); return buf; }
    case FieldType::Text: { const char* s = static_cast<const char*>(p); return std::string(s, strnlen(s, f.size)); }
    case FieldType::Struct: return f.nested ? ToJson(*f.nested, p).Dump() : std::string();
    }
    return {};
}

bool FieldFromString(const Field& f, std::string_view text, void* object) {
    void* p = static_cast<std::uint8_t*>(object) + f.offset;
    const std::string t(text);
    char* end = nullptr;
    switch (f.type) {
    case FieldType::Bool:
        if (t == "true" || t == "1") { Store(p, true); return true; }
        if (t == "false" || t == "0") { Store(p, false); return true; }
        return false;
    case FieldType::I32: { const long v = std::strtol(t.c_str(), &end, 10); if (end == t.c_str()) { return false; } Store(p, std::int32_t(v)); return true; }
    case FieldType::U32: { const unsigned long v = std::strtoul(t.c_str(), &end, 10); if (end == t.c_str()) { return false; } Store(p, std::uint32_t(v)); return true; }
    case FieldType::I64: { const long long v = std::strtoll(t.c_str(), &end, 10); if (end == t.c_str()) { return false; } Store(p, std::int64_t(v)); return true; }
    case FieldType::U64: { const unsigned long long v = std::strtoull(t.c_str(), &end, 10); if (end == t.c_str()) { return false; } Store(p, std::uint64_t(v)); return true; }
    case FieldType::F32: { const float v = std::strtof(t.c_str(), &end); if (end == t.c_str()) { return false; } Store(p, v); return true; }
    case FieldType::F64: { const double v = std::strtod(t.c_str(), &end); if (end == t.c_str()) { return false; } Store(p, v); return true; }
    case FieldType::Vec2: case FieldType::Vec3: case FieldType::Vec4: case FieldType::Quat: case FieldType::Color: {
        float v[4];
        const char* c = t.c_str();
        for (int k = 0; k < Floats(f.type); ++k) {
            v[k] = std::strtof(c, &end);
            if (end == c) { return false; }
            c = end;
        }
        std::memcpy(p, v, sizeof(float) * std::size_t(Floats(f.type)));
        return true;
    }
    case FieldType::Text: {
        char* s = static_cast<char*>(p);
        std::memset(s, 0, f.size);
        std::memcpy(s, t.data(), std::min(t.size(), f.size - 1));
        return true;
    }
    default: return false;
    }
}

} // namespace macro::reflect

// The engine's own components (Components.hpp)
MACRO_REFLECT(macro::Transform2D, position, rotation, scale)
MACRO_REFLECT(macro::Transform, local)
MACRO_REFLECT(macro::Parent, entity)
MACRO_REFLECT(macro::Name, text)
MACRO_REFLECT(macro::Transform3D, position, rotation, scale)
