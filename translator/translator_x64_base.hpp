#pragma once

#include <asmjit/x86.h>
#include <translator/translator_base.hpp>
#include <cstddef>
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
        asmjit::Error err =
            cc.invoke(asmjit::Out(invoke),
                      asmjit::x86::ptr(shim, static_cast<int32_t>(callback_offset)), signature);

        if (err != asmjit::kErrorOk)
            return err;

        invoke->set_arg(0, L);
        invoke->set_arg(1, ci);

        uint32_t index = 2;

        (invoke->set_arg(index++, std::forward<Args>(args)), ...);

        return asmjit::kErrorOk;
    }
};

} // namespace polylua