
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <core/lua50.hpp>
#include <translator/lua50/lua50_x86_translator.hpp>

namespace polylua {

CompiledLuaFn Lua50X64Translator::compile_jit(const BytecodeChunk& chunk, std::string* out_error)
{
    using namespace asmjit;

    if (chunk.version != LuaVersion::Lua50) {
        if (out_error)
            *out_error = "Lua50X64Translator received non-Lua50 bytecode";

        return nullptr;
    }

    CodeHolder code;

    if (Error err = code.init(rt_.environment()); err != kErrorOk) {
        if (out_error)
            *out_error = stringify_error(err);

        return nullptr;
    }

    x86::Compiler cc(&code);

    FuncNode* func = cc.add_func(FuncSignature::build<void, void*, const RuntimeShim*, void*>());

    // Create virtual registers representing the function arguments.
    x86::Gp L    = cc.new_gp_ptr("L");
    x86::Gp shim = cc.new_gp_ptr("shim");
    x86::Gp ci   = cc.new_gp_ptr("ci");

    // Tell AsmJit which function argument belongs to which register.
    func->set_arg(0, L);
    func->set_arg(1, shim);
    func->set_arg(2, ci);

    for (size_t pc = 0; pc < chunk.code.size(); ++pc) {
        lua50::Instruction inst = chunk.code[pc];

        lua50::OpCode op = lua50::get_opcode(inst);

        int a  = lua50::get_arg_a(inst);
        int b  = lua50::get_arg_b(inst);
        int c  = lua50::get_arg_c(inst);
        int bx = lua50::get_arg_bx(inst);

        Error err = kErrorOk;

        switch (op) {
        case lua50::OP_MOVE: {
            err = emit_move(cc, L, shim, ci, a, b);
            break;
        }

        case lua50::OP_LOADK: {
            InvokeNode* invoke = nullptr;

            err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, load_constant),
                                    FuncSignature::build<void, void*, void*, int, int>(), invoke,
                                    Imm(a), Imm(bx));

            break;
        }

        case lua50::OP_LOADBOOL: {
            err = emit_load_bool(cc, L, shim, ci, a, b);

            // C != 0 skips the next bytecode instruction.
            // This simple handling is only valid before implementing
            // general branch-target labels.
            if (err == kErrorOk && c != 0)
                ++pc;

            break;
        }

        case lua50::OP_LOADNIL: {
            err = emit_load_nil(cc, L, shim, ci, a, b);
            break;
        }

        case lua50::OP_GETUPVAL: {
            InvokeNode* invoke = nullptr;

            err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, get_upvalue),
                                    FuncSignature::build<void, void*, void*, int, int>(), invoke,
                                    Imm(a), Imm(b));

            break;
        }

        case lua50::OP_SETUPVAL: {
            InvokeNode* invoke = nullptr;

            err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, set_upvalue),
                                    FuncSignature::build<void, void*, void*, int, int>(), invoke,
                                    Imm(a), Imm(b));

            break;
        }

        case lua50::OP_ADD:
        case lua50::OP_SUB:
        case lua50::OP_MUL:
        case lua50::OP_DIV:
        case lua50::OP_POW: {
            err = emit_binary_arithmetic(cc, L, shim, ci, chunk, op, a, b, c);

            break;
        }

        case lua50::OP_UNM: {
            x86::Vec src = cc.new_xmm_sd();
            x86::Vec dst = cc.new_xmm_sd();

            err = emit_load_register(cc, L, shim, ci, b, src);

            if (err == kErrorOk)
                err = emit_unm(cc, dst, src);

            if (err == kErrorOk)
                err = emit_store_register(cc, L, shim, ci, a, dst);

            break;
        }

        case lua50::OP_NOT: {
            x86::Gp truth = cc.new_gp32();

            InvokeNode* invoke = nullptr;

            err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, is_truthy),
                                    FuncSignature::build<int, void*, void*, int>(), invoke, Imm(b));

            if (err != kErrorOk)
                break;

            invoke->set_ret(0, truth);

            err = cc.xor_(truth, Imm(1));

            if (err != kErrorOk)
                break;

            invoke = nullptr;

            err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, set_boolean),
                                    FuncSignature::build<void, void*, void*, int, int>(), invoke,
                                    Imm(a), truth);

            break;
        }

        case lua50::OP_CLOSE: {
            InvokeNode* invoke = nullptr;

            err =
                emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, close_upvalues),
                                  FuncSignature::build<void, void*, void*, int>(), invoke, Imm(a));

            break;
        }

        case lua50::OP_RETURN: {
            InvokeNode* invoke = nullptr;

            int nresults = (b == 0) ? -1 : b - 1;

            err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, ret),
                                    FuncSignature::build<void, void*, void*, int, int>(), invoke,
                                    Imm(a), Imm(nresults));

            if (err == kErrorOk)
                err = cc.ret();

            break;
        }

        default: {
            if (out_error)
                *out_error = "Unsupported Lua 5.0 opcode";

            return nullptr;
        }
        }

        if (err != kErrorOk) {
            if (out_error)
                *out_error = stringify_error(err);

            return nullptr;
        }
    }

    cc.ret();
    cc.end_func();

    if (Error err = cc.finalize(); err != kErrorOk) {
        if (out_error)
            *out_error = stringify_error(err);

        return nullptr;
    }

    CompiledLuaFn fn = nullptr;

    if (Error err = rt_.add(&fn, &code); err != kErrorOk) {
        if (out_error)
            *out_error = stringify_error(err);

        return nullptr;
    }

    return fn;
}

