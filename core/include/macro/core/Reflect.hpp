#pragma once
// Reflection for components: their fields by name, type and offset, so tools (the editor's inspector, scene files,
// undo, the network inspector) can read and write any registered component without knowing its C++ type.
//
//   struct Health { float current = 100, max = 100; bool invulnerable = false; };
//   MACRO_REFLECT(Health, current, max, invulnerable)        // at namespace scope, in one .cpp (or a header)
//
//   const reflect::TypeInfo* t = reflect::Registry::Get().Find("Health");
//   for (const reflect::Field& f : t->fields) { ... f.name, f.type, f.offset ... }
//   Json j = reflect::ToJson(*t, &health);                   // {"current": 100, "max": 100, "invulnerable": false}
//   reflect::FromJson(*t, j, &health);                       // missing fields keep their values (old files load)
//
// Supported field types: bool, int32, uint32, int64, uint64, float, double, Vec2, Vec3, Vec4, Quat, Color, Entity,
// std::array<char, N> (fixed text), and other reflected structs (nested). Components are trivially copyable, so a
// component's whole value is its bytes (snapshots for undo, play-in-editor and prefabs are memcpy).
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include "macro/core/Ecs.hpp"
#include "macro/core/Json.hpp"
#include "macro/core/Math.hpp"
#include "macro/core/Math3D.hpp"

namespace macro::reflect {

enum class FieldType : std::uint8_t { Bool, I32, U32, I64, U64, F32, F64, Vec2, Vec3, Vec4, Quat, Color, Entity, Text, Struct };

struct TypeInfo;

struct Field {
    std::string_view name;
    FieldType type;
    std::size_t offset;
    std::size_t size;
    const TypeInfo* nested = nullptr;  ///< FieldType::Struct
};

struct TypeInfo {
    std::string_view name;
    TypeId id = 0;
    std::size_t size = 0, alignment = 1;
    std::vector<Field> fields;
    bool component = false;                              ///< usable as an ECS component (Add / Get by id)
    void* (*emplace)(World&, Entity) = nullptr;          ///< adds (default) / returns the component's bytes
    const void* defaults = nullptr;                      ///< a default-constructed value
    const Field* FindField(std::string_view field) const {
        for (const Field& f : fields) { if (f.name == field) { return &f; } }
        return nullptr;
    }
};

class Registry {
public:
    static Registry& Get();
    void Add(TypeInfo info);
    const TypeInfo* Find(std::string_view name) const;
    const TypeInfo* Find(TypeId id) const;
    const std::vector<std::unique_ptr<TypeInfo>>& All() const { return m_types; }
private:
    std::vector<std::unique_ptr<TypeInfo>> m_types;
};

Json ToJson(const TypeInfo& type, const void* value);
/// Fields present in `json` are read (with type checks); others keep their current value. False if `json` is not
/// an object.
bool FromJson(const TypeInfo& type, const Json& json, void* value);
/// One field as text and back (inspector / console): "1.5", "1 2 3", "true".
std::string FieldToString(const Field& f, const void* object);
bool FieldFromString(const Field& f, std::string_view text, void* object);

// ---- registration machinery ----------------------------------------------------------------------------------
template <typename T> struct FieldTypeOf;
template <> struct FieldTypeOf<bool> { static constexpr FieldType value = FieldType::Bool; };
template <> struct FieldTypeOf<std::int32_t> { static constexpr FieldType value = FieldType::I32; };
template <> struct FieldTypeOf<std::uint32_t> { static constexpr FieldType value = FieldType::U32; };
template <> struct FieldTypeOf<std::int64_t> { static constexpr FieldType value = FieldType::I64; };
template <> struct FieldTypeOf<std::uint64_t> { static constexpr FieldType value = FieldType::U64; };
template <> struct FieldTypeOf<float> { static constexpr FieldType value = FieldType::F32; };
template <> struct FieldTypeOf<double> { static constexpr FieldType value = FieldType::F64; };
template <> struct FieldTypeOf<Vec2> { static constexpr FieldType value = FieldType::Vec2; };
template <> struct FieldTypeOf<Vec3> { static constexpr FieldType value = FieldType::Vec3; };
template <> struct FieldTypeOf<Vec4> { static constexpr FieldType value = FieldType::Vec4; };
template <> struct FieldTypeOf<Quat> { static constexpr FieldType value = FieldType::Quat; };
template <> struct FieldTypeOf<Color> { static constexpr FieldType value = FieldType::Color; };
template <> struct FieldTypeOf<Entity> { static constexpr FieldType value = FieldType::Entity; };
template <std::size_t N> struct FieldTypeOf<std::array<char, N>> { static constexpr FieldType value = FieldType::Text; };

template <typename T> const TypeInfo* NestedInfo();  // defined by MACRO_REFLECT for reflected structs
template <typename F> constexpr bool kIsBuiltin = requires { FieldTypeOf<F>::value; };

template <typename F> Field MakeField(std::string_view name, std::size_t offset) {
    if constexpr (kIsBuiltin<F>) { return Field{name, FieldTypeOf<F>::value, offset, sizeof(F), nullptr}; }
    else { return Field{name, FieldType::Struct, offset, sizeof(F), NestedInfo<F>()}; }
}

template <typename T> TypeInfo MakeType(std::string_view name, std::vector<Field> fields) {
    TypeInfo t;
    t.name = name, t.id = TypeIdOf<T>(), t.size = sizeof(T), t.alignment = alignof(T), t.fields = std::move(fields);
    static const T defaults{};
    t.defaults = &defaults;
    if constexpr (Component<T>) {
        t.component = true;
        t.emplace = [](World& w, Entity e) -> void* {
            if (T* existing = w.Get<T>(e)) { return existing; }
            return &w.Add<T>(e);
        };
    }
    return t;
}

} // namespace macro::reflect

