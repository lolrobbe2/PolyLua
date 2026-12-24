#pragma once
#include <core/lua50_prelude.hpp>
namespace polylua::lua50 {
#include <lua-5.0/lauxlib.h>
#include <lua-5.0/lobject.h>  // Defines lu_byte and Instruction
#include <lua-5.0/lopcodes.h> // Must come AFTER lobject.h!
#include <lua-5.0/lstate.h>
#include <lua-5.0/llimits.h>
#include <lua-5.0/lvm.h>
#include <lua-5.0/lua.h>
#include <lua-5.0/ltm.h>
#include <lua-5.0/lstring.h>
#include <lua-5.0/ltable.h>
#include <lua-5.0/lfunc.h>
#include <lua-5.0/lgc.h>
constexpr OpCode get_opcode(Instruction i)
{
    return GET_OPCODE(i);
}
constexpr int get_arg_a(Instruction i)
{
    return GETARG_A(i);
}
constexpr int get_arg_b(Instruction i)
{
    return GETARG_B(i);
}
constexpr int get_arg_c(Instruction i)
{
    return GETARG_C(i);
}
constexpr int get_arg_bx(Instruction i)
{
    return GETARG_Bx(i);
}
constexpr int get_arg_sbx(Instruction i)
{
    return GETARG_sBx(i);
}
} // namespace polylua::lua50
