
#include "jit_test_support.hpp"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("PolyLua Lua 5.0 JIT generic loops", "[host50][jit50][loops]")
{
    using namespace polylua;
    using namespace polylua::tests::jit;

    JitTestContext context(1U);

    REQUIRE(context.host != nullptr);
    REQUIRE(context.host50 != nullptr);
    REQUIRE(context.L != nullptr);

    lua50::lua_State* L = context.L;

    register_jit_test_globals(L);

    SECTION("Iterates directly over a table using Lua 5.0 TFORPREP")
    {
        constexpr char source[] = R"lua(
            local values = {
                first = 10,
                second = 20,
                third = 12
            }

            local total = 0

            for key, value in values do
                total = total + value
            end

            return total
        )lua";

        const BytecodeChunk chunk = context.host->get_bytecode(source);

        REQUIRE_FALSE(chunk.code.empty());
        REQUIRE(contains_opcode(chunk, lua50::OP_TFORPREP));
        REQUIRE(contains_opcode(chunk, lua50::OP_TFORLOOP));

        const int top = execute_jit(context, source, 1, 1);

        CHECK(lua50::lua_tonumber(L, top + 1) == 42.0);

        lua50::lua_settop(L, top);
    }

    SECTION("Uses a Lua closure as a generic iterator")
    {
        constexpr char source[] = R"lua(
            local function iterator(state, control)
                local next_value = control + 1

                if next_value <= state then
                    return next_value, next_value * 10
                end
            end

            local total = 0

            for key, value in iterator, 3, 0 do
                total = total + value
            end

            return total
        )lua";

        const BytecodeChunk chunk = context.host->get_bytecode(source);

        REQUIRE_FALSE(chunk.code.empty());
        REQUIRE(contains_opcode(chunk, lua50::OP_TFORPREP));
        REQUIRE(contains_opcode(chunk, lua50::OP_TFORLOOP));

        const int top = execute_jit(context, source, 1, 2);

        CHECK(lua50::lua_tonumber(L, top + 1) == 60.0);

        lua50::lua_settop(L, top);
    }
}