// MACRO_REFLECT(Type, field, field, ...): up to 24 fields.
#define MACRO_REFLECT_FIELD(T, f) ::macro::reflect::MakeField<decltype(T::f)>(#f, offsetof(T, f))
#define MACRO_REFLECT_EXPAND(x) x
#define MACRO_REFLECT_F1(T, a) MACRO_REFLECT_FIELD(T, a)
#define MACRO_REFLECT_F2(T, a, ...) MACRO_REFLECT_FIELD(T, a), MACRO_REFLECT_EXPAND(MACRO_REFLECT_F1(T, __VA_ARGS__))
#define MACRO_REFLECT_F3(T, a, ...) MACRO_REFLECT_FIELD(T, a), MACRO_REFLECT_EXPAND(MACRO_REFLECT_F2(T, __VA_ARGS__))
#define MACRO_REFLECT_F4(T, a, ...) MACRO_REFLECT_FIELD(T, a), MACRO_REFLECT_EXPAND(MACRO_REFLECT_F3(T, __VA_ARGS__))
#define MACRO_REFLECT_F5(T, a, ...) MACRO_REFLECT_FIELD(T, a), MACRO_REFLECT_EXPAND(MACRO_REFLECT_F4(T, __VA_ARGS__))
#define MACRO_REFLECT_F6(T, a, ...) MACRO_REFLECT_FIELD(T, a), MACRO_REFLECT_EXPAND(MACRO_REFLECT_F5(T, __VA_ARGS__))
#define MACRO_REFLECT_F7(T, a, ...) MACRO_REFLECT_FIELD(T, a), MACRO_REFLECT_EXPAND(MACRO_REFLECT_F6(T, __VA_ARGS__))
#define MACRO_REFLECT_F8(T, a, ...) MACRO_REFLECT_FIELD(T, a), MACRO_REFLECT_EXPAND(MACRO_REFLECT_F7(T, __VA_ARGS__))
#define MACRO_REFLECT_F9(T, a, ...) MACRO_REFLECT_FIELD(T, a), MACRO_REFLECT_EXPAND(MACRO_REFLECT_F8(T, __VA_ARGS__))
#define MACRO_REFLECT_F10(T, a, ...) MACRO_REFLECT_FIELD(T, a), MACRO_REFLECT_EXPAND(MACRO_REFLECT_F9(T, __VA_ARGS__))
#define MACRO_REFLECT_F11(T, a, ...) MACRO_REFLECT_FIELD(T, a), MACRO_REFLECT_EXPAND(MACRO_REFLECT_F10(T, __VA_ARGS__))
#define MACRO_REFLECT_F12(T, a, ...) MACRO_REFLECT_FIELD(T, a), MACRO_REFLECT_EXPAND(MACRO_REFLECT_F11(T, __VA_ARGS__))
#define MACRO_REFLECT_F13(T, a, ...) MACRO_REFLECT_FIELD(T, a), MACRO_REFLECT_EXPAND(MACRO_REFLECT_F12(T, __VA_ARGS__))
#define MACRO_REFLECT_F14(T, a, ...) MACRO_REFLECT_FIELD(T, a), MACRO_REFLECT_EXPAND(MACRO_REFLECT_F13(T, __VA_ARGS__))
#define MACRO_REFLECT_F15(T, a, ...) MACRO_REFLECT_FIELD(T, a), MACRO_REFLECT_EXPAND(MACRO_REFLECT_F14(T, __VA_ARGS__))
#define MACRO_REFLECT_F16(T, a, ...) MACRO_REFLECT_FIELD(T, a), MACRO_REFLECT_EXPAND(MACRO_REFLECT_F15(T, __VA_ARGS__))
#define MACRO_REFLECT_F17(T, a, ...) MACRO_REFLECT_FIELD(T, a), MACRO_REFLECT_EXPAND(MACRO_REFLECT_F16(T, __VA_ARGS__))
#define MACRO_REFLECT_F18(T, a, ...) MACRO_REFLECT_FIELD(T, a), MACRO_REFLECT_EXPAND(MACRO_REFLECT_F17(T, __VA_ARGS__))
#define MACRO_REFLECT_F19(T, a, ...) MACRO_REFLECT_FIELD(T, a), MACRO_REFLECT_EXPAND(MACRO_REFLECT_F18(T, __VA_ARGS__))
#define MACRO_REFLECT_F20(T, a, ...) MACRO_REFLECT_FIELD(T, a), MACRO_REFLECT_EXPAND(MACRO_REFLECT_F19(T, __VA_ARGS__))
#define MACRO_REFLECT_F21(T, a, ...) MACRO_REFLECT_FIELD(T, a), MACRO_REFLECT_EXPAND(MACRO_REFLECT_F20(T, __VA_ARGS__))
#define MACRO_REFLECT_F22(T, a, ...) MACRO_REFLECT_FIELD(T, a), MACRO_REFLECT_EXPAND(MACRO_REFLECT_F21(T, __VA_ARGS__))
#define MACRO_REFLECT_F23(T, a, ...) MACRO_REFLECT_FIELD(T, a), MACRO_REFLECT_EXPAND(MACRO_REFLECT_F22(T, __VA_ARGS__))
#define MACRO_REFLECT_F24(T, a, ...) MACRO_REFLECT_FIELD(T, a), MACRO_REFLECT_EXPAND(MACRO_REFLECT_F23(T, __VA_ARGS__))
#define MACRO_REFLECT_COUNT(...) MACRO_REFLECT_EXPAND(MACRO_REFLECT_COUNT_(__VA_ARGS__, 24, 23, 22, 21, 20, 19, 18, 17, 16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1))
#define MACRO_REFLECT_COUNT_(_1, _2, _3, _4, _5, _6, _7, _8, _9, _10, _11, _12, _13, _14, _15, _16, _17, _18, _19, _20, _21, _22, _23, _24, N, ...) N
#define MACRO_REFLECT_CAT(a, b) MACRO_REFLECT_CAT_(a, b)
#define MACRO_REFLECT_CAT_(a, b) a##b
#define MACRO_REFLECT_FIELDS(T, ...) MACRO_REFLECT_EXPAND(MACRO_REFLECT_CAT(MACRO_REFLECT_F, MACRO_REFLECT_COUNT(__VA_ARGS__))(T, __VA_ARGS__))

