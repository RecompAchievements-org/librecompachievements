#include "json.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <limits>

namespace rca::json {
namespace {

// Appends `code_point` (already validated) to `out` as UTF-8.
void append_utf8(std::string& out, std::uint32_t code_point) {
    if (code_point < 0x80) {
        out += static_cast<char>(code_point);
    } else if (code_point < 0x800) {
        out += static_cast<char>(0xC0U | (code_point >> 6U));
        out += static_cast<char>(0x80U | (code_point & 0x3FU));
    } else if (code_point < 0x10000) {
        out += static_cast<char>(0xE0U | (code_point >> 12U));
        out += static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU));
        out += static_cast<char>(0x80U | (code_point & 0x3FU));
    } else {
        out += static_cast<char>(0xF0U | (code_point >> 18U));
        out += static_cast<char>(0x80U | ((code_point >> 12U) & 0x3FU));
        out += static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU));
        out += static_cast<char>(0x80U | (code_point & 0x3FU));
    }
}

/** Length of the valid UTF-8 sequence starting `text`, or 0 if it isn't one. Refuses overlong
 *  forms, surrogates, and code points above U+10FFFF (RFC 3629).
**/
std::size_t utf8_sequence_length(std::string_view text) {
    const auto byte = [&](std::size_t i) { return static_cast<std::uint8_t>(text[i]); };
    const std::uint8_t first = byte(0);
    if (first < 0x80) {
        return 1;
    }
    std::size_t length = 0;
    std::uint32_t code_point = 0;
    if ((first & 0xE0U) == 0xC0U) {
        length = 2;
        code_point = first & 0x1FU;
    } else if ((first & 0xF0U) == 0xE0U) {
        length = 3;
        code_point = first & 0x0FU;
    } else if ((first & 0xF8U) == 0xF0U) {
        length = 4;
        code_point = first & 0x07U;
    } else {
        return 0;
    }
    if (text.size() < length) {
        return 0;
    }
    for (std::size_t i = 1; i < length; ++i) {
        if ((byte(i) & 0xC0U) != 0x80U) {
            return 0;
        }
        code_point = (code_point << 6U) | (byte(i) & 0x3FU);
    }
    constexpr std::array<std::uint32_t, 5> kMinimum = {0, 0, 0x80, 0x800, 0x10000};
    if (code_point < kMinimum[length] || code_point > 0x10FFFF ||
        (code_point >= 0xD800 && code_point <= 0xDFFF)) {
        return 0;
    }
    return length;
}

class Parser {
  public:
    explicit Parser(std::string_view text) : text_(text) {}

    std::optional<Value> document() {
        std::optional<Value> value = parse_value(0);
        skip_whitespace();
        if (!value || position_ != text_.size()) {
            return std::nullopt;
        }
        return value;
    }

  private:
    std::string_view text_;
    std::size_t position_ = 0;

    [[nodiscard]] bool at_end() const {
        return position_ >= text_.size();
    }
    [[nodiscard]] char peek() const {
        return text_[position_];
    }

    void skip_whitespace() {
        while (!at_end() && (peek() == ' ' || peek() == '\t' || peek() == '\n' || peek() == '\r')) {
            ++position_;
        }
    }

    bool consume(std::string_view literal) {
        if (text_.substr(position_, literal.size()) != literal) {
            return false;
        }
        position_ += literal.size();
        return true;
    }

    // NOLINTNEXTLINE(misc-no-recursion): nesting is capped at kMaxDepth.
    std::optional<Value> parse_value(std::size_t depth) {
        skip_whitespace();
        if (at_end()) {
            return std::nullopt;
        }
        switch (peek()) {
        case 'n':
            return consume("null") ? std::optional<Value>(Value()) : std::nullopt;
        case 't':
            return consume("true") ? std::optional<Value>(Value(true)) : std::nullopt;
        case 'f':
            return consume("false") ? std::optional<Value>(Value(false)) : std::nullopt;
        case '"': {
            std::optional<std::string> text = parse_string();
            return text ? std::optional<Value>(Value(std::move(*text))) : std::nullopt;
        }
        case '[':
            return depth < kMaxDepth ? parse_array(depth + 1) : std::nullopt;
        case '{':
            return depth < kMaxDepth ? parse_object(depth + 1) : std::nullopt;
        default:
            return parse_number();
        }
    }

