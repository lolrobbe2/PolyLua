#pragma once

#include <asmjit/x86.h>
#include <translator/translator_base.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>

namespace polylua {

class AsmJitX64TranslatorBase : public AsmJitTranslatorBase
{
protected:
    explicit AsmJitX64TranslatorBase(asmjit::JitRuntime& runtime) : AsmJitTranslatorBase(runtime) {}

    template <typename... Args>
    asmjit::Error emit_runtime_call(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                    const asmjit::x86::Gp& shim, const asmjit::x86::Gp& ci,
                                    size_t callback_offset, const asmjit::FuncSignature& signature,
                                    asmjit::InvokeNode*& invoke, Args&&... args) const
    {
        using namespace asmjit;

        if (callback_offset > static_cast<size_t>(std::numeric_limits<int32_t>::max())) {
            return Error::kInvalidArgument;
        }

        x86::Gp callback = cc.new_gp_ptr();
        cc.mov(callback, x86::ptr(shim, static_cast<int32_t>(callback_offset)));
        cc.invoke(Out(invoke), callback, signature);

        invoke->set_arg(0, L);
        invoke->set_arg(1, ci);

        uint32_t index = 2;
        (invoke->set_arg(index++, std::forward<Args>(args)), ...);

        return Error::kOk;
    }

    template <typename... Args>
    asmjit::Error emit_pc_runtime_call(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                       const asmjit::x86::Gp& shim, const asmjit::x86::Gp& ci,
                                       int next_pc, size_t callback_offset,
                                       const asmjit::FuncSignature& signature,
                                       asmjit::InvokeNode*&         invoke, Args&&... args) const
    {
        using namespace asmjit;

        InvokeNode* save_pc_invoke = nullptr;
        Error       error = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, save_pc),
                                              FuncSignature::build<void, void*, void*, int>(),
                                              save_pc_invoke, Imm(next_pc));

        if (error != Error::kOk)
            return error;

        return emit_runtime_call(cc, L, shim, ci, callback_offset, signature, invoke,
                                 std::forward<Args>(args)...);
    }
};

} // namespace polylua
