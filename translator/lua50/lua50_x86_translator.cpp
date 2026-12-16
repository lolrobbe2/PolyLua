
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

        int a = lua50::get_arg_a(inst);
        int b = lua50::get_arg_b(inst);
        int c = lua50::get_arg_c(inst);

        switch (op) {
        case lua50::OP_MOVE: {
            break;
        }

        case lua50::OP_LOADK: {
            break;
        }

        case lua50::OP_LOADBOOL: {
            break;
        }

        case lua50::OP_LOADNIL: {
            break;
        }

        case lua50::OP_GETUPVAL: {
            break;
        }

        case lua50::OP_GETGLOBAL: {
            break;
        }

        case lua50::OP_GETTABLE: {
            break;
        }

        case lua50::OP_SETGLOBAL: {
            break;
        }

        case lua50::OP_SETUPVAL: {
            break;
        }

        case lua50::OP_SETTABLE: {
            break;
        }

        case lua50::OP_NEWTABLE: {
            break;
        }

        case lua50::OP_SELF: {
            break;
        }

        case lua50::OP_ADD: {
            break;
        }

        case lua50::OP_SUB: {
            break;
        }

        case lua50::OP_MUL: {
            break;
        }

        case lua50::OP_DIV: {
            break;
        }

        case lua50::OP_POW: {
            break;
        }

        case lua50::OP_UNM: {
            break;
        }

        case lua50::OP_NOT: {
            break;
        }

        case lua50::OP_CONCAT: {
            break;
        }

        case lua50::OP_JMP: {
            break;
        }

        case lua50::OP_EQ: {
            break;
        }

        case lua50::OP_LT: {
            break;
        }

        case lua50::OP_LE: {
            break;
        }

        case lua50::OP_TEST: {
            break;
        }

        case lua50::OP_CALL: {
            break;
        }

        case lua50::OP_TAILCALL: {
            break;
        }

        case lua50::OP_RETURN: {
            break;
        }

        case lua50::OP_FORLOOP: {
            break;
        }

        case lua50::OP_TFORLOOP: {
            break;
        }

        case lua50::OP_TFORPREP: {
            break;
        }

        case lua50::OP_SETLIST: {
            break;
        }

        case lua50::OP_SETLISTO: {
            break;
        }

        case lua50::OP_CLOSE: {
            break;
        }

        case lua50::OP_CLOSURE: {
            break;
        }

        default: {
            if (out_error)
                *out_error = "Invalid Lua 5.0 opcode";

            return nullptr;
        }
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