    // NOLINTNEXTLINE(misc-no-recursion): nesting is capped at kMaxDepth.
    std::optional<Value> parse_array(std::size_t depth) {
        ++position_; // '['
        Value array = Value::array();
        skip_whitespace();
        if (!at_end() && peek() == ']') {
            ++position_;
            return array;
        }
        for (;;) {
            std::optional<Value> item = parse_value(depth);
            if (!item) {
                return std::nullopt;
            }
            array.push(std::move(*item));
            skip_whitespace();
            if (at_end()) {
                return std::nullopt;
            }
            if (peek() == ']') {
                ++position_;
                return array;
            }
            if (peek() != ',') {
                return std::nullopt;
            }
            ++position_;
        }
    }

    // NOLINTNEXTLINE(misc-no-recursion): nesting is capped at kMaxDepth.
    std::optional<Value> parse_object(std::size_t depth) {
        ++position_; // '{'
        Value object = Value::object();
        skip_whitespace();
        if (!at_end() && peek() == '}') {
            ++position_;
            return object;
        }
        for (;;) {
            skip_whitespace();
            if (at_end() || peek() != '"') {
                return std::nullopt;
            }
            std::optional<std::string> key = parse_string();
            skip_whitespace();
            if (!key || at_end() || peek() != ':') {
                return std::nullopt;
            }
            ++position_;
            std::optional<Value> value = parse_value(depth);
            if (!value) {
                return std::nullopt;
            }
            object.set(std::move(*key), std::move(*value));
            skip_whitespace();
            if (at_end()) {
                return std::nullopt;
            }
            if (peek() == '}') {
                ++position_;
                return object;
            }
            if (peek() != ',') {
                return std::nullopt;
            }
            ++position_;
        }
    }

