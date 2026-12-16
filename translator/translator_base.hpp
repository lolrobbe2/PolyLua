#pragma once

#include <asmjit/x86.h>
#include <core/polylua.hpp>

namespace polylua {

class AsmJitTranslatorBase : public IBytecodeTranslator
{
public:
    void release_jit(CompiledLuaFn fn) override
    {
        if (fn) {
            rt_.release(fn);
        }
    }

protected:
    asmjit::JitRuntime rt_;
};

} // namespace polylua