#include <core/polylua.hpp>

// 1. Pre-include standard C/C++ headers in the global namespace BEFORE opening `namespace polylua`
#include <cassert>
#include <cctype>
#include <cerrno>
#include <cfloat>
#include <climits>
#include <clocale>
#include <cmath>
#include <csetjmp>
#include <csignal>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

namespace polylua {
namespace lua50 {

// 2. Public & internal Lua 5.0 headers
#include <lua-5.0/lapi.h>
#include <lua-5.0/lauxlib.h>
#include <lua-5.0/lcode.h>
#include <lua-5.0/ldebug.h>
#include <lua-5.0/ldo.h>
#include <lua-5.0/lfunc.h>
#include <lua-5.0/lgc.h>
#include <lua-5.0/llex.h>
#include <lua-5.0/llimits.h>
#include <lua-5.0/lmem.h>
#include <lua-5.0/lobject.h>
#include <lua-5.0/lopcodes.h>
#include <lua-5.0/lparser.h>
#include <lua-5.0/lstate.h>
#include <lua-5.0/lstring.h>
#include <lua-5.0/ltable.h>
#include <lua-5.0/ltm.h>
#include <lua-5.0/lua.h>
#include <lua-5.0/lualib.h>
#include <lua-5.0/lundump.h>
#include <lua-5.0/lvm.h>
#include <lua-5.0/lzio.h>

// 3. Lua 5.0 core & standard library implementation files
#include <lua-5.0/lapi.c>
#include <lua-5.0/lauxlib.c>
#include <lua-5.0/lbaselib.c>
#include <lua-5.0/lcode.c>
#include <lua-5.0/ldblib.c>
#include <lua-5.0/ldebug.c>
#include <lua-5.0/ldo.c>
#include <lua-5.0/ldump.c>
#include <lua-5.0/lfunc.c>
#include <lua-5.0/lgc.c>
#include <lua-5.0/liolib.c>
#include <lua-5.0/llex.c>
#include <lua-5.0/lmathlib.c>
#include <lua-5.0/lmem.c>
#include <lua-5.0/loadlib.c>
#include <lua-5.0/lobject.c>
#include <lua-5.0/lopcodes.c>
#include <lua-5.0/lparser.c>
#include <lua-5.0/lstate.c>
#include <lua-5.0/lstring.c>
#include <lua-5.0/lstrlib.c>
#include <lua-5.0/ltable.c>
#include <lua-5.0/ltablib.c>
#include <lua-5.0/ltests.c>
#include <lua-5.0/ltm.c>
#include <lua-5.0/lundump.c>
#include <lua-5.0/lvm.c>
#include <lua-5.0/lzio.c>

} // namespace lua50

class Lua50Host final : public ILuaHost
{
public:
    Lua50Host() : L_(lua50::lua_open()) {}
    ~Lua50Host() override
    {
        if (L_)
            lua50::lua_close(L_);
    }

    std::vector<uint32_t> get_bytecode(std::string_view code) override
    {
        if (!L_ || lua50::luaL_loadbuffer(L_, code.data(), code.size(), "chunk") != 0) {
            if (L_)
                lua_pop(L_, 1); // macro from lua.h
            return {};
        }

        const lua50::Proto*   p = clvalue(L_->top - 1)->l.p;
        std::vector<uint32_t> bytecode(p->code, p->code + p->sizecode);

        lua_pop(L_, 1);
        return bytecode;
    }

private:
    lua50::lua_State* L_ = nullptr;
};

std::unique_ptr<ILuaHost> create_host(LuaVersion version)
{
    if (version == LuaVersion::Lua50) {
        return std::make_unique<Lua50Host>();
    }
    return nullptr;
}

} // namespace polylua
