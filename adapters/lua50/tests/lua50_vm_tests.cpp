
#include "lua50_test_support.hpp"

#include <adapters/lua50/adapter_50.hpp>
#include <catch2/catch_test_macros.hpp>
#include <core/lua50.hpp>
#include <core/polylua.hpp>

#include <cstdint>
#include <limits>
#include <memory>

TEST_CASE("PolyLua Lua 5.0 VM execution", "[host50][vm50]")
{
    using namespace polylua;

    std::unique_ptr<ILuaHost> host =
        create_host(LuaVersion::Lua50, std::numeric_limits<std::uint32_t>::max());

    REQUIRE(host != nullptr);

    lua50::lua_State* L = static_cast<lua50::lua_State*>(host->native_state());

    REQUIRE(L != nullptr);

    SECTION("Exposes the host-owned Lua state")
    {
        CHECK(host->native_state() == L);
    }

    SECTION("Executes arithmetic")
    {
        const int initial_top = lua50::lua_gettop(L);

        const int status = tests::load_and_pcall(L, "return 1 + 2 * 3");

        REQUIRE(status == 0);
        REQUIRE(lua50::lua_gettop(L) - initial_top == 1);

        CHECK(lua50::lua_type(L, -1) == LUA_TNUMBER);
        CHECK(lua50::lua_tonumber(L, -1) == 7.0);

        lua50::lua_settop(L, initial_top);
    }

    SECTION("Executes a loop")
    {
        const int initial_top = lua50::lua_gettop(L);

        const int status = tests::load_and_pcall(L,
                                                 R"lua(
                local total = 0

                for i = 1, 5 do
                    total = total + i
                end

                return total
            )lua");

        REQUIRE(status == 0);
        REQUIRE(lua50::lua_gettop(L) - initial_top == 1);

        CHECK(lua50::lua_tonumber(L, -1) == 15.0);

        lua50::lua_settop(L, initial_top);
    }

    SECTION("Executes closures with upvalues")
    {
        const int initial_top = lua50::lua_gettop(L);

        const int status = tests::load_and_pcall(L,
                                                 R"lua(
                local captured = 40

                local function add(value)
                    return captured + value
                end

                return add(2)
            )lua");

        REQUIRE(status == 0);
        REQUIRE(lua50::lua_gettop(L) - initial_top == 1);

        CHECK(lua50::lua_tonumber(L, -1) == 42.0);

        lua50::lua_settop(L, initial_top);
    }

    SECTION("Executes table operations")
    {
        const int initial_top = lua50::lua_gettop(L);

        const int status = tests::load_and_pcall(L,
                                                 R"lua(
                local t = {}
                t.answer = 42
                return t.answer
            )lua");

        REQUIRE(status == 0);
        REQUIRE(lua50::lua_gettop(L) - initial_top == 1);

        CHECK(lua50::lua_tonumber(L, -1) == 42.0);

        lua50::lua_settop(L, initial_top);
    }

    SECTION("Reports Lua runtime errors")
    {
        const int initial_top = lua50::lua_gettop(L);

        const int status = tests::load_and_pcall(L,
                                                 R"lua(
                local value = nil
                return value()
            )lua");

        CHECK(status != 0);
        CHECK(lua50::lua_type(L, -1) == LUA_TSTRING);

        lua50::lua_settop(L, initial_top);
    }

    SECTION("Can execute again after a runtime error")
    {
        const int initial_top = lua50::lua_gettop(L);

        const int failed_status = tests::load_and_pcall(L,
                                                        R"lua(
                local value = nil
                return value()
            )lua");

        CHECK(failed_status != 0);

        lua50::lua_settop(L, initial_top);

        const int successful_status = tests::load_and_pcall(L, "return 42");

        REQUIRE(successful_status == 0);
        REQUIRE(lua50::lua_gettop(L) - initial_top == 1);

        CHECK(lua50::lua_tonumber(L, -1) == 42.0);

        lua50::lua_settop(L, initial_top);
    }

    SECTION("Executes multiple chunks on the same state")
    {
        const int initial_top = lua50::lua_gettop(L);

        int status = tests::load_and_pcall(L, "return 10");

        REQUIRE(status == 0);
        REQUIRE(lua50::lua_gettop(L) - initial_top == 1);
        CHECK(lua50::lua_tonumber(L, -1) == 10.0);

        lua50::lua_settop(L, initial_top);

        status = tests::load_and_pcall(L, "return 20");

        REQUIRE(status == 0);
        REQUIRE(lua50::lua_gettop(L) - initial_top == 1);
        CHECK(lua50::lua_tonumber(L, -1) == 20.0);

        lua50::lua_settop(L, initial_top);
    }
}
