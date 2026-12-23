#pragma once

#include <asmjit/x86.h>
#include <translator/translator_base.hpp>
#include <cstddef>
#include <utility>
#include <limits>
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

        // Load the callback pointer from RuntimeShim.
        x86::Gp callback = cc.new_gp_ptr();

        Error err = cc.mov(callback, x86::ptr(shim, static_cast<int32_t>(callback_offset)));

        if (err != kErrorOk)
            return err;

        // Create indirect function invocation.
        err = cc.invoke(Out(invoke), callback, signature);

        if (err != kErrorOk)
            return err;

        // Common arguments.
        invoke->set_arg(0, L);
        invoke->set_arg(1, ci);

        // Callback-specific arguments.
        uint32_t index = 2;

        (invoke->set_arg(index++, std::forward<Args>(args)), ...);

        return kErrorOk;
    }
};

} // namespace polylua