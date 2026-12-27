#include <asmjit/x86.h>
#include <core/lua50.hpp>
namespace polylua {
class LuaCallInfoMem final {
public:
    explicit LuaCallInfoMem(const asmjit::x86::Gp& ci)
        : base(asmjit::x86::qword_ptr(
              ci, static_cast<int32_t>(offsetof(lua50::CallInfo, base)))),
          top(asmjit::x86::qword_ptr(
              ci, static_cast<int32_t>(offsetof(lua50::CallInfo, top)))),
          state(asmjit::x86::dword_ptr(
              ci, static_cast<int32_t>(offsetof(lua50::CallInfo, state)))),
          savedpc(asmjit::x86::qword_ptr(
              ci, static_cast<int32_t>(offsetof(lua50::CallInfo, u))))
    {
    }

    const asmjit::x86::Mem base;
    const asmjit::x86::Mem top;
    const asmjit::x86::Mem state;
    const asmjit::x86::Mem savedpc;
};
}