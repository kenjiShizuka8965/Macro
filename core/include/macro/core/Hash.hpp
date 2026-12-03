#pragma once
// Stable compile-time hashing and type identifiers.
// TypeId is derived from the *name* of a type, so the engine host and a hot-reloaded game DLL
// always agree on the id of e.g. `turbo::Car`, regardless of load order or static counters.
#include <cstdint>
#include <string_view>

namespace macro {

constexpr std::uint64_t Fnv1a64(std::string_view text) noexcept {
    std::uint64_t hash = 0xcbf29ce484222325ull;
    for (char c : text) {
        hash ^= static_cast<std::uint8_t>(c);
        hash *= 0x100000001b3ull;
    }
    return hash;
}

using TypeId = std::uint64_t;

namespace detail {
template <typename T>
constexpr std::string_view RawTypeName() noexcept {
#if defined(_MSC_VER) && !defined(__clang__)
    return __FUNCSIG__;
#else
    return __PRETTY_FUNCTION__;
#endif
}
} // namespace detail

/// Human-readable (compiler-specific but stable) name of T.
template <typename T>
constexpr std::string_view TypeName() noexcept {
    constexpr std::string_view raw = detail::RawTypeName<T>();
#if defined(_MSC_VER) && !defined(__clang__)
    constexpr std::string_view prefix = "RawTypeName<";
    constexpr std::string_view suffix = ">(void)";
#else
    constexpr std::string_view prefix = "T = ";
    constexpr std::string_view suffix = "]";
#endif
    constexpr auto start = raw.find(prefix) + prefix.size();
    constexpr auto end = raw.rfind(suffix);
    return raw.substr(start, end - start);
}

template <typename T>
constexpr TypeId TypeIdOf() noexcept { return Fnv1a64(TypeName<T>()); }

/// Hashed string identifier, usable as a compile-time constant (`"jump"_id`).
struct NameId {
    std::uint64_t value = 0;
    constexpr bool operator==(const NameId&) const noexcept = default;
};

namespace literals {
consteval NameId operator""_id(const char* text, std::size_t size) { return NameId{Fnv1a64({text, size})}; }
} // namespace literals

} // namespace macro

template <>
struct std::hash<macro::NameId> {
    std::size_t operator()(macro::NameId id) const noexcept { return static_cast<std::size_t>(id.value); }
};
