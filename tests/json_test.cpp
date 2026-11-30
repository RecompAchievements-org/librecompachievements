#include "json.hpp"

#include <doctest/doctest.h>

#include <clocale>
#include <cstdint>
#include <limits>
#include <string>

using rca::json::parse;
using rca::json::serialize;
using rca::json::Value;

TEST_CASE("JSON literals, strings, arrays, and objects parse") {
    CHECK(parse("null")->is_null());
    CHECK(parse("true")->as_bool() == true);
    CHECK(parse(" false ")->as_bool() == false);
    CHECK(*parse(R"("text")")->as_string() == "text");
    CHECK(parse("[]")->as_array()->empty());
    CHECK(parse("{}")->as_object()->empty());

    const std::optional<Value> value = parse(R"( { "a" : [1, "two", null, {"b": false}] } )");
    REQUIRE(value.has_value());
    const Value* a = value->find("a");
    REQUIRE(a != nullptr);
    REQUIRE(a->as_array()->size() == 4);
    CHECK((*a->as_array())[0].as_integer() == 1);
    CHECK(*(*a->as_array())[1].as_string() == "two");
    CHECK((*a->as_array())[2].is_null());
    CHECK((*a->as_array())[3].find("b")->as_bool() == false);
    CHECK(value->find("missing") == nullptr);
    CHECK(parse("1")->find("a") == nullptr);
}

TEST_CASE("JSON numbers keep whole values exactly and read the rest as doubles") {
    CHECK(parse("0")->as_integer() == 0);
    CHECK(parse("-0")->as_integer() == 0);
    CHECK(parse("45")->as_integer() == 45);
    CHECK(parse("9223372036854775807")->as_integer() == std::numeric_limits<std::int64_t>::max());
    CHECK(parse("-9223372036854775808")->as_integer() == std::numeric_limits<std::int64_t>::min());

    const std::optional<Value> too_big = parse("9223372036854775808");
    REQUIRE(too_big.has_value());
    CHECK_FALSE(too_big->as_integer().has_value());
    CHECK(*too_big->as_number() == doctest::Approx(9223372036854775808.0));

    CHECK(*parse("1.5")->as_number() == doctest::Approx(1.5));
    CHECK_FALSE(parse("1.5")->as_integer().has_value());
    CHECK(*parse("1e3")->as_number() == doctest::Approx(1000.0));
    CHECK(*parse("-1.25E-2")->as_number() == doctest::Approx(-0.0125));
    CHECK(*parse("2.5e+1")->as_number() == doctest::Approx(25.0));
    CHECK(*parse("0.000001")->as_number() == doctest::Approx(0.000001));
}

TEST_CASE("JSON strings decode escapes and Unicode") {
    CHECK(*parse(R"("\" \\ \/ \b \f \n \r \t")")->as_string() == "\" \\ / \b \f \n \r \t");
    CHECK(*parse(R"("\u0041\u00e9\u20AC")")->as_string() == "A\xC3\xA9\xE2\x82\xAC");
    CHECK(*parse(R"("\uD83D\uDE00")")->as_string() == "\xF0\x9F\x98\x80");
    CHECK(*parse("\"caf\xC3\xA9 \xF0\x9F\x98\x80\"")->as_string() ==
          "caf\xC3\xA9 \xF0\x9F\x98\x80");
}

TEST_CASE("JSON that isn't strictly RFC 8259 is refused") {
    for (const char* text : {
             "",
             " ",
             "nul",
             "True",
             "[1,]",
             "{\"a\":1,}",
             "[1 2]",
             "{\"a\" 1}",
             "{a:1}",
             "{'a':1}",
             "// c\n1",
             "/* c */1",
             "1 2",
             "[",
             "{",
             "\"open",
             "01",
             "-",
             "1.",
             ".5",
             "1e",
             "1e+",
             "+1",
             "NaN",
             "Infinity",
             "-Infinity",
             "0x10",
             "1e400",
             "\"\\x41\"",
             "\"\\u12\"",
             "\"\\uD800\"",
             "\"\\uDC00\"",
             "\"\\uD800\\u0041\"",
             "\"tab\there\"",
             "\"line\nbreak\"",
         }) {
        CAPTURE(text);
        CHECK_FALSE(parse(text).has_value());
    }
}

TEST_CASE("JSON strings must be valid UTF-8") {
    CHECK_FALSE(parse("\"\xC0\x80\"").has_value());         // Overlong NUL.
    CHECK_FALSE(parse("\"\xE0\x80\xAF\"").has_value());     // Overlong '/'.
    CHECK_FALSE(parse("\"\xED\xA0\x80\"").has_value());     // Encoded surrogate.
    CHECK_FALSE(parse("\"\xF4\x90\x80\x80\"").has_value()); // Above U+10FFFF.
    CHECK_FALSE(parse("\"\xF5\x80\x80\x80\"").has_value());
    CHECK_FALSE(parse("\"\x80\"").has_value());     // Lone continuation byte.
    CHECK_FALSE(parse("\"\xC3\"").has_value());     // Cut short.
    CHECK_FALSE(parse("\"\xE2\x82\"").has_value()); // Cut short.
}