/// Registers `T` (namespace-qualified names work: MACRO_REFLECT(game::Health, hp)). Its TypeInfo name is the text
/// given, without the namespace ("Health").
#define MACRO_REFLECT(T, ...)                                                                                       \
    template <> inline const ::macro::reflect::TypeInfo* ::macro::reflect::NestedInfo<T>() {                        \
        static const ::macro::reflect::TypeInfo* info = [] {                                                        \
            std::string_view n = #T;                                                                                \
            if (const auto c = n.rfind(':'); c != std::string_view::npos) { n = n.substr(c + 1); }                 \
            ::macro::reflect::Registry::Get().Add(::macro::reflect::MakeType<T>(n, {MACRO_REFLECT_FIELDS(T, __VA_ARGS__)})); \
            return ::macro::reflect::Registry::Get().Find(::macro::TypeIdOf<T>());                                 \
        }();                                                                                                        \
        return info;                                                                                                \
    }                                                                                                               \
    namespace macro::reflect::detail {                                                                              \
    [[maybe_unused]] static const ::macro::reflect::TypeInfo* MACRO_REFLECT_CAT(kRegistered, __COUNTER__) = ::macro::reflect::NestedInfo<T>(); /* (static, not inline: an unreferenced inline variable can be dropped with its initialiser) */ \
    }

/// The TypeInfo of a reflected type (registers it on first use). Needs MACRO_REFLECT(T) in the same translation
/// unit (or an included header); elsewhere use Registry::Get().Find(TypeIdOf<T>()) - the engine's own components
/// (Transform, Transform3D, Name, Parent) are registered in core and found that way.
#define MACRO_TYPEINFO(T) ::macro::reflect::NestedInfo<T>()
