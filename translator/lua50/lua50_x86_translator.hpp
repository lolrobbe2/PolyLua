// translator/lua50_x64_translator.hpp
#pragma once
#include <translator/translator_x64_base.hpp>
#include <core/lua50.hpp>

namespace polylua {

class Lua50X64Translator final : public AsmJitX64TranslatorBase
{
public:
    explicit Lua50X64Translator(asmjit::JitRuntime& runtime);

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
    bool           validate_chunk(const BytecodeChunk& chunk, std::string* out_error) const;

    private:
    // Common register operations
    asmjit::Error emit_move(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                            const asmjit::x86::Gp& shim, const asmjit::x86::Gp& ci, int dst,
                            int src);

    asmjit::Error emit_load_bool(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                 const asmjit::x86::Gp& shim, const asmjit::x86::Gp& ci, int dst,
                                 int value);

    asmjit::Error emit_load_nil(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                const asmjit::x86::Gp& shim, const asmjit::x86::Gp& ci, int first,
                                int last);

    asmjit::Error emit_get_upvalue(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                   const asmjit::x86::Gp& shim, const asmjit::x86::Gp& ci, int dst,
                                   int index);

    asmjit::Error emit_set_upvalue(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                   const asmjit::x86::Gp& shim, const asmjit::x86::Gp& ci, int src,
                                   int index);

    // Numeric RK operations
    asmjit::Error emit_load_rk(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                               const asmjit::x86::Gp& shim, const asmjit::x86::Gp& ci,
                               const BytecodeChunk& chunk, int operand,
                               const asmjit::x86::Vec& dst);

    asmjit::Error emit_binary_arithmetic(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                         const asmjit::x86::Gp& shim, const asmjit::x86::Gp& ci,
                                         const BytecodeChunk& chunk, lua50::OpCode op, int dst,
                                         int lhs, int rhs);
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

    asmjit::Error emit_call_instruction(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                        const asmjit::x86::Gp& shim, const asmjit::x86::Gp& ci,
                                        int base, int b, int c, int next_pc);
    asmjit::Error emit_get_table(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                 const asmjit::x86::Gp& shim, const asmjit::x86::Gp& ci, int dst,
                                 int table_reg, RuntimeOperandKind key_kind, uint32_t key_index,
                                 int next_pc);

    asmjit::Error emit_set_table(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                 const asmjit::x86::Gp& shim, const asmjit::x86::Gp& ci,
                                 int table_reg, RuntimeOperandKind key_kind, uint32_t key_index,
                                 RuntimeOperandKind value_kind, uint32_t value_index, int next_pc);

    asmjit::Error emit_get_upvalue(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                   const asmjit::x86::Gp& shim, const asmjit::x86::Gp& ci, int dst,
                                   uint32_t upvalue_index, int next_pc);
    asmjit::Error emit_set_upvalue(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                   const asmjit::x86::Gp& shim, const asmjit::x86::Gp& ci, int src,
                                   uint32_t upvalue_index, int next_pc);
};
} // namespace polylua