TEST_CASE("JSON nesting deeper than the limit is refused") {
    const std::string ok =
        std::string(rca::json::kMaxDepth, '[') + std::string(rca::json::kMaxDepth, ']');
    const std::string too_deep =
        std::string(rca::json::kMaxDepth + 1, '[') + std::string(rca::json::kMaxDepth + 1, ']');
    CHECK(parse(ok).has_value());
    CHECK_FALSE(parse(too_deep).has_value());
    CHECK_FALSE(parse(std::string(100000, '[')).has_value());
}

TEST_CASE("serializing builds compact JSON and escapes what it must") {
    Value body = Value::object();
    body.set("gameId", "0193f19c-4a2b-7e10-8c3d-5f6a7b8c9d0e")
        .set("toggles", Value::object().set("infinite_health", false))
        .set("mods", Value::array().push(Value::object().set("id", "hd").set("version", "2.1")))
        .set("partyId", nullptr)
        .set("count", 3);
    CHECK(serialize(body) ==
          R"({"gameId":"0193f19c-4a2b-7e10-8c3d-5f6a7b8c9d0e","toggles":{"infinite_health":false},)"
          R"("mods":[{"id":"hd","version":"2.1"}],"partyId":null,"count":3})");

    CHECK(serialize(Value("quote\" slash\\ \n\r\t \x01 caf\xC3\xA9")) ==
          "\"quote\\\" slash\\\\ \\n\\r\\t \\u0001 caf\xC3\xA9\"");
    CHECK(serialize(Value(std::numeric_limits<std::int64_t>::min())) == "-9223372036854775808");
    CHECK(serialize(Value(std::numeric_limits<double>::infinity())) == "null");
}

TEST_CASE("serialized JSON parses back to the same text") {
    const std::string text =
        R"({"a":[true,false,null,1,-2,"x\u00e9\ud83d\ude00"],"b":{"c":{}},"d":[]})";
    const std::optional<Value> value = parse(text);
    REQUIRE(value.has_value());
    const std::string again = serialize(*value);
    CHECK(parse(again).has_value());
    CHECK(serialize(*parse(again)) == again);
}

TEST_CASE("numbers don't depend on the game's locale") {
    const char* previous = std::setlocale(LC_NUMERIC, nullptr);
    const std::string saved = previous != nullptr ? previous : "C";
    const bool comma_locale = std::setlocale(LC_NUMERIC, "de_DE.UTF-8") != nullptr ||
                              std::setlocale(LC_NUMERIC, "de_DE") != nullptr ||
                              std::setlocale(LC_NUMERIC, "German_Germany.1252") != nullptr;
    CHECK(*parse("1.5")->as_number() == doctest::Approx(1.5));
    CHECK(serialize(Value(1.5)) == "1.5");
    std::setlocale(LC_NUMERIC, saved.c_str());
    if (!comma_locale) {
        MESSAGE("no decimal-comma locale installed; checked in the C locale only");
    }
}

TEST_CASE("a session response from the protocol spec reads as expected") {
    const std::optional<Value> response = parse(R"({
      "sessionId": "0193f1a2-7c4e-7b3d-9a51-2e8f6c0d4b17",
      "serverTime": "2026-11-29T18:00:00Z",
      "heartbeatInterval": 45,
      "hardcore": false,
      "softcoreReasons": ["mod_not_allowed"],
      "player": { "username": "hunter_of_hunters" },
      "sets": [{ "kind": "core", "subsetType": null, "achievements": [
          { "apiKeyName": "BOSS_GASCOIGNE", "title": "Father Figure",
            "description": "Defeat Father Gascoigne.", "points": 4, "rarityTier": "uncommon" } ] }],
      "unlocks": [{ "apiKeyName": "BOSS_GASCOIGNE", "softcoreAt": "2026-11-20T21:14:03Z",
                    "hardcoreAt": null }]
    })");
    REQUIRE(response.has_value());
    CHECK(response->find("heartbeatInterval")->as_integer() == 45);
    CHECK(response->find("hardcore")->as_bool() == false);
    CHECK(*response->find("player")->find("username")->as_string() == "hunter_of_hunters");
    const Value& achievement =
        (*(*response->find("sets")->as_array())[0].find("achievements")->as_array())[0];
    CHECK(*achievement.find("apiKeyName")->as_string() == "BOSS_GASCOIGNE");
    CHECK(achievement.find("points")->as_integer() == 4);
    CHECK((*response->find("unlocks")->as_array())[0].find("hardcoreAt")->is_null());
}
