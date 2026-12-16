#include <core/polylua.hpp>

// Standard C headers in global namespace BEFORE opening `namespace polylua`
#include <cassert>
#include <cctype>
#include <cerrno>
#include <cfloat>
#include <climits>
#include <clocale>
#include <cmath>
#include <csetjmp>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <core/lua50.hpp>
namespace polylua {
namespace lua50 {

// Minimal Lua 5.0 core (Parser, Compiler, VM, GC, and luaL_loadbuffer)
#include <lua-5.0/lapi.c>
#include <lua-5.0/lauxlib.c>
#include <lua-5.0/lcode.c>
#include <lua-5.0/ldebug.c>
#include <lua-5.0/ldo.c>
#include <lua-5.0/ldump.c>
#include <lua-5.0/lfunc.c>
#include <lua-5.0/lgc.c>
#include <lua-5.0/llex.c>
#include <lua-5.0/lmem.c>
#include <lua-5.0/lobject.c>
#include <lua-5.0/lopcodes.c>
#include <lua-5.0/lparser.c>
#include <lua-5.0/lstate.c>
#include <lua-5.0/lstring.c>
#include <lua-5.0/ltable.c>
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

    LuaVersion version() const noexcept override
    {
        return LuaVersion::Lua50;
    }

    BytecodeChunk get_bytecode(std::string_view code) override
    {
        if (!L_ || lua50::luaL_loadbuffer(L_, code.data(), code.size(), "chunk") != 0) {
            if (L_)
                lua_pop(L_, 1);
            return {};
        }

        const lua50::Proto*   p = clvalue(L_->top - 1)->l.p;
        std::vector<uint32_t> bytecode(p->code, p->code + p->sizecode);

        lua_pop(L_, 1);
        return BytecodeChunk {LuaVersion::Lua50, 0,0, bytecode};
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
