#include "json.hpp"

#include <charconv>
#include <cmath>
#include <limits>
#include <optional>
#include <sstream>
#include <system_error>
#include <type_traits>
#include <utility>

namespace polylua::debugger
{
namespace
{
[[nodiscard]] std::string make_parse_error(std::string_view message, std::size_t offset)
{
    std::ostringstream stream;
    stream << "JSON parse error at byte " << offset << ": " << message;
    return stream.str();
}

[[nodiscard]] bool is_json_whitespace(char value) noexcept
{
    return value == ' ' || value == '\t' || value == '\n' || value == '\r';
}

[[nodiscard]] std::optional<std::size_t> find_invalid_utf8(std::string_view text) noexcept
{
    std::size_t index = 0;
    while (index < text.size())
    {
        const auto first = static_cast<unsigned char>(text[index]);
        if (first <= 0x7FU)
        {
            ++index;
            continue;
        }

        std::size_t continuation_count = 0;
        unsigned char second_min = 0x80U;
        unsigned char second_max = 0xBFU;
        if (first >= 0xC2U && first <= 0xDFU)
        {
            continuation_count = 1;
        }
        else if (first >= 0xE0U && first <= 0xEFU)
        {
            continuation_count = 2;
            if (first == 0xE0U) second_min = 0xA0U;
            if (first == 0xEDU) second_max = 0x9FU;
        }
        else if (first >= 0xF0U && first <= 0xF4U)
        {
            continuation_count = 3;
            if (first == 0xF0U) second_min = 0x90U;
            if (first == 0xF4U) second_max = 0x8FU;
        }
        else
        {
            return index;
        }

        if (text.size() - index <= continuation_count)
            return index;

        const auto second = static_cast<unsigned char>(text[index + 1]);
        if (second < second_min || second > second_max)
            return index + 1;

        for (std::size_t offset = 2; offset <= continuation_count; ++offset)
        {
            const auto continuation = static_cast<unsigned char>(text[index + offset]);
            if (continuation < 0x80U || continuation > 0xBFU)
                return index + offset;
        }
        index += continuation_count + 1;
    }
    return std::nullopt;
}

void append_utf8(std::string& output, std::uint32_t code_point)
{
    if (code_point <= 0x7FU)
    {
        output.push_back(static_cast<char>(code_point));
    }
    else if (code_point <= 0x7FFU)
    {
        output.push_back(static_cast<char>(0xC0U | (code_point >> 6U)));
        output.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
    }
    else if (code_point <= 0xFFFFU)
    {
        output.push_back(static_cast<char>(0xE0U | (code_point >> 12U)));
        output.push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
        output.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
    }
    else
    {
        output.push_back(static_cast<char>(0xF0U | (code_point >> 18U)));
        output.push_back(static_cast<char>(0x80U | ((code_point >> 12U) & 0x3FU)));
        output.push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
        output.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
    }
}

class Parser final
{
public:
    Parser(std::string_view text, std::size_t maximum_depth)
        : text_(text), maximum_depth_(maximum_depth)
    {
    }

    [[nodiscard]] Json parse()
    {
        skip_whitespace();
        Json value = parse_value(0);
        skip_whitespace();
        if (position_ != text_.size())
            fail("unexpected characters after the JSON value");
        return value;
    }

private:
    [[noreturn]] void fail(std::string_view message) const
    {
        throw JsonParseError(std::string(message), position_);
    }

    [[nodiscard]] char peek() const noexcept
    {
        return position_ < text_.size() ? text_[position_] : '\0';
    }

    [[nodiscard]] char consume()
    {
        if (position_ >= text_.size())
            fail("unexpected end of input");
        return text_[position_++];
    }

    void skip_whitespace() noexcept
    {
        while (position_ < text_.size() && is_json_whitespace(text_[position_]))
            ++position_;
    }

    void expect(char expected)
    {
        if (consume() != expected)
            fail("unexpected character");
    }

    [[nodiscard]] Json parse_value(std::size_t depth)
    {
        if (depth > maximum_depth_)
            fail("maximum nesting depth exceeded");

        skip_whitespace();
        switch (peek())
        {
        case 'n':
            parse_literal("null");
            return Json(nullptr);
        case 't':
            parse_literal("true");
            return Json(true);
        case 'f':
            parse_literal("false");
            return Json(false);
        case '"':
            return Json(parse_string());
        case '[':
            return parse_array(depth + 1);
        case '{':
            return parse_object(depth + 1);
        default:
            if (peek() == '-' || (peek() >= '0' && peek() <= '9'))
                return parse_number();
            fail("expected a JSON value");
        }
    }

    void parse_literal(std::string_view literal)
    {
        if (text_.substr(position_, literal.size()) != literal)
            fail("invalid literal");
        position_ += literal.size();
    }

