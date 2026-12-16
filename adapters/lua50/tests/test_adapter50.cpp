#include <catch2/catch_test_macros.hpp>
#include <core/polylua.hpp>

TEST_CASE("PolyLua Lua 5.0 host extracts bytecode", "[host50]")
{
    auto host = polylua::create_host(polylua::LuaVersion::Lua50);
    REQUIRE(host != nullptr);

    SECTION("Valid Lua 5.0 chunk returns bytecode instructions")
    {
        auto bytecode = host->get_bytecode("local a = 1 + 2; return a");
        REQUIRE_FALSE(bytecode.code.empty());
    }

    SECTION("Syntax error returns empty bytecode without crashing")
    {
        auto bytecode = host->get_bytecode("local a = 1 +");
        REQUIRE(bytecode.code.empty());
    }
}