    std::optional<std::uint32_t> parse_hex4() {
        if (text_.size() - position_ < 4) {
            return std::nullopt;
        }
        std::uint32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            const char digit = text_[position_++];
            value <<= 4U;
            if (digit >= '0' && digit <= '9') {
                value |= static_cast<std::uint32_t>(digit - '0');
            } else if (digit >= 'a' && digit <= 'f') {
                value |= static_cast<std::uint32_t>(digit - 'a' + 10);
            } else if (digit >= 'A' && digit <= 'F') {
                value |= static_cast<std::uint32_t>(digit - 'A' + 10);
            } else {
                return std::nullopt;
            }
        }
        return value;
    }

    std::optional<std::string> parse_string() {
        ++position_; // '"'
        std::string out;
        while (!at_end()) {
            const char character = peek();
            if (character == '"') {
                ++position_;
                return out;
            }
            const bool ok = character == '\\' ? parse_escape(out) : parse_raw_character(out);
            if (!ok) {
                return std::nullopt;
            }
        }
        return std::nullopt; // Unterminated.
    }

    // One unescaped character: any valid UTF-8 sequence except control characters.
    bool parse_raw_character(std::string& out) {
        if (static_cast<std::uint8_t>(peek()) < 0x20) {
            return false; // Control characters must be escaped.
        }
        const std::size_t length = utf8_sequence_length(text_.substr(position_));
        if (length == 0) {
            return false;
        }
        out.append(text_.substr(position_, length));
        position_ += length;
        return true;
    }

    // One escape sequence, starting at the backslash.
    bool parse_escape(std::string& out) {
        ++position_; // '\'
        if (at_end()) {
            return false;
        }
        const char kind = text_[position_++];
        if (kind == 'u') {
            return parse_unicode_escape(out);
        }
        constexpr std::string_view kEscaped = "\"\\/bfnrt";
        constexpr std::string_view kMeaning = "\"\\/\b\f\n\r\t";
        const std::size_t index = kEscaped.find(kind);
        if (index == std::string_view::npos) {
            return false;
        }
        out += kMeaning[index];
        return true;
    }

    // The XXXX after "\u", with a following "\uXXXX" low surrogate when the first is a high one.
    bool parse_unicode_escape(std::string& out) {
        const std::optional<std::uint32_t> unit = parse_hex4();
        if (!unit || (*unit >= 0xDC00 && *unit <= 0xDFFF)) {
            return false; // Malformed, or a lone low surrogate.
        }
        std::uint32_t code_point = *unit;
        if (code_point >= 0xD800 && code_point <= 0xDBFF) {
            if (!consume("\\u")) {
                return false;
            }
            const std::optional<std::uint32_t> low = parse_hex4();
            if (!low || *low < 0xDC00 || *low > 0xDFFF) {
                return false;
            }
            code_point = 0x10000 + ((code_point - 0xD800) << 10U) + (*low - 0xDC00);
        }
        append_utf8(out, code_point);
        return true;
    }

    static bool is_digit(char character) {
        return character >= '0' && character <= '9';
    }

    // The first 19 significant digits of a number, and the power of ten they're scaled by.
    struct Digits {
        std::uint64_t mantissa = 0;
        int exponent = 0;
        bool exact = true; // False once a non-zero digit had to be dropped.

        void add(char digit, bool fractional) {
            constexpr std::uint64_t kLimit = 1000000000000000000ULL; // 10^18
            if (mantissa < kLimit) {
                mantissa = (mantissa * 10U) + static_cast<std::uint64_t>(digit - '0');
                exponent -= fractional ? 1 : 0;
            } else {
                exact = exact && digit == '0';
                exponent += fractional ? 0 : 1;
            }
        }
    };

    // The integer part: one or more digits, and no leading zero before other digits.
    bool parse_integer_part(Digits& digits) {
        if (at_end() || !is_digit(peek())) {
            return false;
        }
        if (peek() == '0') {
            digits.add(peek(), false);
            ++position_;
            return at_end() || !is_digit(peek());
        }
        while (!at_end() && is_digit(peek())) {
            digits.add(peek(), false);
            ++position_;
        }
        return true;
    }

    // An optional ".digits"; `present` says whether there was one.
    bool parse_fraction(Digits& digits, bool& present) {
        present = !at_end() && peek() == '.';
        if (!present) {
            return true;
        }
        ++position_;
        if (at_end() || !is_digit(peek())) {
            return false;
        }
        while (!at_end() && is_digit(peek())) {
            digits.add(peek(), true);
            ++position_;
        }
        return true;
    }

    // An optional "e[+-]digits"; `present` says whether there was one.
    bool parse_exponent(Digits& digits, bool& present) {
        present = !at_end() && (peek() == 'e' || peek() == 'E');
        if (!present) {
            return true;
        }
        ++position_;
        const bool negative = consume("-");
        if (!negative) {
            consume("+");
        }
        if (at_end() || !is_digit(peek())) {
            return false;
        }
        int exponent = 0;
        while (!at_end() && is_digit(peek())) {
            if (exponent < 100000) {
                exponent = (exponent * 10) + (peek() - '0');
            }
            ++position_;
        }
        digits.exponent += negative ? -exponent : exponent;
        return true;
    }

    /** Numbers are read by hand rather than with strtod, whose decimal separator follows the
     *  game's locale (a German locale would stop at the '.').
    **/
    std::optional<Value> parse_number() {
        const bool negative = consume("-");
        Digits digits;
        bool has_fraction = false;
        bool has_exponent = false;
        if (!parse_integer_part(digits) || !parse_fraction(digits, has_fraction) ||
            !parse_exponent(digits, has_exponent)) {
            return std::nullopt;
        }
        if (!has_fraction && !has_exponent && digits.exact && digits.exponent == 0) {
            if (std::optional<std::int64_t> integer = to_int64(digits.mantissa, negative)) {
                return Value(*integer);
            }
        }
        const double magnitude = static_cast<double>(digits.mantissa) *
                                 std::pow(10.0, static_cast<double>(digits.exponent));
        if (!std::isfinite(magnitude)) {
            return std::nullopt; // Too large for a double.
        }
        return Value(negative ? -magnitude : magnitude);
    }

    static std::optional<std::int64_t> to_int64(std::uint64_t magnitude, bool negative) {
        constexpr auto kMax = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
        if (!negative) {
            return magnitude <= kMax
                       ? std::optional<std::int64_t>(static_cast<std::int64_t>(magnitude))
                       : std::nullopt;
        }
        if (magnitude == kMax + 1U) {
            return std::numeric_limits<std::int64_t>::min();
        }
        return magnitude <= kMax
                   ? std::optional<std::int64_t>(-static_cast<std::int64_t>(magnitude))
                   : std::nullopt;
    }
};