RuntimeOperand Lua50X64Translator::decode_rk(int operand)
{
    if (operand < 0 || operand > 0x1FF)
        return {};

    if (operand < MAXSTACK) {
        return {RuntimeOperandKind::Register, static_cast<uint32_t>(operand)};
    }

    return {RuntimeOperandKind::Constant, static_cast<uint32_t>(operand - MAXSTACK)};
}

asmjit::Error Lua50X64Translator::emit_move(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                            const asmjit::x86::Gp& shim, const asmjit::x86::Gp& ci,
                                            int dst, int src)
{
    using namespace asmjit;

    InvokeNode* invoke = nullptr;

    return emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, move),
                             FuncSignature::build<void, void*, void*, int, int>(), invoke, Imm(dst),
                             Imm(src));
}
asmjit::Error Lua50X64Translator::emit_load_bool(asmjit::x86::Compiler& cc,
                                                 const asmjit::x86::Gp& L,
                                                 const asmjit::x86::Gp& shim,
                                                 const asmjit::x86::Gp& ci, int dst, int value)
{
    using namespace asmjit;

    InvokeNode* invoke = nullptr;

    return emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, set_boolean),
                             FuncSignature::build<void, void*, void*, int, int>(), invoke, Imm(dst),
                             Imm(value));
}
asmjit::Error Lua50X64Translator::emit_load_nil(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                                const asmjit::x86::Gp& shim,
                                                const asmjit::x86::Gp& ci, int first, int last)
{
    using namespace asmjit;

    InvokeNode* invoke = nullptr;

    return emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, set_nil_range),
                             FuncSignature::build<void, void*, void*, int, int>(), invoke,
                             Imm(first), Imm(last));
}
asmjit::Error
Lua50X64Translator::emit_binary_arithmetic(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                           const asmjit::x86::Gp& shim, const asmjit::x86::Gp& ci,
                                           const BytecodeChunk& chunk, lua50::OpCode op,
                                           int dst_reg, int lhs_operand, int rhs_operand)
{
    using namespace asmjit;

    x86::Vec lhs = cc.new_xmm_sd();
    x86::Vec rhs = cc.new_xmm_sd();
    x86::Vec dst = cc.new_xmm_sd();

    RuntimeOperand lhs_decoded = decode_rk(lhs_operand);
    RuntimeOperand rhs_decoded = decode_rk(rhs_operand);

    Error err = kErrorOk;

    // Load left operand.
    if (lhs_decoded.kind == RuntimeOperandKind::Register) {
        err = emit_load_register(cc, L, shim, ci, static_cast<int>(lhs_decoded.index), lhs);
    } else if (lhs_decoded.kind == RuntimeOperandKind::Constant) {
        if (lhs_decoded.index >= chunk.constants.size())
            return asmjit::Error::kInvalidArgument;

        const double* number = std::get_if<double>(&chunk.constants[lhs_decoded.index]);

        if (number == nullptr)
            return asmjit::Error::kInvalidArgument;

        err = emit_load_constant(cc, *number, lhs);
    } else {
        return asmjit::Error::kInvalidArgument;
    }

    if (err != kErrorOk)
        return err;

    // Load right operand.
    if (rhs_decoded.kind == RuntimeOperandKind::Register) {
        err = emit_load_register(cc, L, shim, ci, static_cast<int>(rhs_decoded.index), rhs);
    } else if (rhs_decoded.kind == RuntimeOperandKind::Constant) {
        if (rhs_decoded.index >= chunk.constants.size())
            return asmjit::Error::kInvalidArgument;

        const double* number = std::get_if<double>(&chunk.constants[rhs_decoded.index]);

        if (number == nullptr)
            return asmjit::Error::kInvalidArgument;

        err = emit_load_constant(cc, *number, rhs);
    } else {
        return asmjit::Error::kInvalidArgument;
    }

    if (err != kErrorOk)
        return err;

    // Emit native x64 arithmetic.
    switch (op) {
    case lua50::OP_ADD:
        err = emit_add(cc, dst, lhs, rhs);
        break;

    case lua50::OP_SUB:
        err = emit_sub(cc, dst, lhs, rhs);
        break;

    case lua50::OP_MUL:
        err = emit_mul(cc, dst, lhs, rhs);
        break;

    case lua50::OP_DIV:
        err = emit_div(cc, dst, lhs, rhs);
        break;

    case lua50::OP_POW:
        err = emit_pow(cc, dst, lhs, rhs);
        break;

    default:
        return asmjit::Error::kInvalidArgument;
    }

    if (err != kErrorOk)
        return err;

    return emit_store_register(cc, L, shim, ci, dst_reg, dst);
}
#pragma region ASMJIT_EMIT
asmjit::Error Lua50X64Translator::emit_load_register(asmjit::x86::Compiler& cc,
                                                     const asmjit::x86::Gp& L,
                                                     const asmjit::x86::Gp& shim,
                                                     const asmjit::x86::Gp& ci, int reg,
                                                     const asmjit::x86::Vec& dst)
{
    using namespace asmjit;

    InvokeNode* invoke = nullptr;

    Error err = cc.invoke(Out(invoke), x86::ptr(shim, offsetof(RuntimeShim, get_num)),
                          FuncSignature::build<double, void*, void*, int>());

    if (err != kErrorOk)
        return err;

    invoke->set_arg(0, L);
    invoke->set_arg(1, ci);
    invoke->set_arg(2, Imm(reg));

    invoke->set_ret(0, dst);

    return kErrorOk;
}
asmjit::Error Lua50X64Translator::emit_store_register(asmjit::x86::Compiler& cc,
                                                      const asmjit::x86::Gp& L,
                                                      const asmjit::x86::Gp& shim,
                                                      const asmjit::x86::Gp& ci, int reg,
                                                      const asmjit::x86::Vec& src)
{
    using namespace asmjit;

    InvokeNode* invoke = nullptr;

    Error err = cc.invoke(Out(invoke), x86::ptr(shim, offsetof(RuntimeShim, set_num)),
                          FuncSignature::build<void, void*, void*, int, double>());

    if (err != kErrorOk)
        return err;

    invoke->set_arg(0, L);
    invoke->set_arg(1, ci);
    invoke->set_arg(2, Imm(reg));
    invoke->set_arg(3, src);

    return kErrorOk;
}
asmjit::Error Lua50X64Translator::emit_load_constant(asmjit::x86::Compiler& cc, double value,
                                                     const asmjit::x86::Vec& dst)
{
    using namespace asmjit;

    x86::Mem constant = cc.new_double_const(ConstPoolScope::kLocal, value);

    return cc.movsd(dst, constant);
}
#pragma MATH
asmjit::Error Lua50X64Translator::emit_add(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& dst,
                                           const asmjit::x86::Vec& lhs, const asmjit::x86::Vec& rhs)
{
    asmjit::Error err = cc.movsd(dst, lhs);

    if (err != asmjit::kErrorOk)
        return err;

    return cc.addsd(dst, rhs);
}
asmjit::Error Lua50X64Translator::emit_sub(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& dst,
                                           const asmjit::x86::Vec& lhs, const asmjit::x86::Vec& rhs)
{
    asmjit::Error err = cc.movsd(dst, lhs);

    if (err != asmjit::kErrorOk)
        return err;

    return cc.subsd(dst, rhs);
}
asmjit::Error Lua50X64Translator::emit_mul(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& dst,
                                           const asmjit::x86::Vec& lhs, const asmjit::x86::Vec& rhs)
{
    asmjit::Error err = cc.movsd(dst, lhs);

    if (err != asmjit::kErrorOk)
        return err;

    return cc.mulsd(dst, rhs);
}
asmjit::Error Lua50X64Translator::emit_div(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& dst,
                                           const asmjit::x86::Vec& lhs, const asmjit::x86::Vec& rhs)
{
    asmjit::Error err = cc.movsd(dst, lhs);

    if (err != asmjit::kErrorOk)
        return err;

    return cc.divsd(dst, rhs);
}
asmjit::Error Lua50X64Translator::emit_pow(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& dst,
                                           const asmjit::x86::Vec& lhs, const asmjit::x86::Vec& rhs)
{
    using namespace asmjit;

    using PowFunction = double (*)(double, double);

    const PowFunction pow_function = static_cast<PowFunction>(&std::pow);

    const uint64_t target = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(pow_function));

    InvokeNode* invoke = nullptr;

    Error err = cc.invoke(Out(invoke), target, FuncSignature::build<double, double, double>());

    if (err != kErrorOk)
        return err;

    invoke->set_arg(0, lhs);
    invoke->set_arg(1, rhs);

    invoke->set_ret(0, dst);

    return kErrorOk;
}
asmjit::Error Lua50X64Translator::emit_unm(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& dst,
                                           const asmjit::x86::Vec& src)
{
    using namespace asmjit;

    static constexpr uint64_t sign_mask[2] = {0x8000000000000000ULL, 0};

    x86::Mem mask = cc.new_const(ConstPoolScope::kLocal, sign_mask, sizeof(sign_mask));

    Error err = cc.movsd(dst, src);

    if (err != kErrorOk)
        return err;

    return cc.xorpd(dst, mask);
}
#pragma endregion
#pragma endregion
} // namespace polylua