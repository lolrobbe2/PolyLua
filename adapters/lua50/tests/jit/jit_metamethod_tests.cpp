
#include "jit_test_support.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

TEST_CASE("PolyLua Lua 5.0 JIT metamethods", "[host50][jit50][metamethods]")
{
    using namespace polylua;
    using namespace polylua::tests::jit;

    JitTestContext context(1U);

    REQUIRE(context.host != nullptr);
    REQUIRE(context.host50 != nullptr);
    REQUIRE(context.L != nullptr);

    lua50::lua_State* L = context.L;

    register_jit_test_globals(L);

    SECTION("Supports the __index metamethod")
    {
        constexpr char source[] = R"lua(
            local object = set_mt({}, {
                __index = function(_, key)
                    return "missing:" .. key
                end
            })

            local result = object.answer

            return result
        )lua";

        const int top = execute_jit(context, source, 1, 2);

        REQUIRE(lua50::lua_type(L, top + 1) == LUA_TSTRING);

        const char* result = lua50::lua_tostring(L, top + 1);

        REQUIRE(result != nullptr);
        CHECK(std::string(result) == "missing:answer");

        lua50::lua_settop(L, top);
    }

    SECTION("Supports the __newindex metamethod")
    {
        constexpr char source[] = R"lua(
            local storage = {}

            local object = set_mt({}, {
                __newindex = function(_, key, value)
                    storage[key] = value
                end
            })

            object.answer = 42

            local result = storage.answer

            return result
        )lua";

        const int top = execute_jit(context, source, 1, 2);

        CHECK(lua50::lua_tonumber(L, top + 1) == 42.0);

        lua50::lua_settop(L, top);
    }

    SECTION("Supports the __call metamethod")
    {
        constexpr char source[] = R"lua(
            local callable = set_mt({}, {
                __call = function(_, lhs, rhs)
                    return lhs + rhs
                end
            })

            local result = callable(19, 23)

            return result
        )lua";

        const int top = execute_jit(context, source, 1, 2);

        CHECK(lua50::lua_tonumber(L, top + 1) == 42.0);

        lua50::lua_settop(L, top);
    }

    SECTION("Supports the __concat metamethod")
    {
        constexpr char source[] = R"lua(
            local mt = {
                __concat = function(lhs, rhs)
                    return lhs.text .. rhs.text
                end
            }

            local lhs = set_mt({ text = "Poly" }, mt)
            local rhs = set_mt({ text = "Lua" }, mt)

            local result = lhs .. rhs

            return result
        )lua";

        const int top = execute_jit(context, source, 1, 2);

        REQUIRE(lua50::lua_type(L, top + 1) == LUA_TSTRING);

        const char* result = lua50::lua_tostring(L, top + 1);

        REQUIRE(result != nullptr);
        CHECK(std::string(result) == "PolyLua");

        lua50::lua_settop(L, top);
    }

    SECTION("Supports __lt, __le and __eq comparison metamethods")
    {
        constexpr char source[] = R"lua(
            local mt = {
                __lt = function(lhs, rhs)
                    return lhs.rank < rhs.rank
                end,

                __le = function(lhs, rhs)
                    return lhs.rank <= rhs.rank
                end,

                __eq = function(lhs, rhs)
                    return lhs.rank == rhs.rank
                end
            }

            local a = set_mt({ rank = 1 }, mt)
            local b = set_mt({ rank = 2 }, mt)
            local same = set_mt({ rank = 1 }, mt)

            local less = a < b
            local not_less = b < a

            local less_equal = a <= b
            local not_less_equal = b <= a

            local equal = a == same
            local not_equal = a == b

            return less,
                   not_less,
                   less_equal,
                   not_less_equal,
                   equal,
                   not_equal
        )lua";

        const int top = execute_jit(context, source, 6, 4);

        CHECK(lua50::lua_toboolean(L, top + 1) != 0);
        CHECK(lua50::lua_toboolean(L, top + 2) == 0);

        CHECK(lua50::lua_toboolean(L, top + 3) != 0);
        CHECK(lua50::lua_toboolean(L, top + 4) == 0);

        CHECK(lua50::lua_toboolean(L, top + 5) != 0);
        CHECK(lua50::lua_toboolean(L, top + 6) == 0);

        lua50::lua_settop(L, top);
    }

    SECTION("Supports method lookup through __index and OP_SELF")
    {
        constexpr char source[] = R"lua(
            local prototype = {}

            prototype.read = function(self, amount)
                return self.value + amount
            end

            local object = set_mt({ value = 40 }, {
                __index = function(_, key)
                    return prototype[key]
                end
            })

            local result = object:read(2)

            return result
        )lua";

        const BytecodeChunk chunk = context.host->get_bytecode(source);

        REQUIRE_FALSE(chunk.code.empty());
        REQUIRE(contains_opcode(chunk, lua50::OP_SELF));

        const int top = execute_jit(context, source, 1, 3);

        CHECK(lua50::lua_tonumber(L, top + 1) == 42.0);

        lua50::lua_settop(L, top);
    }
}
