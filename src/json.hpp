#ifndef RCA_JSON_HPP
#define RCA_JSON_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rca::json {

/** A JSON value (RFC 8259): null, true/false, a number, a string, an array, or an object.
 *  Objects keep their members in order. Numbers that are whole and fit in 64 bits are kept
 *  exactly; others as doubles, read to within a few units in the last place (the parser doesn't
 *  use strtod, which follows the game's locale). The SDK protocol only uses whole numbers. Everything lives in namespace rca, so it can't clash with a JSON
 *  library the game links itself.
**/
// NOLINTNEXTLINE(misc-no-recursion): copying nests like the value; depth is capped at kMaxDepth.
class Value {
  public:
    enum class Type : std::uint8_t { null, boolean, number, string, array, object };
    struct Member;

    Value() = default;
    // Implicit on purpose, so requests read like body.set("hardcore", false).
    // NOLINTBEGIN(misc-explicit-constructor)
    Value(std::nullptr_t /*null*/) {}
    Value(bool value) : type_(Type::boolean), boolean_(value) {}
    Value(int value) : Value(static_cast<std::int64_t>(value)) {}
    Value(std::int64_t value)
        : type_(Type::number), integer_(value), number_(static_cast<double>(value)),
          is_integer_(true) {}
    Value(double value) : type_(Type::number), number_(value) {}
    Value(std::string value) : type_(Type::string), string_(std::move(value)) {}
    Value(std::string_view value) : Value(std::string(value)) {}
    Value(const char* value) : Value(std::string(value)) {}
    // NOLINTEND(misc-explicit-constructor)

    static Value array(std::vector<Value> items = {});
    static Value object(std::vector<Member> members = {});

    [[nodiscard]] Type type() const {
        return type_;
    }
    [[nodiscard]] bool is_null() const {
        return type_ == Type::null;
    }

    // Typed reads: nothing (or nullptr) when the value has another type.
    [[nodiscard]] std::optional<bool> as_bool() const;
    [[nodiscard]] std::optional<double> as_number() const;
    [[nodiscard]] std::optional<std::int64_t> as_integer() const;
    [[nodiscard]] const std::string* as_string() const;
    [[nodiscard]] const std::vector<Value>* as_array() const;
    [[nodiscard]] const std::vector<Member>* as_object() const;

    // The first member named `key` of an object; nullptr if absent or not an object.
    [[nodiscard]] const Value* find(std::string_view key) const;

    // Adds a member to an object, or an item to an array; ignored for other types.
    Value& set(std::string key, Value value);
    Value& push(Value value);

  private:
    Type type_ = Type::null;
    bool boolean_ = false;
    std::int64_t integer_ = 0;
    double number_ = 0;
    bool is_integer_ = false;
    std::string string_;
    std::vector<Value> array_;
    std::vector<Member> object_;
};

// NOLINTNEXTLINE(misc-no-recursion): a member holds a value, which can hold members.
struct Value::Member {
    std::string key;
    Value value;
};

/** Parses one JSON document. Strict: no comments, trailing commas, or other extensions; strings
 *  must be valid UTF-8; nesting deeper than kMaxDepth is refused. Nothing on any error.
**/
inline constexpr std::size_t kMaxDepth = 32;
std::optional<Value> parse(std::string_view text);

// Compact JSON text for `value`, valid UTF-8, with control characters escaped.
std::string serialize(const Value& value);

} // namespace rca::json

#endif