    [[nodiscard]] std::uint16_t parse_hex_quad()
    {
        if (text_.size() - position_ < 4)
            fail("incomplete Unicode escape");

        std::uint16_t value = 0;
        for (int index = 0; index < 4; ++index)
        {
            const char digit = consume();
            value = static_cast<std::uint16_t>(value << 4U);
            if (digit >= '0' && digit <= '9')
                value = static_cast<std::uint16_t>(value | (digit - '0'));
            else if (digit >= 'a' && digit <= 'f')
                value = static_cast<std::uint16_t>(value | (digit - 'a' + 10));
            else if (digit >= 'A' && digit <= 'F')
                value = static_cast<std::uint16_t>(value | (digit - 'A' + 10));
            else
                fail("invalid hexadecimal digit in Unicode escape");
        }
        return value;
    }

    [[nodiscard]] std::string parse_string()
    {
        expect('"');
        std::string output;
        while (true)
        {
            const char value = consume();
            if (value == '"')
                return output;
            if (static_cast<unsigned char>(value) < 0x20U)
                fail("unescaped control character in string");
            if (value != '\\')
            {
                output.push_back(value);
                continue;
            }

            switch (consume())
            {
            case '"': output.push_back('"'); break;
            case '\\': output.push_back('\\'); break;
            case '/': output.push_back('/'); break;
            case 'b': output.push_back('\b'); break;
            case 'f': output.push_back('\f'); break;
            case 'n': output.push_back('\n'); break;
            case 'r': output.push_back('\r'); break;
            case 't': output.push_back('\t'); break;
            case 'u':
            {
                std::uint32_t code_point = parse_hex_quad();
                if (code_point >= 0xD800U && code_point <= 0xDBFFU)
                {
                    if (consume() != '\\' || consume() != 'u')
                        fail("high surrogate must be followed by a low surrogate");
                    const std::uint32_t low = parse_hex_quad();
                    if (low < 0xDC00U || low > 0xDFFFU)
                        fail("invalid low surrogate");
                    code_point = 0x10000U + ((code_point - 0xD800U) << 10U) +
                                 (low - 0xDC00U);
                }
                else if (code_point >= 0xDC00U && code_point <= 0xDFFFU)
                {
                    fail("unexpected low surrogate");
                }
                append_utf8(output, code_point);
                break;
            }
            default:
                fail("invalid string escape");
            }
        }
    }

    [[nodiscard]] Json parse_array(std::size_t depth)
    {
        expect('[');
        Json::Array values;
        skip_whitespace();
        if (peek() == ']')
        {
            ++position_;
            return Json(std::move(values));
        }

        while (true)
        {
            values.push_back(parse_value(depth));
            skip_whitespace();
            const char separator = consume();
            if (separator == ']')
                break;
            if (separator != ',')
                fail("expected ',' or ']' in array");
            skip_whitespace();
        }
        return Json(std::move(values));
    }

    [[nodiscard]] Json parse_object(std::size_t depth)
    {
        expect('{');
        Json::Object values;
        skip_whitespace();
        if (peek() == '}')
        {
            ++position_;
            return Json(std::move(values));
        }

        while (true)
        {
            if (peek() != '"')
                fail("object keys must be strings");
            std::string key = parse_string();
            skip_whitespace();
            expect(':');
            skip_whitespace();
            Json value = parse_value(depth);
            if (!values.emplace(std::move(key), std::move(value)).second)
                fail("duplicate object key");
            skip_whitespace();
            const char separator = consume();
            if (separator == '}')
                break;
            if (separator != ',')
                fail("expected ',' or '}' in object");
            skip_whitespace();
        }
        return Json(std::move(values));
    }

    [[nodiscard]] Json parse_number()
    {
        const std::size_t start = position_;
        if (peek() == '-')
            ++position_;

        if (peek() == '0')
        {
            ++position_;
            if (peek() >= '0' && peek() <= '9')
                fail("leading zero in number");
        }
        else
        {
            if (peek() < '1' || peek() > '9')
                fail("invalid number");
            while (peek() >= '0' && peek() <= '9')
                ++position_;
        }

        bool integral = true;
        if (peek() == '.')
        {
            integral = false;
            ++position_;
            if (peek() < '0' || peek() > '9')
                fail("fraction requires at least one digit");
            while (peek() >= '0' && peek() <= '9')
                ++position_;
        }
        if (peek() == 'e' || peek() == 'E')
        {
            integral = false;
            ++position_;
            if (peek() == '+' || peek() == '-')
                ++position_;
            if (peek() < '0' || peek() > '9')
                fail("exponent requires at least one digit");
            while (peek() >= '0' && peek() <= '9')
                ++position_;
        }

        const std::string_view token = text_.substr(start, position_ - start);
        if (integral)
        {
            if (token.front() == '-')
            {
                std::int64_t value = 0;
                const auto result = std::from_chars(token.data(), token.data() + token.size(), value);
                if (result.ec == std::errc{} && result.ptr == token.data() + token.size())
                    return Json(value);
            }
            else
            {
                std::uint64_t value = 0;
                const auto result = std::from_chars(token.data(), token.data() + token.size(), value);
                if (result.ec == std::errc{} && result.ptr == token.data() + token.size())
                    return Json(value);
            }
        }

        double value = 0.0;
        const auto result = std::from_chars(token.data(), token.data() + token.size(), value,
                                            std::chars_format::general);
        if (result.ec != std::errc{} || result.ptr != token.data() + token.size() ||
            !std::isfinite(value))
            fail("number is outside the supported range");
        return Json(value);
    }

