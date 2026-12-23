
#include "jit_test_support.hpp"

#include <catch2/catch_test_macros.hpp>
namespace {

using LuaState = polylua::lua50::lua_State;
using LuaDebug = polylua::lua50::lua_Debug;

int g_yield_call_count  = 0;
int g_return_hook_count = 0;
int g_nested_call_count = 0;

// ------------------------------------------------------------
// Coroutine yield
// ------------------------------------------------------------

int jit_test_yield(LuaState* L)
{
    ++g_yield_call_count;

    polylua::lua50::lua_pushnumber(L, 42.0);

    return polylua::lua50::lua_yield(L, 1);
}

// ------------------------------------------------------------
// Return hook
// ------------------------------------------------------------

void jit_test_return_hook(LuaState*, LuaDebug*)
{
    ++g_return_hook_count;
}

int jit_test_enable_return_hook(LuaState* L)
{
    polylua::lua50::lua_sethook(L, &jit_test_return_hook, LUA_MASKRET, 0);

    return 0;
}

// ------------------------------------------------------------
// Nested Lua call from C
// ------------------------------------------------------------

int jit_test_call_lua(LuaState* L)
{
    ++g_nested_call_count;

    lua_getglobal(L, "nested_from_c");
    polylua::lua50::lua_pushvalue(L, 1);

    polylua::lua50::lua_call(L, 1, 1);

    return 1;
}

void register_test_c_function(LuaState* L, const char* name, polylua::lua50::lua_CFunction function)
{
    polylua::lua50::lua_pushcclosure(L, function, 0);
    lua_setglobal(L, name);
}

} // namespace  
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
    SECTION("C function yields from a JIT-compiled Lua function")
    {
        g_yield_call_count = 0;

        register_test_c_function(L, "yield_from_c", &jit_test_yield);

        constexpr char source[] = R"lua(
            yield_from_c()

            return 123
        )lua";

        const BytecodeChunk chunk = context.host->get_bytecode(source);

        REQUIRE_FALSE(chunk.code.empty());
        REQUIRE(contains_opcode(chunk, lua50::OP_CALL));

        // Keep the coroutine alive on the main state's stack.
        const int main_top = lua50::lua_gettop(L);

        lua50::lua_State* coroutine = lua50::lua_newthread(L);

        REQUIRE(coroutine != nullptr);

        const int load_status =
            lua50::luaL_loadbuffer(coroutine, source, sizeof(source) - 1, "=jit-c-yield");

        REQUIRE(load_status == 0);

        // First execution: the C function yields 42.
        const int first_status = lua50::lua_resume(coroutine, 0);

        REQUIRE(first_status == 0);

        CHECK(g_yield_call_count == 1);

        CHECK(lua50::lua_gettop(coroutine) == 1);
        CHECK(lua50::lua_tonumber(coroutine, -1) == 42.0);

        CHECK(context.host50->jit_compilation_count() >= 1);

        // Remove yielded values before resuming.
        lua50::lua_settop(coroutine, 0);

        // Resume without arguments.
        const int second_status = lua50::lua_resume(coroutine, 0);

        REQUIRE(second_status == 0);

        // The C function must not execute a second time.
        CHECK(g_yield_call_count == 1);

        // Execution must continue after yield_from_c().
        CHECK(lua50::lua_gettop(coroutine) == 1);
        CHECK(lua50::lua_tonumber(coroutine, -1) == 123.0);

        lua50::lua_settop(L, main_top);
    }

    SECTION("C function can enable return hooks while executing")
    {
        g_return_hook_count = 0;

        register_test_c_function(L, "enable_return_hook", &jit_test_enable_return_hook);

        constexpr char source[] = R"lua(
            enable_return_hook()

            return 123
        )lua";

        const int top = execute_jit(context, source, 1, 1);

        // Disable the hook before subsequent test operations.
        lua50::lua_sethook(L, nullptr, 0, 0);

        CHECK(lua50::lua_tonumber(L, top + 1) == 123.0);

        // At least the C function's return hook must have executed.
        CHECK(g_return_hook_count >= 1);

        lua50::lua_settop(L, top);
    }

    SECTION("C function can call a JIT-compiled Lua function")
    {
        g_nested_call_count = 0;

        register_test_c_function(L, "call_lua_from_c", &jit_test_call_lua);

        constexpr char source[] = R"lua(
            function nested_from_c(value)
                return value + 1
            end

            local result = call_lua_from_c(41)

            return result
        )lua";

        const BytecodeChunk chunk = context.host->get_bytecode(source);

        REQUIRE_FALSE(chunk.code.empty());
        REQUIRE(contains_opcode(chunk, lua50::OP_CALL));

        const int top = execute_jit(context, source, 1, 1);

        CHECK(g_nested_call_count == 1);

        CHECK(lua50::lua_tonumber(L, top + 1) == 42.0);

        // Outer chunk and nested_from_c should both be compiled.
        CHECK(context.host50->jit_compilation_count() >= 2);

        lua50::lua_settop(L, top);
    }
}
