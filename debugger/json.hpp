#pragma once

#include <cstdint>
#include <type_traits>
#include <initializer_list>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace polylua::debugger
{
class JsonParseError final : public std::runtime_error
{
public:
    JsonParseError(std::string message, std::size_t offset);
    [[nodiscard]] std::size_t offset() const noexcept;

private:
    std::size_t offset_;
};

class Json final
{
public:
    using Array = std::vector<Json>;
    using Object = std::map<std::string, Json, std::less<>>;
    using Storage = std::variant<std::nullptr_t, bool, std::int64_t, std::uint64_t,
                                 double, std::string, Array, Object>;

    Json() noexcept;
    Json(std::nullptr_t) noexcept;
    Json(bool value) noexcept;
    template <typename T>
        requires (std::is_integral_v<T> && std::is_signed_v<T> &&
                  !std::is_same_v<std::remove_cv_t<T>, bool>)
    Json(T value) noexcept : value_(static_cast<std::int64_t>(value)) {}

    template <typename T>
        requires (std::is_integral_v<T> && std::is_unsigned_v<T> &&
                  !std::is_same_v<std::remove_cv_t<T>, bool>)
    Json(T value) noexcept : value_(static_cast<std::uint64_t>(value)) {}
    Json(float value) noexcept;
    Json(double value) noexcept;
    Json(const char* value);
    Json(std::string value);
    Json(std::string_view value);
    Json(Array value);
    Json(Object value);

    [[nodiscard]] static Json array();
    [[nodiscard]] static Json object();
    [[nodiscard]] static Json object(
        std::initializer_list<std::pair<std::string, Json>> values);
    [[nodiscard]] static Json parse(std::string_view text,
                                    std::size_t maximum_depth = 128);

    [[nodiscard]] bool is_null() const noexcept;
    [[nodiscard]] bool is_bool() const noexcept;
    [[nodiscard]] bool is_integer() const noexcept;
    [[nodiscard]] bool is_number() const noexcept;
    [[nodiscard]] bool is_string() const noexcept;
    [[nodiscard]] bool is_array() const noexcept;
    [[nodiscard]] bool is_object() const noexcept;

    [[nodiscard]] bool as_bool() const;
    [[nodiscard]] std::int64_t as_int64() const;
    [[nodiscard]] std::uint64_t as_uint64() const;
    [[nodiscard]] double as_number() const;
    [[nodiscard]] const std::string& as_string() const;
    [[nodiscard]] std::string& as_string();
    [[nodiscard]] const Array& as_array() const;
    [[nodiscard]] Array& as_array();
    [[nodiscard]] const Object& as_object() const;
    [[nodiscard]] Object& as_object();

    [[nodiscard]] bool contains(std::string_view key) const;
    [[nodiscard]] const Json* find(std::string_view key) const noexcept;
    [[nodiscard]] Json* find(std::string_view key) noexcept;
    [[nodiscard]] const Json& at(std::string_view key) const;
    [[nodiscard]] Json& at(std::string_view key);
    Json& operator[](std::string_view key);

    [[nodiscard]] std::string dump() const;
    [[nodiscard]] const Storage& storage() const noexcept;

private:
    Storage value_;
};
} // namespace polylua::debugger