    std::string_view text_;
    std::size_t position_ = 0;
    std::size_t maximum_depth_;
};

void append_escaped_string(std::string& output, std::string_view value)
{
    if (find_invalid_utf8(value).has_value())
        throw std::runtime_error("JSON string is not valid UTF-8");
    static constexpr char hexadecimal[] = "0123456789abcdef";
    output.push_back('"');
    for (const unsigned char character : value)
    {
        switch (character)
        {
        case '"': output += "\\\""; break;
        case '\\': output += "\\\\"; break;
        case '\b': output += "\\b"; break;
        case '\f': output += "\\f"; break;
        case '\n': output += "\\n"; break;
        case '\r': output += "\\r"; break;
        case '\t': output += "\\t"; break;
        default:
            if (character < 0x20U)
            {
                output += "\\u00";
                output.push_back(hexadecimal[(character >> 4U) & 0x0FU]);
                output.push_back(hexadecimal[character & 0x0FU]);
            }
            else
            {
                output.push_back(static_cast<char>(character));
            }
        }
    }
    output.push_back('"');
}

void append_json(std::string& output, const Json& value)
{
    if (value.is_null())
    {
        output += "null";
    }
    else if (value.is_bool())
    {
        output += value.as_bool() ? "true" : "false";
    }
    else if (std::holds_alternative<std::int64_t>(value.storage()))
    {
        char buffer[32];
        const std::int64_t number = value.as_int64();
        const auto result = std::to_chars(buffer, buffer + sizeof(buffer), number);
        output.append(buffer, result.ptr);
    }
    else if (std::holds_alternative<std::uint64_t>(value.storage()))
    {
        char buffer[32];
        const std::uint64_t number = value.as_uint64();
        const auto result = std::to_chars(buffer, buffer + sizeof(buffer), number);
        output.append(buffer, result.ptr);
    }
    else if (std::holds_alternative<double>(value.storage()))
    {
        const double number = value.as_number();
        if (!std::isfinite(number))
            throw std::runtime_error("JSON cannot represent non-finite numbers");
        char buffer[64];
        const auto result = std::to_chars(buffer, buffer + sizeof(buffer), number,
                                          std::chars_format::general);
        if (result.ec != std::errc{})
            throw std::runtime_error("failed to serialize JSON number");
        output.append(buffer, result.ptr);
    }
    else if (value.is_string())
    {
        append_escaped_string(output, value.as_string());
    }
    else if (value.is_array())
    {
        output.push_back('[');
        bool first = true;
        for (const Json& item : value.as_array())
        {
            if (!first)
                output.push_back(',');
            first = false;
            append_json(output, item);
        }
        output.push_back(']');
    }
    else
    {
        output.push_back('{');
        bool first = true;
        for (const auto& [key, item] : value.as_object())
        {
            if (!first)
                output.push_back(',');
            first = false;
            append_escaped_string(output, key);
            output.push_back(':');
            append_json(output, item);
        }
        output.push_back('}');
    }
}
} // namespace

JsonParseError::JsonParseError(std::string message, std::size_t offset)
    : std::runtime_error(make_parse_error(message, offset)), offset_(offset)
{
}

std::size_t JsonParseError::offset() const noexcept
{
    return offset_;
}

Json::Json() noexcept : value_(nullptr) {}
Json::Json(std::nullptr_t) noexcept : value_(nullptr) {}
Json::Json(bool value) noexcept : value_(value) {}
Json::Json(float value) noexcept : value_(static_cast<double>(value)) {}
Json::Json(double value) noexcept : value_(value) {}
Json::Json(const char* value) : value_(std::string(value == nullptr ? "" : value)) {}
Json::Json(std::string value) : value_(std::move(value)) {}
Json::Json(std::string_view value) : value_(std::string(value)) {}
Json::Json(Array value) : value_(std::move(value)) {}
Json::Json(Object value) : value_(std::move(value)) {}

Json Json::array() { return Json(Array{}); }
Json Json::object() { return Json(Object{}); }

Json Json::object(std::initializer_list<std::pair<std::string, Json>> values)
{
    Object object_value;
    for (const auto& [key, value] : values)
        object_value.insert_or_assign(key, value);
    return Json(std::move(object_value));
}

Json Json::parse(std::string_view text, std::size_t maximum_depth)
{
    if (const auto invalid_offset = find_invalid_utf8(text); invalid_offset.has_value())
        throw JsonParseError("input is not valid UTF-8", *invalid_offset);
    return Parser(text, maximum_depth).parse();
}

bool Json::is_null() const noexcept { return std::holds_alternative<std::nullptr_t>(value_); }
bool Json::is_bool() const noexcept { return std::holds_alternative<bool>(value_); }
bool Json::is_integer() const noexcept
{
    return std::holds_alternative<std::int64_t>(value_) ||
           std::holds_alternative<std::uint64_t>(value_);
}
bool Json::is_number() const noexcept
{
    return is_integer() || std::holds_alternative<double>(value_);
}
bool Json::is_string() const noexcept { return std::holds_alternative<std::string>(value_); }
bool Json::is_array() const noexcept { return std::holds_alternative<Array>(value_); }
bool Json::is_object() const noexcept { return std::holds_alternative<Object>(value_); }

bool Json::as_bool() const
{
    if (const bool* value = std::get_if<bool>(&value_)) return *value;
    throw std::logic_error("JSON value is not a boolean");
}

std::int64_t Json::as_int64() const
{
    if (const auto* value = std::get_if<std::int64_t>(&value_)) return *value;
    if (const auto* value = std::get_if<std::uint64_t>(&value_))
    {
        if (*value <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
            return static_cast<std::int64_t>(*value);
    }
    throw std::logic_error("JSON value is not a signed 64-bit integer");
}

std::uint64_t Json::as_uint64() const
{
    if (const auto* value = std::get_if<std::uint64_t>(&value_)) return *value;
    if (const auto* value = std::get_if<std::int64_t>(&value_))
    {
        if (*value >= 0) return static_cast<std::uint64_t>(*value);
    }
    throw std::logic_error("JSON value is not an unsigned 64-bit integer");
}

double Json::as_number() const
{
    if (const auto* value = std::get_if<double>(&value_)) return *value;
    if (const auto* value = std::get_if<std::int64_t>(&value_)) return static_cast<double>(*value);
    if (const auto* value = std::get_if<std::uint64_t>(&value_)) return static_cast<double>(*value);
    throw std::logic_error("JSON value is not a number");
}

const std::string& Json::as_string() const
{
    if (const auto* value = std::get_if<std::string>(&value_)) return *value;
    throw std::logic_error("JSON value is not a string");
}

std::string& Json::as_string()
{
    if (auto* value = std::get_if<std::string>(&value_)) return *value;
    throw std::logic_error("JSON value is not a string");
}

const Json::Array& Json::as_array() const
{
    if (const auto* value = std::get_if<Array>(&value_)) return *value;
    throw std::logic_error("JSON value is not an array");
}

Json::Array& Json::as_array()
{
    if (auto* value = std::get_if<Array>(&value_)) return *value;
    throw std::logic_error("JSON value is not an array");
}

const Json::Object& Json::as_object() const
{
    if (const auto* value = std::get_if<Object>(&value_)) return *value;
    throw std::logic_error("JSON value is not an object");
}

Json::Object& Json::as_object()
{
    if (auto* value = std::get_if<Object>(&value_)) return *value;
    throw std::logic_error("JSON value is not an object");
}

bool Json::contains(std::string_view key) const
{
    return is_object() && as_object().find(key) != as_object().end();
}

const Json* Json::find(std::string_view key) const noexcept
{
    const auto* object_value = std::get_if<Object>(&value_);
    if (object_value == nullptr) return nullptr;
    const auto iterator = object_value->find(key);
    return iterator == object_value->end() ? nullptr : &iterator->second;
}

Json* Json::find(std::string_view key) noexcept
{
    auto* object_value = std::get_if<Object>(&value_);
    if (object_value == nullptr) return nullptr;
    const auto iterator = object_value->find(key);
    return iterator == object_value->end() ? nullptr : &iterator->second;
}

const Json& Json::at(std::string_view key) const
{
    const Json* value = find(key);
    if (value == nullptr) throw std::out_of_range("JSON object key not found");
    return *value;
}

Json& Json::at(std::string_view key)
{
    Json* value = find(key);
    if (value == nullptr) throw std::out_of_range("JSON object key not found");
    return *value;
}

Json& Json::operator[](std::string_view key)
{
    return as_object()[std::string(key)];
}

std::string Json::dump() const
{
    std::string output;
    append_json(output, *this);
    return output;
}

const Json::Storage& Json::storage() const noexcept
{
    return value_;
}
} // namespace polylua::debugger
