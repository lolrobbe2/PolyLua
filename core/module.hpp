#include "version.hpp"
#include <vector>
namespace polylua {
struct IRModule
{
    LuaVersion          source_version = LuaVersion::Lua50; // Which Lua version produced this
    int                 max_stack      = 0; // Number of virtual registers R(0)..R(N) needed
    std::vector<IRInst> insts;              // Linear list of normalized IR instructions
};
}