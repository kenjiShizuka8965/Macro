#pragma once
// A small JSON reader (RFC 8259) for data files: glTF, recordings, tool output. A tree of values; lookups never
// throw - a missing key or a wrong type gives a null value, so reads chain safely:
//
//   std::string error;
//   const Json doc = Json::Parse(text, &error);
//   const double fov = doc["cameras"][0]["perspective"]["yfov"].Number(0.8);
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace macro {

class Json {
public:
    enum class Type : std::uint8_t { Null, Bool, Number, String, Array, Object };
    using Member = std::pair<std::string, Json>;

    Json() noexcept;
    Json(const Json& other);
    Json& operator=(const Json& other);
    Json(Json&&) noexcept;
    Json& operator=(Json&&) noexcept;
    ~Json();
    /// Parses a whole document. On a syntax error returns null and sets `error` ("line 3, column 7: ...").
    static Json Parse(std::string_view text, std::string* error = nullptr);

    Type GetType() const noexcept { return m_type; }
    bool IsNull() const noexcept { return m_type == Type::Null; }
    bool IsBool() const noexcept { return m_type == Type::Bool; }
    bool IsNumber() const noexcept { return m_type == Type::Number; }
    bool IsString() const noexcept { return m_type == Type::String; }
    bool IsArray() const noexcept { return m_type == Type::Array; }
    bool IsObject() const noexcept { return m_type == Type::Object; }

    bool Bool(bool fallback = false) const noexcept { return m_type == Type::Bool ? m_number != 0.0 : fallback; }
    double Number(double fallback = 0.0) const noexcept { return m_type == Type::Number ? m_number : fallback; }
    /// The number truncated to int, clamped to int's range (no undefined conversions on hostile files).
    int Int(int fallback = 0) const noexcept {
        if (m_type != Type::Number || m_number != m_number) { return fallback; }
        return m_number <= -2147483648.0 ? -2147483647 - 1 : m_number >= 2147483647.0 ? 2147483647 : static_cast<int>(m_number);
    }
    /// The number as a float, clamped to float's finite range.
    float Float(float fallback = 0.0f) const noexcept {
        if (m_type != Type::Number || m_number != m_number) { return fallback; }
        return m_number > 3.4e38 ? 3.4e38f : m_number < -3.4e38 ? -3.4e38f : static_cast<float>(m_number);
    }
    /// A count / offset: the number truncated, clamped to 0 .. 2^53 (fallback when absent).
    std::size_t Unsigned(std::size_t fallback = 0) const noexcept {
        if (m_type != Type::Number || !(m_number >= 0)) { return m_type == Type::Number ? 0 : fallback; }
        return m_number >= 9007199254740992.0 ? std::size_t(9007199254740992ull) : static_cast<std::size_t>(m_number);
    }
    const std::string& String() const noexcept;
    std::string_view String(std::string_view fallback) const noexcept { return m_type == Type::String ? std::string_view(m_string) : fallback; }

    /// Elements of an array or members of an object (0 otherwise).
    std::size_t Size() const noexcept;
    const Json& operator[](std::size_t index) const noexcept;
    const Json& operator[](std::string_view key) const noexcept;
    bool Has(std::string_view key) const noexcept;
    const std::vector<Json>& Items() const noexcept;     ///< array elements (empty otherwise)
    const std::vector<Member>& Members() const noexcept; ///< object members in file order (empty otherwise)

    /// Compact text (numbers with up to 17 significant digits).
    std::string Dump() const;

    static Json MakeNumber(double v) { Json j; j.m_type = Type::Number, j.m_number = v; return j; }
    static Json MakeString(std::string v) { Json j; j.m_type = Type::String, j.m_string = std::move(v); return j; }
    static Json MakeBool(bool v) { Json j; j.m_type = Type::Bool, j.m_number = v ? 1.0 : 0.0; return j; }
    static Json MakeArray(std::vector<Json> items = {});
    static Json MakeObject(std::vector<Member> members = {});

private:
    friend class JsonParser;
    // 56 bytes a node (was 104: every node carried a string and two vectors): numbers and bools share m_number;
    // arrays and objects keep their elements in one box, allocated only for them.
    struct Children;
    Type m_type = Type::Null;
    double m_number = 0.0;
    std::string m_string;
    std::unique_ptr<Children> m_children;
    Children& Box();
};

} // namespace macro
