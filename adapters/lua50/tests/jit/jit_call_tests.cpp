
#include "jit_test_support.hpp"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("PolyLua Lua 5.0 JIT function calls", "[host50][jit50][calls]")
{
    using namespace polylua;
    using namespace polylua::tests::jit;

    JitTestContext context(1U);

    REQUIRE(context.host != nullptr);
    REQUIRE(context.host50 != nullptr);
    REQUIRE(context.L != nullptr);

    lua50::lua_State* L = context.L;

    register_jit_test_globals(L);

    SECTION("Executes nested Lua function calls with fixed arguments and results")
    {
        constexpr char source[] = R"lua(
            local function add(lhs, rhs)
                return lhs + rhs
            end

            local function calculate(value)
                local first = add(value, 1)
                local second = add(first, 1)

                return first, second
            end

            local first, second = calculate(40)

            return first, second
        )lua";

        const BytecodeChunk chunk = context.host->get_bytecode(source);

        REQUIRE_FALSE(chunk.code.empty());
        REQUIRE(contains_opcode(chunk, lua50::OP_CALL));
        CHECK_FALSE(contains_opcode(chunk, lua50::OP_TAILCALL));

        const int top = execute_jit(context, source, 2, 3);

        CHECK(lua50::lua_tonumber(L, top + 1) == 41.0);
        CHECK(lua50::lua_tonumber(L, top + 2) == 42.0);

        lua50::lua_settop(L, top);
    }

    SECTION("Executes recursive Lua function calls")
    {
        constexpr char source[] = R"lua(
            local function descend(n)
                if n == 0 then
                    return 0
                end

                local result = descend(n - 1)

                return result + 1
            end

            local result = descend(8)

            return result
        )lua";

        const int top = execute_jit(context, source, 1, 2);

        CHECK(lua50::lua_tonumber(L, top + 1) == 8.0);

        lua50::lua_settop(L, top);
    }

    SECTION("Preserves multiple fixed return values across nested calls")
    {
        constexpr char source[] = R"lua(
            local function produce()
                return 11, 22, 33
            end

            local function forward()
                local first, second, third = produce()

                return first, second, third
            end

            local first, second, third = forward()

            return first, second, third
        )lua";

        const int top = execute_jit(context, source, 3, 3);

        CHECK(lua50::lua_tonumber(L, top + 1) == 11.0);
        CHECK(lua50::lua_tonumber(L, top + 2) == 22.0);
        CHECK(lua50::lua_tonumber(L, top + 3) == 33.0);

        lua50::lua_settop(L, top);
    }

    SECTION("Preserves open multiple results in a table constructor")
    {
        constexpr char source[] = R"lua(
            local function produce()
                return 11, 22, 33
            end

            local values = { 0, produce() }

            return values[1],
                   values[2],
                   values[3],
                   values[4]
        )lua";

        const BytecodeChunk chunk = context.host->get_bytecode(source);

        REQUIRE_FALSE(chunk.code.empty());
        REQUIRE(contains_opcode(chunk, lua50::OP_SETLISTO));

        const int top = execute_jit(context, source, 4, 2);

        CHECK(lua50::lua_tonumber(L, top + 1) == 0.0);
        CHECK(lua50::lua_tonumber(L, top + 2) == 11.0);
        CHECK(lua50::lua_tonumber(L, top + 3) == 22.0);
        CHECK(lua50::lua_tonumber(L, top + 4) == 33.0);

        lua50::lua_settop(L, top);
    }

    SECTION("Calls a registered C function")
    {
        constexpr char source[] = R"lua(
            local result = native_add(19, 23)

            return result
        )lua";

        const int top = execute_jit(context, source, 1, 1);

        CHECK(lua50::lua_tonumber(L, top + 1) == 42.0);

        lua50::lua_settop(L, top);
    }
}
