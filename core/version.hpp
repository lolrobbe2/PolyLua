#include <cstdint>
namespace polylua {
    enum class LuaVersion : std::uint8_t
    {
        Lua50 = 50,
        Lua51 = 51,
        Lua54 = 54
    };
}