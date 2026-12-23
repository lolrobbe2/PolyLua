
#include "jit_test_support.hpp"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("PolyLua Lua 5.0 JIT closures and upvalues", "[host50][jit50][closures]")
{
    using namespace polylua;
    using namespace polylua::tests::jit;

    JitTestContext context(1U);

    REQUIRE(context.host != nullptr);
    REQUIRE(context.host50 != nullptr);
    REQUIRE(context.L != nullptr);

    lua50::lua_State* L = context.L;

    SECTION("Captures and modifies an upvalue after the outer function returns")
    {
        constexpr char source[] = R"lua(
            local function make_counter()
                local count = 10

                return function(amount)
                    count = count + amount
                    return count
                end
            end

            local counter = make_counter()

            local first = counter(2)
            local second = counter(3)

            return first, second
        )lua";

        const int top = execute_jit(context, source, 2, 3);

        CHECK(lua50::lua_tonumber(L, top + 1) == 12.0);
        CHECK(lua50::lua_tonumber(L, top + 2) == 15.0);

        lua50::lua_settop(L, top);
    }

    SECTION("Captures an upvalue through another closure using GETUPVAL")
    {
        constexpr char source[] = R"lua(
            local function outer()
                local value = 40

                return function()
                    return function(amount)
                        value = value + amount
                        return value
                    end
                end
            end

            local make_inner = outer()
            local inner = make_inner()

            local first = inner(2)
            local second = inner(3)

            return first, second
        )lua";

        const int top = execute_jit(context, source, 2, 4);

        CHECK(lua50::lua_tonumber(L, top + 1) == 42.0);
        CHECK(lua50::lua_tonumber(L, top + 2) == 45.0);

        lua50::lua_settop(L, top);
    }

    SECTION("Closes an upvalue when leaving a lexical scope using OP_CLOSE")
    {
        constexpr char source[] = R"lua(
            local reader

            do
                local captured = 77

                reader = function()
                    return captured
                end
            end

            local result = reader()

            return result
        )lua";

        const BytecodeChunk chunk = context.host->get_bytecode(source);

        REQUIRE_FALSE(chunk.code.empty());
        REQUIRE(contains_opcode(chunk, lua50::OP_CLOSE));
        REQUIRE(contains_opcode(chunk, lua50::OP_CLOSURE));

        const int top = execute_jit(context, source, 1, 2);

        CHECK(lua50::lua_tonumber(L, top + 1) == 77.0);

        lua50::lua_settop(L, top);
    }

    SECTION("Two closures share the same upvalue")
    {
        constexpr char source[] = R"lua(
            local function make_pair()
                local value = 0

                local function increment()
                    value = value + 1
                    return value
                end

                local function read()
                    return value
                end

                return increment, read
            end

            local increment, read = make_pair()

            local first = increment()
            local middle = read()
            local last = increment()

            return first, middle, last
        )lua";

        const int top = execute_jit(context, source, 3, 4);

        CHECK(lua50::lua_tonumber(L, top + 1) == 1.0);
        CHECK(lua50::lua_tonumber(L, top + 2) == 1.0);
        CHECK(lua50::lua_tonumber(L, top + 3) == 2.0);

        lua50::lua_settop(L, top);
    }
}
