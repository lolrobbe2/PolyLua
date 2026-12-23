
#include "jit_test_support.hpp"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("PolyLua Lua 5.0 JIT execution", "[host50][jit50]")
{
    using namespace polylua;
    using namespace polylua::tests::jit;

    SECTION("Compiles and executes a top-level chunk")
    {
        JitTestContext context(1U);

        REQUIRE(context.host != nullptr);
        REQUIRE(context.host50 != nullptr);
        REQUIRE(context.L != nullptr);

        const int initial_top = lua50::lua_gettop(context.L);

        const int status = tests::load_and_pcall(context.L,
                                                 R"lua(
                local a = 1
                local b = 2
                local c = 3

                return a + b * c
            )lua");

        REQUIRE(status == 0);
        REQUIRE(lua50::lua_gettop(context.L) - initial_top == 1);

        CHECK(lua50::lua_type(context.L, -1) == LUA_TNUMBER);
        CHECK(lua50::lua_tonumber(context.L, -1) == 7.0);

        CHECK(context.host50->jit_compilation_count() == 1U);

        lua50::lua_settop(context.L, initial_top);
    }

    SECTION("Does not compile a function before its threshold")
    {
        JitTestContext context(2U);

        REQUIRE(context.host != nullptr);
        REQUIRE(context.host50 != nullptr);
        REQUIRE(context.L != nullptr);

        const int initial_top = lua50::lua_gettop(context.L);

        const int status = tests::load_and_pcall(context.L,
                                                 R"lua(
                local function add(a, b)
                    return a + b
                end

                return add(10, 20)
            )lua");

        REQUIRE(status == 0);
        REQUIRE(lua50::lua_gettop(context.L) - initial_top == 1);

        CHECK(lua50::lua_tonumber(context.L, -1) == 30.0);
        CHECK(context.host50->jit_compilation_count() == 0U);

        lua50::lua_settop(context.L, initial_top);
    }

    SECTION("Compiles a hot function after its threshold is reached")
    {
        JitTestContext context(2U);

        REQUIRE(context.host != nullptr);
        REQUIRE(context.host50 != nullptr);
        REQUIRE(context.L != nullptr);

        const int initial_top = lua50::lua_gettop(context.L);

        const int status = tests::load_and_pcall(context.L,
                                                 R"lua(
                local function add(a, b)
                    return a + b
                end

                local first = add(10, 20)
                local second = add(30, 40)

                return first, second
            )lua");

        REQUIRE(status == 0);
        REQUIRE(lua50::lua_gettop(context.L) - initial_top == 2);

        CHECK(lua50::lua_type(context.L, initial_top + 1) == LUA_TNUMBER);
        CHECK(lua50::lua_type(context.L, initial_top + 2) == LUA_TNUMBER);

        CHECK(lua50::lua_tonumber(context.L, initial_top + 1) == 30.0);
        CHECK(lua50::lua_tonumber(context.L, initial_top + 2) == 70.0);

        CHECK(context.host50->jit_compilation_count() == 1U);

        lua50::lua_settop(context.L, initial_top);
    }

    SECTION("Compiled code can call another Lua function")
    {
        JitTestContext context(1U);

        REQUIRE(context.host != nullptr);
        REQUIRE(context.host50 != nullptr);
        REQUIRE(context.L != nullptr);

        const int initial_top = lua50::lua_gettop(context.L);

        const int status = tests::load_and_pcall(context.L,
                                                 R"lua(
                local function add_one(value)
                    return value + 1
                end

                local function call_add(value)
                    return add_one(value)
                end

                return call_add(41)
            )lua");

        REQUIRE(status == 0);
        REQUIRE(lua50::lua_gettop(context.L) - initial_top == 1);

        CHECK(lua50::lua_type(context.L, -1) == LUA_TNUMBER);
        CHECK(lua50::lua_tonumber(context.L, -1) == 42.0);

        CHECK(context.host50->jit_compilation_count() == 3U);

        lua50::lua_settop(context.L, initial_top);
    }
}
