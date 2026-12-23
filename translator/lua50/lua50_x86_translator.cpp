
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <core/lua50.hpp>
#include <translator/lua50/lua50_x86_translator.hpp>

namespace polylua {
namespace {

static_assert(std::is_standard_layout_v<lua50::TObject>);
static_assert(std::is_standard_layout_v<lua50::lua_State>);
static_assert(sizeof(lua50::lua_Number) == sizeof(double));

asmjit::Error emit_register_address(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L, int reg,
                                    asmjit::x86::Gp& address)
{
    using namespace asmjit;

    if (reg < 0)
        return Error::kInvalidArgument;

    const std::size_t offset = static_cast<std::size_t>(reg) * sizeof(lua50::TObject);

    if (offset > static_cast<std::size_t>(std::numeric_limits<int32_t>::max())) {
        return Error::kInvalidArgument;
    }

    x86::Gp base = cc.new_gp_ptr();
    address      = cc.new_gp_ptr();

    Error err = cc.mov(base, x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, base))));

    if (err != kErrorOk)
        return err;

    return cc.lea(address, x86::ptr(base, static_cast<int32_t>(offset)));
}


bool needs_pc_update(lua50::OpCode op) noexcept
{
    switch (op) {
    // Native instructions that cannot invoke Lua runtime code.
    case lua50::OP_MOVE:
    case lua50::OP_LOADK:
    case lua50::OP_LOADBOOL:
    case lua50::OP_LOADNIL:
    case lua50::OP_ADD:
    case lua50::OP_SUB:
    case lua50::OP_MUL:
    case lua50::OP_DIV:
    case lua50::OP_POW:
    case lua50::OP_UNM:
    case lua50::OP_NOT:
    case lua50::OP_JMP:
    case lua50::OP_FORLOOP:
        return false;

    default:
        return true;
    }
}
} // namespace
Lua50X64Translator::Lua50X64Translator(asmjit::JitRuntime& runtime)
    : AsmJitX64TranslatorBase(runtime)
{
}

