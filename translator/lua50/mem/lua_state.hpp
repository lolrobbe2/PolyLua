#include <asmjit/x86.h>
#include <core/lua50.hpp>

namespace polylua {
    class LuaStateMem final {
public:
    explicit LuaStateMem(const asmjit::x86::Gp& L)
        : top(asmjit::x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, top)))),
          base(asmjit::x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, base)))),
          l_G(asmjit::x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, l_G)))),
          ci(asmjit::x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, ci)))),
          stack_last(asmjit::x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, stack_last)))),
          stack(asmjit::x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, stack)))),
          stacksize(asmjit::x86::dword_ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, stacksize)))),
          end_ci(asmjit::x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, end_ci)))),
          base_ci(asmjit::x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, base_ci)))),
          size_ci(asmjit::x86::word_ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, size_ci)))),
          nCcalls(asmjit::x86::word_ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, nCcalls)))),
          hookmask(asmjit::x86::byte_ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, hookmask)))),
          allowhook(asmjit::x86::byte_ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, allowhook)))),
          hookinit(asmjit::x86::byte_ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, hookinit)))),
          basehookcount(asmjit::x86::dword_ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, basehookcount)))),
          hookcount(asmjit::x86::dword_ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, hookcount)))),
          hook(asmjit::x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, hook)))),
          _gt(asmjit::x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, _gt)))),
          openupval(asmjit::x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, openupval)))),
          gclist(asmjit::x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, gclist)))),
          errorJmp(asmjit::x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, errorJmp)))),
          errfunc(asmjit::x86::qword_ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, errfunc))))
    {
    }

    const asmjit::x86::Mem top;
    const asmjit::x86::Mem base;
    const asmjit::x86::Mem l_G;
    const asmjit::x86::Mem ci;
    const asmjit::x86::Mem stack_last;
    const asmjit::x86::Mem stack;
    const asmjit::x86::Mem stacksize;
    const asmjit::x86::Mem end_ci;
    const asmjit::x86::Mem base_ci;
    const asmjit::x86::Mem size_ci;
    const asmjit::x86::Mem nCcalls;
    const asmjit::x86::Mem hookmask;
    const asmjit::x86::Mem allowhook;
    const asmjit::x86::Mem hookinit;
    const asmjit::x86::Mem basehookcount;
    const asmjit::x86::Mem hookcount;
    const asmjit::x86::Mem hook;
    const asmjit::x86::Mem _gt;
    const asmjit::x86::Mem openupval;
    const asmjit::x86::Mem gclist;
    const asmjit::x86::Mem errorJmp;
    const asmjit::x86::Mem errfunc;
};
}