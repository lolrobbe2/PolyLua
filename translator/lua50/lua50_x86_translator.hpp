// translator/lua50_x64_translator.hpp
#pragma once
#include <translator/translator_base.hpp>

namespace polylua {

class Lua50X64Translator final : public AsmJitTranslatorBase
{
public:
    LuaVersion source_version() const noexcept override
    {
        return LuaVersion::Lua50;
    }
    TargetArch target_arch() const noexcept override
    {
        return TargetArch::X64;
    }

    CompiledLuaFn compile_jit(const BytecodeChunk& chunk,
                              std::string*         out_error = nullptr) override;
private:
    RuntimeOperand decode_rk(int operand);
    // Register access (uses existing RuntimeShim callbacks)
    asmjit::Error emit_load_register(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                     const asmjit::x86::Gp& shim, const asmjit::x86::Gp& ci,
                                     int reg, const asmjit::x86::Vec& dst);

    asmjit::Error emit_store_register(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                      const asmjit::x86::Gp& shim, const asmjit::x86::Gp& ci,
                                      int reg, const asmjit::x86::Vec& src);

    // Constant loading (embedded in generated machine code)
    asmjit::Error emit_load_constant(asmjit::x86::Compiler& cc, double value,
                                     const asmjit::x86::Vec& dst);

    // Arithmetic instruction emitters
    asmjit::Error emit_add(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& dst,
                           const asmjit::x86::Vec& lhs, const asmjit::x86::Vec& rhs);

    asmjit::Error emit_sub(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& dst,
                           const asmjit::x86::Vec& lhs, const asmjit::x86::Vec& rhs);

    asmjit::Error emit_mul(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& dst,
                           const asmjit::x86::Vec& lhs, const asmjit::x86::Vec& rhs);

    asmjit::Error emit_div(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& dst,
                           const asmjit::x86::Vec& lhs, const asmjit::x86::Vec& rhs);

    asmjit::Error emit_pow(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& dst,
                           const asmjit::x86::Vec& lhs, const asmjit::x86::Vec& rhs);

    asmjit::Error emit_unm(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& dst,
                           const asmjit::x86::Vec& src);
};
} // namespace polylua