CompiledLuaFn Lua50X64Translator::compile_jit(const BytecodeChunk& chunk, std::string* out_error)
{
    using namespace asmjit;

    if (chunk.version != LuaVersion::Lua50) {
        if (out_error)
            *out_error = "Lua50X64Translator received non-Lua50 bytecode";

        return nullptr;
    }

    CodeHolder code;

    if (Error err = code.init(m_runtime.environment()); err != kErrorOk) {
        if (out_error)
            *out_error = stringify_error(err);

        return nullptr;
    }

    x86::Compiler cc(&code);

    FuncNode* func = nullptr;

    Error err =
        cc.add_func_node(Out(func), FuncSignature::build<void*, void*, const void*, void*>());

    if (err != Error::kOk || func == nullptr) {
        if (out_error) {
            *out_error = std::string("Failed to create AsmJit function: ") + stringify_error(err);
        }

        return nullptr;
    }
    // Create virtual registers representing the function arguments.
    x86::Gp L    = cc.new_gp_ptr("L");
    x86::Gp shim = cc.new_gp_ptr("shim");
    x86::Gp ci   = cc.new_gp_ptr("ci");

    // Tell AsmJit which function argument belongs to which register.
    func->set_arg(0, L);
    func->set_arg(1, shim);
    func->set_arg(2, ci);

    std::vector<asmjit::Label> labels;
    labels.reserve(chunk.code.size() + 1);

    for (size_t i = 0; i <= chunk.code.size(); ++i)
        labels.push_back(cc.new_label());

   for (size_t pc = 0; pc < chunk.code.size(); ++pc) {
        err = cc.bind(labels[pc]);

        if (err != kErrorOk) {
            if (out_error)
                *out_error = stringify_error(err);

            return nullptr;
        }

        const lua50::Instruction inst = chunk.code[pc];
        const lua50::OpCode      op   = lua50::get_opcode(inst);

        // Native FORLOOP doesn't need a PC update.
        // Its fallback will update the PC immediately before
        // entering the Lua runtime callback.
        if (needs_pc_update(op)) {
            InvokeNode* invoke = nullptr;

            err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, save_pc),
                                    FuncSignature::build<void, void*, void*, int>(), invoke,
                                    Imm(static_cast<int>(pc + 1)));

            if (err != kErrorOk) {
                if (out_error)
                    *out_error = stringify_error(err);

                return nullptr;
            }
        }

        const int a  = lua50::get_arg_a(inst);
        const int b  = lua50::get_arg_b(inst);
        const int c  = lua50::get_arg_c(inst);
        const int bx = lua50::get_arg_bx(inst);

        err = kErrorOk;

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

            if (err == Error::kOk && c != 0) {
                const size_t target = pc + 2;

                if (target >= labels.size())
                    err = Error::kInvalidArgument;
                else
                    err = cc.jmp(labels[target]);
            }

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
        case lua50::OP_CALL: {
            InvokeNode* invoke = nullptr;

            err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, call),
                                    FuncSignature::build<void, void*, void*, int, int, int, int>(),
                                    invoke, Imm(a), Imm(b), Imm(c), Imm(static_cast<int>(pc + 1)));

            break;
        }
        case lua50::OP_TAILCALL: {
            InvokeNode* invoke = nullptr;
            x86::Gp     result = cc.new_gp_ptr();

            err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, tail_call),
                                    FuncSignature::build<void*, void*, void*, int, int, int, int>(),
                                    invoke, Imm(a), Imm(b), Imm(c), Imm(static_cast<int>(pc + 1)));

            if (err == kErrorOk) {
                invoke->set_ret(0, result);
                err = cc.mov(x86::rax, result);
            }

            if (err == kErrorOk)
                err = cc.ret();

            break;
        }
        case lua50::OP_RETURN: {
            InvokeNode* invoke = nullptr;
            x86::Gp     result = cc.new_gp_ptr();

            const int nresults = (b == 0) ? -1 : b - 1;

            err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, ret),
                                    FuncSignature::build<void*, void*, void*, int, int, int>(),
                                    invoke, Imm(a), Imm(nresults), Imm(static_cast<int>(pc + 1)));

            if (err == kErrorOk) {
                invoke->set_ret(0, result);
                err = cc.mov(x86::rax, result);
            }

            if (err == kErrorOk)
                err = cc.ret();

            break;
        }

        case lua50::OP_FORLOOP: {
            const int sbx    = bx - MAXARG_sBx;
            const int target = static_cast<int>(pc) + 1 + sbx;

            // R(A), R(A + 1), R(A + 2) must exist.
            if (a + 2 >= chunk.max_stack || target < 0 ||
                target > static_cast<int>(chunk.code.size())) {
                err = Error::kInvalidArgument;
                break;
            }

            // Control-flow labels.
            Label fallback      = cc.new_label();
            Label positive_step = cc.new_label();
            Label continue_loop = cc.new_label();
            Label done          = cc.new_label();

            // Synthetic translator tests pass nullptr as the Lua state.
            err = cc.test(L, L);

            if (err != kErrorOk)
                break;

            err = cc.jz(fallback);

            if (err != kErrorOk)
                break;

            // Load the current Lua register base.
            x86::Gp register_base = cc.new_gp_ptr();

            err = cc.mov(register_base,
                         x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, base))));

            if (err != kErrorOk)
                break;

            // Calculate addresses of R(A), R(A + 1), R(A + 2).
            x86::Gp index_address = cc.new_gp_ptr();
            x86::Gp limit_address = cc.new_gp_ptr();
            x86::Gp step_address  = cc.new_gp_ptr();

            const int register_offset = a * static_cast<int>(sizeof(lua50::TObject));

            err = cc.lea(index_address, x86::ptr(register_base, register_offset));

            if (err != kErrorOk)
                break;

            err = cc.lea(limit_address,
                         x86::ptr(register_base,
                                  register_offset + static_cast<int>(sizeof(lua50::TObject))));

            if (err != kErrorOk)
                break;

            err = cc.lea(step_address,
                         x86::ptr(register_base,
                                  register_offset + 2 * static_cast<int>(sizeof(lua50::TObject))));

            if (err != kErrorOk)
                break;

            // --------------------------------------------------------
            // Verify that all operands are already numbers.
            // --------------------------------------------------------

            x86::Gp type = cc.new_gp32();

            const int type_offset = static_cast<int>(offsetof(lua50::TObject, tt));

            err = cc.mov(type, x86::dword_ptr(index_address, type_offset));

            if (err != kErrorOk)
                break;

            err = cc.cmp(type, Imm(LUA_TNUMBER));

            if (err != kErrorOk)
                break;

            err = cc.jne(fallback);

            if (err != kErrorOk)
                break;

            err = cc.mov(type, x86::dword_ptr(limit_address, type_offset));

            if (err != kErrorOk)
                break;

            err = cc.cmp(type, Imm(LUA_TNUMBER));

            if (err != kErrorOk)
                break;

            err = cc.jne(fallback);

            if (err != kErrorOk)
                break;

            err = cc.mov(type, x86::dword_ptr(step_address, type_offset));

            if (err != kErrorOk)
                break;

            err = cc.cmp(type, Imm(LUA_TNUMBER));

            if (err != kErrorOk)
                break;

            err = cc.jne(fallback);

            if (err != kErrorOk)
                break;

            // --------------------------------------------------------
            // Native numeric FORLOOP.
            // --------------------------------------------------------

            x86::Vec index = cc.new_xmm_sd();
            x86::Vec limit = cc.new_xmm_sd();
            x86::Vec step  = cc.new_xmm_sd();
            x86::Vec zero  = cc.new_xmm_sd();

            const int number_offset = static_cast<int>(offsetof(lua50::TObject, value));

            // Load R(A), R(A + 1), R(A + 2).
            err = cc.movsd(index, x86::qword_ptr(index_address, number_offset));

            if (err != kErrorOk)
                break;

            err = cc.movsd(limit, x86::qword_ptr(limit_address, number_offset));

            if (err != kErrorOk)
                break;

            err = cc.movsd(step, x86::qword_ptr(step_address, number_offset));

            if (err != kErrorOk)
                break;

            // index = index + step
            err = cc.addsd(index, step);

            if (err != kErrorOk)
                break;

            // zero = 0.0
            err = cc.xorpd(zero, zero);

            if (err != kErrorOk)
                break;

            // if (step > 0)
            err = cc.ucomisd(step, zero);

            if (err != kErrorOk)
                break;

            err = cc.ja(positive_step);

            if (err != kErrorOk)
                break;

            // --------------------------------------------------------
            // Non-positive step:
            //
            // if (index >= limit)
            //     continue_loop
            // --------------------------------------------------------

            err = cc.ucomisd(index, limit);

            if (err != kErrorOk)
                break;

            err = cc.jae(continue_loop);

            if (err != kErrorOk)
                break;

            err = cc.jmp(done);

            if (err != kErrorOk)
                break;

            // --------------------------------------------------------
            // Positive step:
            //
            // if (index <= limit)
            //     continue_loop
            //
            // JP handles unordered comparisons (NaN).
            // --------------------------------------------------------

            err = cc.bind(positive_step);

            if (err != kErrorOk)
                break;

            err = cc.ucomisd(index, limit);

            if (err != kErrorOk)
                break;

            // NaN must never satisfy the comparison.
            err = cc.jp(done);

            if (err != kErrorOk)
                break;

            err = cc.jbe(continue_loop);

            if (err != kErrorOk)
                break;

            err = cc.jmp(done);

            if (err != kErrorOk)
                break;

            // --------------------------------------------------------
            // Update index and jump back to the loop body.
            // --------------------------------------------------------

            err = cc.bind(continue_loop);

            if (err != kErrorOk)
                break;

            err = cc.movsd(x86::qword_ptr(index_address, number_offset), index);

            if (err != kErrorOk)
                break;

            err = cc.jmp(labels[static_cast<size_t>(target)]);

            if (err != kErrorOk)
                break;

            // --------------------------------------------------------
            // Lua fallback.
            //
            // Handles numeric strings and invalid operands using
            // the existing Lua runtime implementation.
            // --------------------------------------------------------

           err = cc.bind(fallback);

            if (err != kErrorOk)
                break;

            // Only update PC when entering the runtime fallback.
            InvokeNode* save_pc_invoke = nullptr;

            err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, save_pc),
                                    FuncSignature::build<void, void*, void*, int>(), save_pc_invoke,
                                    Imm(static_cast<int>(pc + 1)));

            if (err != kErrorOk)
                break;

            // Existing Lua FORLOOP fallback.
            InvokeNode* invoke    = nullptr;
            x86::Gp     condition = cc.new_gp32();

            err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, for_loop),
                                    FuncSignature::build<int, void*, void*, int>(), invoke, Imm(a));

            if (err != kErrorOk)
                break;

            invoke->set_ret(0, condition);

            err = cc.test(condition, condition);

            if (err != kErrorOk)
                break;

            err = cc.jnz(labels[static_cast<size_t>(target)]);

            if (err != kErrorOk)
                break;

            err = cc.bind(done);

            break;
        }
        case lua50::OP_TFORPREP: {
            const int sbx    = bx - MAXARG_sBx;
            const int target = static_cast<int>(pc) + 1 + sbx;

            if (target < 0 || target > static_cast<int>(chunk.code.size())) {
                err = Error::kInvalidArgument;
                break;
            }

            InvokeNode* invoke = nullptr;

            err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, tfor_prep),
                                    FuncSignature::build<int, void*, void*, int>(), invoke, Imm(a));

            if (err == kErrorOk)
                err = cc.jmp(labels[static_cast<size_t>(target)]);

            break;
        }
        case lua50::OP_TFORLOOP: {
            if (a + c + 2 >= chunk.max_stack || pc + 1 >= chunk.code.size() ||
                lua50::get_opcode(chunk.code[pc + 1]) != lua50::OP_JMP) {
                err = Error::kInvalidArgument;
                break;
            }

            const int skip_target = static_cast<int>(pc) + 2;

            const int jump_sbx = lua50::get_arg_bx(chunk.code[pc + 1]) - MAXARG_sBx;

            const int jump_target = skip_target + jump_sbx;

            if (jump_target < 0 || jump_target > static_cast<int>(chunk.code.size())) {
                err = Error::kInvalidArgument;
                break;
            }

            InvokeNode* invoke    = nullptr;
            x86::Gp     condition = cc.new_gp32();

            err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, tfor_loop),
                                    FuncSignature::build<int, void*, void*, int, int>(), invoke,
                                    Imm(a), Imm(c));

            if (err != Error::kOk)
                break;

            invoke->set_ret(0, condition);

            err = cc.test(condition, condition);

            if (err == Error::kOk)
                err = cc.jnz(labels[static_cast<size_t>(jump_target)]);

            if (err == Error::kOk)
                err = cc.jmp(labels[static_cast<size_t>(skip_target)]);

            if (err == Error::kOk)
                ++pc; // Consume paired OP_JMP.

            break;
        }
        case lua50::OP_SETLIST:
        case lua50::OP_SETLISTO: {
            InvokeNode* invoke = nullptr;

            const int open = (op == lua50::OP_SETLISTO) ? 1 : 0;

            err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, set_list),
                                    FuncSignature::build<void, void*, void*, int, int, int>(),
                                    invoke, Imm(a), Imm(bx), Imm(open));

            break;
        }
        case lua50::OP_GETGLOBAL: {
            if (a >= chunk.max_stack || bx >= static_cast<int>(chunk.constants.size()) ||
                !std::holds_alternative<std::string>(chunk.constants[static_cast<size_t>(bx)])) {
                err = Error::kInvalidArgument;
                break;
            }

            InvokeNode* invoke = nullptr;

            err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, get_global),
                                    FuncSignature::build<void, void*, void*, int, int>(), invoke,
                                    Imm(a), Imm(bx));

            break;
        }

        case lua50::OP_SETGLOBAL: {
            if (a >= chunk.max_stack || bx >= static_cast<int>(chunk.constants.size()) ||
                !std::holds_alternative<std::string>(chunk.constants[static_cast<size_t>(bx)])) {
                err = Error::kInvalidArgument;
                break;
            }

            InvokeNode* invoke = nullptr;

            err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, set_global),
                                    FuncSignature::build<void, void*, void*, int, int>(), invoke,
                                    Imm(a), Imm(bx));

            break;
        }
        case lua50::OP_GETTABLE: {
            if (a >= chunk.max_stack || b >= chunk.max_stack) {
                err = Error::kInvalidArgument;
                break;
            }

            RuntimeOperand key = decode_rk(c);

            if (key.kind == RuntimeOperandKind::Invalid ||
                (key.kind == RuntimeOperandKind::Constant && key.index >= chunk.constants.size()) ||
                (key.kind == RuntimeOperandKind::Register &&
                 key.index >= static_cast<uint32_t>(chunk.max_stack))) {
                err = Error::kInvalidArgument;
                break;
            }

            InvokeNode* invoke = nullptr;

            err = emit_runtime_call(
                cc, L, shim, ci, offsetof(RuntimeShim, get_table),
                FuncSignature::build<void, void*, void*, int, int, uint32_t, uint32_t>(), invoke,
                Imm(a), Imm(b), Imm(static_cast<uint32_t>(key.kind)), Imm(key.index));

            break;
        }

        case lua50::OP_SETTABLE: {
            if (a >= chunk.max_stack) {
                err = Error::kInvalidArgument;
                break;
            }

            RuntimeOperand key   = decode_rk(b);
            RuntimeOperand value = decode_rk(c);

            if (key.kind == RuntimeOperandKind::Invalid ||
                value.kind == RuntimeOperandKind::Invalid ||
                (key.kind == RuntimeOperandKind::Constant && key.index >= chunk.constants.size()) ||
                (value.kind == RuntimeOperandKind::Constant &&
                 value.index >= chunk.constants.size()) ||
                (key.kind == RuntimeOperandKind::Register &&
                 key.index >= static_cast<uint32_t>(chunk.max_stack)) ||
                (value.kind == RuntimeOperandKind::Register &&
                 value.index >= static_cast<uint32_t>(chunk.max_stack))) {
                err = Error::kInvalidArgument;
                break;
            }

            InvokeNode* invoke = nullptr;

            err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, set_table),
                                    FuncSignature::build<void, void*, void*, int, uint32_t,
                                                         uint32_t, uint32_t, uint32_t>(),
                                    invoke, Imm(a), Imm(static_cast<uint32_t>(key.kind)),
                                    Imm(key.index), Imm(static_cast<uint32_t>(value.kind)),
                                    Imm(value.index));

            break;
        }
        case lua50::OP_NEWTABLE: {
            if (a >= chunk.max_stack) {
                err = Error::kInvalidArgument;
                break;
            }

            int array_size_hint = b;

            if (b >= 8) {
                const unsigned int shift    = static_cast<unsigned int>((b >> 3) - 1);
                const unsigned int mantissa = static_cast<unsigned int>((b & 7) + 8);

                if (shift >= static_cast<unsigned int>(std::numeric_limits<int>::digits) ||
                    mantissa >
                        (static_cast<unsigned int>(std::numeric_limits<int>::max()) >> shift)) {
                    err = Error::kInvalidArgument;
                    break;
                }

                array_size_hint = static_cast<int>(mantissa << shift);
            }

            InvokeNode* invoke = nullptr;

            err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, new_table),
                                    FuncSignature::build<void, void*, void*, int, int, int>(),
                                    invoke, Imm(a), Imm(array_size_hint), Imm(c));

            break;
        }
        case lua50::OP_SELF: {
            if (a + 1 >= chunk.max_stack || b >= chunk.max_stack) {
                err = Error::kInvalidArgument;
                break;
            }

            RuntimeOperand key = decode_rk(c);

            if (key.kind == RuntimeOperandKind::Invalid ||
                (key.kind == RuntimeOperandKind::Constant && key.index >= chunk.constants.size()) ||
                (key.kind == RuntimeOperandKind::Register &&
                 key.index >= static_cast<uint32_t>(chunk.max_stack))) {
                err = Error::kInvalidArgument;
                break;
            }

            if (key.kind == RuntimeOperandKind::Constant &&
                !std::holds_alternative<std::string>(chunk.constants[key.index])) {
                err = Error::kInvalidArgument;
                break;
            }

            InvokeNode* invoke = nullptr;

            err = emit_runtime_call(
                cc, L, shim, ci, offsetof(RuntimeShim, self),
                FuncSignature::build<void, void*, void*, int, int, uint32_t, uint32_t>(), invoke,
                Imm(a), Imm(b), Imm(static_cast<uint32_t>(key.kind)), Imm(key.index));

            break;
        }
        case lua50::OP_CONCAT: {
            if (a >= chunk.max_stack || b > c || c >= chunk.max_stack) {
                err = Error::kInvalidArgument;
                break;
            }

            InvokeNode* invoke = nullptr;

            err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, concat),
                                    FuncSignature::build<void, void*, void*, int, int, int>(),
                                    invoke, Imm(a), Imm(b), Imm(c));

            break;
        }
        case lua50::OP_JMP: {
            const int sbx    = bx - MAXARG_sBx;
            const int target = static_cast<int>(pc) + 1 + sbx;

            if (target < 0 || target > static_cast<int>(chunk.code.size())) {
                err = Error::kInvalidArgument;
                break;
            }

            err = cc.jmp(labels[static_cast<size_t>(target)]);

            break;
        }
        case lua50::OP_EQ:
        case lua50::OP_LT:
        case lua50::OP_LE: {
            if (a > 1 || pc + 1 >= chunk.code.size() ||
                lua50::get_opcode(chunk.code[pc + 1]) != lua50::OP_JMP) {
                err = Error::kInvalidArgument;
                break;
            }

            RuntimeOperand lhs = decode_rk(b);
            RuntimeOperand rhs = decode_rk(c);

            if (lhs.kind == RuntimeOperandKind::Invalid ||
                rhs.kind == RuntimeOperandKind::Invalid ||
                (lhs.kind == RuntimeOperandKind::Constant && lhs.index >= chunk.constants.size()) ||
                (rhs.kind == RuntimeOperandKind::Constant && rhs.index >= chunk.constants.size()) ||
                (lhs.kind == RuntimeOperandKind::Register &&
                 lhs.index >= static_cast<uint32_t>(chunk.max_stack)) ||
                (rhs.kind == RuntimeOperandKind::Register &&
                 rhs.index >= static_cast<uint32_t>(chunk.max_stack))) {
                err = Error::kInvalidArgument;
                break;
            }

            RuntimeCompareOp compare_op = RuntimeCompareOp::Equal;

            if (op == lua50::OP_LT)
                compare_op = RuntimeCompareOp::Less;
            else if (op == lua50::OP_LE)
                compare_op = RuntimeCompareOp::LessEqual;

            const int skip_target = static_cast<int>(pc) + 2;

            const int jump_sbx = lua50::get_arg_bx(chunk.code[pc + 1]) - MAXARG_sBx;

            const int jump_target = skip_target + jump_sbx;

            if (jump_target < 0 || jump_target > static_cast<int>(chunk.code.size())) {
                err = Error::kInvalidArgument;
                break;
            }

            InvokeNode* invoke     = nullptr;
            x86::Gp     comparison = cc.new_gp32();

            err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, compare),
                                    FuncSignature::build<int, void*, void*, uint32_t, uint32_t,
                                                         uint32_t, uint32_t, uint32_t>(),
                                    invoke, Imm(static_cast<uint32_t>(compare_op)),
                                    Imm(static_cast<uint32_t>(lhs.kind)), Imm(lhs.index),
                                    Imm(static_cast<uint32_t>(rhs.kind)), Imm(rhs.index));

            if (err != Error::kOk)
                break;

            invoke->set_ret(0, comparison);

            err = cc.cmp(comparison, Imm(a));

            if (err == Error::kOk)
                err = cc.jne(labels[static_cast<size_t>(skip_target)]);

            if (err == Error::kOk)
                err = cc.jmp(labels[static_cast<size_t>(jump_target)]);

            if (err == Error::kOk)
                ++pc; // Consume the paired OP_JMP.

            break;
        }
        case lua50::OP_TEST: {
            if (a >= chunk.max_stack || b >= chunk.max_stack || c > 1 ||
                pc + 1 >= chunk.code.size() ||
                lua50::get_opcode(chunk.code[pc + 1]) != lua50::OP_JMP) {
                err = Error::kInvalidArgument;
                break;
            }

            const int skip_target = static_cast<int>(pc) + 2;

            const int jump_sbx = lua50::get_arg_bx(chunk.code[pc + 1]) - MAXARG_sBx;

            const int jump_target = skip_target + jump_sbx;

            if (jump_target < 0 || jump_target > static_cast<int>(chunk.code.size())) {
                err = Error::kInvalidArgument;
                break;
            }

            InvokeNode* invoke = nullptr;
            x86::Gp     truth  = cc.new_gp32();

            err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, is_truthy),
                                    FuncSignature::build<int, void*, void*, int>(), invoke, Imm(b));

            if (err != Error::kOk)
                break;

            invoke->set_ret(0, truth);

            err = cc.cmp(truth, Imm(c));

            if (err == Error::kOk)
                err = cc.jne(labels[static_cast<size_t>(skip_target)]);

            if (err == Error::kOk)
                err = emit_move(cc, L, shim, ci, a, b);

            if (err == Error::kOk)
                err = cc.jmp(labels[static_cast<size_t>(jump_target)]);

            if (err == Error::kOk)
                ++pc; // Consume the paired OP_JMP.

            break;
        }
        case lua50::OP_CLOSURE: {
            if (a >= chunk.max_stack ||
                bx >= static_cast<int>(chunk.prototype_upvalue_counts.size())) {
                err = Error::kInvalidArgument;
                break;
            }

            const size_t nups = chunk.prototype_upvalue_counts[static_cast<size_t>(bx)];

            if (pc + nups >= chunk.code.size()) {
                err = Error::kInvalidArgument;
                break;
            }

            bool captures_valid = true;

            for (size_t i = 1; i <= nups; ++i) {
                const lua50::Instruction capture    = chunk.code[pc + i];
                const lua50::OpCode      capture_op = lua50::get_opcode(capture);

                if (capture_op != lua50::OP_MOVE && capture_op != lua50::OP_GETUPVAL) {
                    captures_valid = false;
                    break;
                }

                if (capture_op == lua50::OP_MOVE && lua50::get_arg_b(capture) >= chunk.max_stack) {
                    captures_valid = false;
                    break;
                }
            }

            if (!captures_valid) {
                err = Error::kInvalidArgument;
                break;
            }

            InvokeNode* invoke = nullptr;

            err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, create_closure),
                                    FuncSignature::build<void, void*, void*, int, int, int>(),
                                    invoke, Imm(a), Imm(bx), Imm(static_cast<int>(pc)));

            if (err == Error::kOk)
                pc += nups; // The outer loop increments once more.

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

    err = cc.bind(labels[chunk.code.size()]);

    if (err != Error::kOk) {
        if (out_error)
            *out_error = stringify_error(err);

        return nullptr;
    }

    // Defensive return for synthetic test chunks that fall through.
    // Real Lua functions should terminate with OP_RETURN or OP_TAILCALL.
    err = cc.xor_(x86::eax, x86::eax);

    if (err == Error::kOk)
        err = cc.ret();

    if (err != Error::kOk) {
        if (out_error)
            *out_error = stringify_error(err);

        return nullptr;
    }

    cc.end_func();

    if (Error err = cc.finalize(); err != kErrorOk) {
        if (out_error)
            *out_error = stringify_error(err);

        return nullptr;
    }

    CompiledLuaFn fn = nullptr;

    if (Error err = m_runtime.add(&fn, &code); err != kErrorOk) {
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

bool Lua50X64Translator::validate_chunk(const BytecodeChunk& chunk, std::string* out_error) const
{
    return false;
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
    // Emit native x64 arithmetic in-place.
    switch (op) {
    case lua50::OP_ADD:
        err = cc.addsd(lhs, rhs);
        break;

    case lua50::OP_SUB:
        err = cc.subsd(lhs, rhs);
        break;

    case lua50::OP_MUL:
        err = cc.mulsd(lhs, rhs);
        break;

    case lua50::OP_DIV:
        err = cc.divsd(lhs, rhs);
        break;

    case lua50::OP_POW:
        err = emit_pow(cc, lhs, lhs, rhs);
        break;

    default:
        return Error::kInvalidArgument;
    }

    if (err != kErrorOk)
        return err;

    return emit_store_register(cc, L, shim, ci, dst_reg, lhs);
}
#pragma region ASMJIT_EMIT
asmjit::Error Lua50X64Translator::emit_load_register(asmjit::x86::Compiler& cc,
                                                     const asmjit::x86::Gp& L,
                                                     const asmjit::x86::Gp& shim,
                                                     const asmjit::x86::Gp& ci, int reg,
                                                     const asmjit::x86::Vec& dst)
{
    using namespace asmjit;

    Label callback_path = cc.new_label();
    Label done          = cc.new_label();

    Error err = cc.test(L, L);

    if (err != kErrorOk)
        return err;

    // Synthetic translator tests pass a null Lua state.
    err = cc.jz(callback_path);

    if (err != kErrorOk)
        return err;

    x86::Gp address = cc.new_gp_ptr();
    x86::Gp tag     = cc.new_gp32();

    err = emit_register_address(cc, L, reg, address);

    if (err != kErrorOk)
        return err;

    // Check TObject::tt.
    err = cc.mov(tag, x86::dword_ptr(address, offsetof(lua50::TObject, tt)));

    if (err != kErrorOk)
        return err;

    err = cc.cmp(tag, Imm(LUA_TNUMBER));

    if (err != kErrorOk)
        return err;

    // Non-numbers use the existing fallback.
    err = cc.jne(callback_path);

    if (err != kErrorOk)
        return err;

    // Directly load TObject::value.n.
    err = cc.movsd(dst, x86::qword_ptr(address, offsetof(lua50::TObject, value)));

    if (err != kErrorOk)
        return err;

    err = cc.jmp(done);

    if (err != kErrorOk)
        return err;

    // Fallback: existing runtime callback.
    err = cc.bind(callback_path);

    if (err != kErrorOk)
        return err;

    InvokeNode* invoke = nullptr;

    err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, get_num),
                            FuncSignature::build<double, void*, void*, int>(), invoke, Imm(reg));

    if (err != kErrorOk)
        return err;

    invoke->set_ret(0, dst);

    return cc.bind(done);
}
asmjit::Error Lua50X64Translator::emit_store_register(asmjit::x86::Compiler& cc,
                                                      const asmjit::x86::Gp& L,
                                                      const asmjit::x86::Gp& shim,
                                                      const asmjit::x86::Gp& ci, int reg,
                                                      const asmjit::x86::Vec& src)
{
    using namespace asmjit;

    Label callback_path = cc.new_label();
    Label done          = cc.new_label();

    Error err = cc.test(L, L);

    if (err != kErrorOk)
        return err;

    // Synthetic translator tests pass a null Lua state.
    err = cc.jz(callback_path);

    if (err != kErrorOk)
        return err;

    x86::Gp address = cc.new_gp_ptr();

    err = emit_register_address(cc, L, reg, address);

    if (err != kErrorOk)
        return err;

    // Equivalent to setnvalue().
    err = cc.mov(x86::dword_ptr(address, offsetof(lua50::TObject, tt)), Imm(LUA_TNUMBER));

    if (err != kErrorOk)
        return err;

    err = cc.movsd(x86::qword_ptr(address, offsetof(lua50::TObject, value)), src);

    if (err != kErrorOk)
        return err;

    err = cc.jmp(done);

    if (err != kErrorOk)
        return err;

    // Fallback for synthetic translator tests.
    err = cc.bind(callback_path);

    if (err != kErrorOk)
        return err;

    InvokeNode* invoke = nullptr;

    err = emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, set_num),
                            FuncSignature::build<void, void*, void*, int, double>(), invoke,
                            Imm(reg), src);

    if (err != kErrorOk)
        return err;

    return cc.bind(done);
}
asmjit::Error Lua50X64Translator::emit_load_constant(asmjit::x86::Compiler& cc, double value,
                                                     const asmjit::x86::Vec& dst)
{
    using namespace asmjit;

    x86::Mem constant = cc.new_double_const(ConstPoolScope::kLocal, value);

    return cc.movsd(dst, constant);
}
#pragma region MATH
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