#pragma once

#include "../lua50_test_support.hpp"

#include <adapters/lua50/adapter_50.hpp>
#include <catch2/catch_test_macros.hpp>
#include <core/lua50.hpp>
#include <core/polylua.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>

namespace polylua::tests::jit {

inline int jit_test_set_metatable(lua50::lua_State* L)
{
    lua50::lua_pushvalue(L, 2);

    const int success = lua50::lua_setmetatable(L, 1);

    if (success == 0)
        return 0;

    lua50::lua_pushvalue(L, 1);
    return 1;
}

inline int jit_test_next(lua50::lua_State* L)
{
    lua50::lua_settop(L, 2);
    lua50::lua_pushvalue(L, 2);

    if (lua50::lua_next(L, 1) != 0)
        return 2;

    return 0;
}

inline int jit_test_native_add(lua50::lua_State* L)
{
    const lua50::lua_Number lhs = lua50::lua_tonumber(L, 1);
    const lua50::lua_Number rhs = lua50::lua_tonumber(L, 2);

    lua50::lua_pushnumber(L, lhs + rhs);
    return 1;
}

inline void register_test_global(lua50::lua_State* L, const char* name,
                                 lua50::lua_CFunction function)
{
    lua50::lua_pushcclosure(L, function, 0);
    lua50::lua_pushstring(L, name);
    lua50::lua_insert(L, -2);
    lua50::lua_settable(L, LUA_GLOBALSINDEX);
}

inline void register_jit_test_globals(lua50::lua_State* L)
{
    register_test_global(L, "set_mt", &jit_test_set_metatable);
    register_test_global(L, "next", &jit_test_next);
    register_test_global(L, "native_add", &jit_test_native_add);
}

inline bool contains_opcode(const BytecodeChunk& chunk, lua50::OpCode expected)
{
    for (const std::uint32_t encoded_instruction : chunk.code) {
        const lua50::Instruction instruction = static_cast<lua50::Instruction>(encoded_instruction);

        if (lua50::get_opcode(instruction) == expected)
            return true;
    }

    return false;
}

struct JitTestContext
{
    std::unique_ptr<ILuaHost> host;
    Lua50Host*                host50 = nullptr;
    lua50::lua_State*         L      = nullptr;

    explicit JitTestContext(std::uint32_t threshold)
        : host(create_host(LuaVersion::Lua50, threshold))
    {
        if (host == nullptr)
            return;

        host50 = dynamic_cast<Lua50Host*>(host.get());

        if (host50 == nullptr)
            return;

        L = static_cast<lua50::lua_State*>(host->native_state());
    }
};

inline int execute_jit(JitTestContext& context, const char* source, int expected_results,
                       std::size_t minimum_compilations)
{
    const int initial_top = lua50::lua_gettop(context.L);

    const int status = polylua::tests::load_and_pcall(context.L, source);

    const char* error_message = nullptr;

    if (status != 0)
        error_message = lua50::lua_tostring(context.L, -1);

    INFO("Lua execution status: " << status);
    INFO("Lua error: " << (error_message != nullptr ? error_message : "<none>"));
    INFO("JIT compilation count: " << context.host50->jit_compilation_count());
    INFO("Last JIT compilation error: " << context.host50->last_jit_error());

    REQUIRE(status == 0);

    REQUIRE(lua50::lua_gettop(context.L) - initial_top == expected_results);

    REQUIRE(context.host50->jit_compilation_count() >= minimum_compilations);

    return initial_top;
}

} // namespace polylua::tests::jit
