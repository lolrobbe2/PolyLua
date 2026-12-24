#include <debugger/json.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <stdexcept>
#include <string>

using polylua::debugger::Json;
using polylua::debugger::JsonParseError;

TEST_CASE("JSON parses and serializes nested values", "[debugger][json]")
{
    const std::string source = R"({"name":"PolyLua","enabled":true,"version":5,"values":[null,-12,18446744073709551615,1.25]})";
    const Json parsed = Json::parse(source);

    REQUIRE(parsed.at("name").as_string() == "PolyLua");
    REQUIRE(parsed.at("enabled").as_bool());
    REQUIRE(parsed.at("version").as_uint64() == 5);
    REQUIRE(parsed.at("values").as_array().size() == 4);
    REQUIRE(parsed.at("values").as_array()[2].as_uint64() == UINT64_MAX);

    const Json round_trip = Json::parse(parsed.dump());
    REQUIRE(round_trip.at("values").as_array()[2].as_uint64() == UINT64_MAX);
}

TEST_CASE("JSON decodes escaped Unicode surrogate pairs", "[debugger][json]")
{
    const Json parsed = Json::parse(R"("\ud83d\ude80")");
    REQUIRE(parsed.as_string() == "\xF0\x9F\x9A\x80");
    REQUIRE(Json::parse(parsed.dump()).as_string() == parsed.as_string());
}

TEST_CASE("JSON rejects malformed numbers and duplicate keys", "[debugger][json]")
{
    REQUIRE_THROWS_AS(Json::parse("01"), JsonParseError);
    REQUIRE_THROWS_AS(Json::parse(R"({"x":1,"x":2})"), JsonParseError);
    REQUIRE_THROWS_AS(Json::parse("[1,]"), JsonParseError);
}

TEST_CASE("JSON rejects invalid UTF-8", "[debugger][json]")
{
    const std::string invalid_utf8 = std::string("\"\xC0\xAF\"");
    REQUIRE_THROWS_AS(Json::parse(invalid_utf8), JsonParseError);
    REQUIRE_THROWS_AS(Json(invalid_utf8).dump(), std::runtime_error);
}

TEST_CASE("JSON accepts native signed and unsigned integer types", "[debugger][json]")
{
    const Json signed_value(-17LL);
    const Json unsigned_value(17ULL);
    REQUIRE(signed_value.as_int64() == -17);
    REQUIRE(unsigned_value.as_uint64() == 17);
}
