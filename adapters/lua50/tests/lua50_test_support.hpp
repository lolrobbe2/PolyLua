#pragma once

#include <adapters/lua50/adapter_50.hpp>

#include <string>

namespace polylua::tests {

inline int load_and_pcall(lua50::lua_State* L, const char* source)
{
    const int status =
        lua50::luaL_loadbuffer(L, source, std::char_traits<char>::length(source), "=polylua-test");

    if (status != 0)
        return status;

    return lua50::lua_pcall(L, 0, LUA_MULTRET, 0);
}

} // namespace polylua::tests