void serialize_string(std::string& out, const std::string& text) {
    out += '"';
    for (const char character : text) {
        const auto byte = static_cast<std::uint8_t>(character);
        switch (character) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (byte < 0x20) {
                std::array<char, 7> escape{};
                std::snprintf(escape.data(), escape.size(), "\\u%04x", static_cast<unsigned>(byte));
                out += escape.data();
            } else {
                out += character;
            }
        }
    }
    out += '"';
}

void serialize_number(std::string& out, const Value& value) {
    if (const std::optional<std::int64_t> integer = value.as_integer()) {
        out += std::to_string(*integer);
        return;
    }
    const double number = value.as_number().value_or(0.0);
    if (!std::isfinite(number)) {
        out += "null"; // JSON has no infinity or NaN.
        return;
    }
    std::array<char, 32> text{};
    std::snprintf(text.data(), text.size(), "%.17g", number);
    for (char& character : text) {
        if (character == ',') {
            character = '.'; // Locales with a decimal comma.
        }
    }
    out += text.data();
}

// NOLINTNEXTLINE(misc-no-recursion): values the SDK builds are only a few levels deep.
void serialize_into(std::string& out, const Value& value) {
    switch (value.type()) {
    case Value::Type::null:
        out += "null";
        break;
    case Value::Type::boolean:
        out += value.as_bool().value_or(false) ? "true" : "false";
        break;
    case Value::Type::number:
        serialize_number(out, value);
        break;
    case Value::Type::string:
        serialize_string(out, *value.as_string());
        break;
    case Value::Type::array: {
        out += '[';
        bool first = true;
        for (const Value& item : *value.as_array()) {
            if (!first) {
                out += ',';
            }
            first = false;
            serialize_into(out, item);
        }
        out += ']';
        break;
    }
    case Value::Type::object: {
        out += '{';
        bool first = true;
        for (const Value::Member& member : *value.as_object()) {
            if (!first) {
                out += ',';
            }
            first = false;
            serialize_string(out, member.key);
            out += ':';
            serialize_into(out, member.value);
        }
        out += '}';
        break;
    }
    }
}

} // namespace

Value Value::array(std::vector<Value> items) {
    Value value;
    value.type_ = Type::array;
    value.array_ = std::move(items);
    return value;
}

Value Value::object(std::vector<Member> members) {
    Value value;
    value.type_ = Type::object;
    value.object_ = std::move(members);
    return value;
}

std::optional<bool> Value::as_bool() const {
    return type_ == Type::boolean ? std::optional<bool>(boolean_) : std::nullopt;
}

std::optional<double> Value::as_number() const {
    return type_ == Type::number ? std::optional<double>(number_) : std::nullopt;
}

std::optional<std::int64_t> Value::as_integer() const {
    return type_ == Type::number && is_integer_ ? std::optional<std::int64_t>(integer_)
                                                : std::nullopt;
}

const std::string* Value::as_string() const {
    return type_ == Type::string ? &string_ : nullptr;
}

const std::vector<Value>* Value::as_array() const {
    return type_ == Type::array ? &array_ : nullptr;
}

const std::vector<Value::Member>* Value::as_object() const {
    return type_ == Type::object ? &object_ : nullptr;
}

const Value* Value::find(std::string_view key) const {
    if (type_ != Type::object) {
        return nullptr;
    }
    for (const Member& member : object_) {
        if (member.key == key) {
            return &member.value;
        }
    }
    return nullptr;
}

Value& Value::set(std::string key, Value value) {
    if (type_ == Type::object) {
        object_.push_back({std::move(key), std::move(value)});
    }
    return *this;
}

Value& Value::push(Value value) {
    if (type_ == Type::array) {
        array_.push_back(std::move(value));
    }
    return *this;
}

std::optional<Value> parse(std::string_view text) {
    return Parser(text).document();
}

std::string serialize(const Value& value) {
    std::string out;
    serialize_into(out, value);
    return out;
}

} // namespace rca::json
