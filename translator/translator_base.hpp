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
            m_runtime.release(fn);
        }
    }

protected:
    explicit AsmJitTranslatorBase(asmjit::JitRuntime& runtime) : m_runtime(runtime) {}
    asmjit::JitRuntime& m_runtime;
};

} // namespace polylua