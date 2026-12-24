#include <core/lua50.hpp>
#include <translator/lua50/lua50_x86_translator.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string.h>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace polylua {

namespace lua50 {

void jit_checkstack(lua_State* L, int size)
{
    luaD_checkstack(L, size);
}

} // namespace lua50

namespace {

// ============================================================
// Compilation error handling
// ============================================================

struct AsmJitCompileFailure
{
    asmjit::Error error;
};

class AsmJitThrowingErrorHandler final : public asmjit::ErrorHandler
{
public:
    void handle_error(asmjit::Error error, const char*, asmjit::BaseEmitter*) override
    {
        throw AsmJitCompileFailure{error};
    }
};

#define POLYLUA_RETURN_IF_ERROR(expression)               \
    do {                                                  \
        const asmjit::Error polylua_error = (expression); \
        if (polylua_error != asmjit::Error::kOk)          \
            return polylua_error;                         \
    } while (false)

#define POLYLUA_EMIT(expression)                          \
    do {                                                  \
        const asmjit::Error polylua_error = (expression); \
        if (polylua_error != asmjit::Error::kOk)          \
            throw AsmJitCompileFailure{polylua_error};    \
    } while (false)

static_assert(std::is_standard_layout_v<lua50::TObject>);
static_assert(std::is_standard_layout_v<lua50::lua_State>);
static_assert(sizeof(lua50::lua_Number) == sizeof(double));

// ============================================================
// Basic branch helpers
// ============================================================

inline void emit_branch_if_zero(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& value,
                                const asmjit::Label& target)
{
    cc.test(value, value);
    cc.jz(target);
}

inline void emit_branch_if_not_zero(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& value,
                                    const asmjit::Label& target)
{
    cc.test(value, value);
    cc.jnz(target);
}

inline void emit_branch_if_equal(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& value,
                                 int expected, const asmjit::Label& target)
{
    cc.cmp(value, asmjit::Imm(expected));
    cc.je(target);
}

inline void emit_branch_if_not_equal(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& value,
                                     int expected, const asmjit::Label& target)
{
    cc.cmp(value, asmjit::Imm(expected));
    cc.jne(target);
}

inline void emit_branch_if_not_equal(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& lhs,
                                     const asmjit::x86::Gp& rhs, const asmjit::Label& target)
{
    cc.cmp(lhs, rhs);
    cc.jne(target);
}

inline void emit_null_state_fallback(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                     const asmjit::Label& fallback)
{
    emit_branch_if_zero(cc, L, fallback);
}

// ============================================================
// Register addressing
// ============================================================

inline asmjit::x86::Gp emit_load_register_base(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L)
{
    using namespace asmjit;

    x86::Gp base = cc.new_gp_ptr();

    cc.mov(base, x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, base))));

    return base;
}

inline asmjit::x86::Gp emit_register_address_from_base(asmjit::x86::Compiler& cc,
                                                       const asmjit::x86::Gp& base, int reg)
{
    using namespace asmjit;

    if (reg < 0)
        throw AsmJitCompileFailure{Error::kInvalidArgument};

    const size_t offset = static_cast<size_t>(reg) * sizeof(lua50::TObject);

    if (offset > static_cast<size_t>(std::numeric_limits<int32_t>::max())) {
        throw AsmJitCompileFailure{Error::kInvalidArgument};
    }

    x86::Gp address = cc.new_gp_ptr();

    cc.lea(address, x86::ptr(base, static_cast<int32_t>(offset)));

    return address;
}

inline asmjit::x86::Gp emit_register_address(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                             int reg)
{
    const asmjit::x86::Gp base = emit_load_register_base(cc, L);

    return emit_register_address_from_base(cc, base, reg);
}

// ============================================================
// TValue access
// ============================================================

inline asmjit::x86::Gp emit_load_tvalue_type(asmjit::x86::Compiler& cc,
                                             const asmjit::x86::Gp& address)
{
    using namespace asmjit;

    x86::Gp type = cc.new_gp32();

    cc.mov(type, x86::dword_ptr(address, static_cast<int32_t>(offsetof(lua50::TObject, tt))));

    return type;
}

inline void emit_require_tvalue_type(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& type,
                                     int expected, const asmjit::Label& fallback)
{
    emit_branch_if_not_equal(cc, type, expected, fallback);
}

inline void emit_load_tvalue_number(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& address,
                                    const asmjit::x86::Vec& destination)
{
    cc.movsd(destination, asmjit::x86::qword_ptr(
                              address, static_cast<int32_t>(offsetof(lua50::TObject, value))));
}

inline asmjit::x86::Gp emit_load_tvalue_pointer(asmjit::x86::Compiler& cc,
                                                const asmjit::x86::Gp& address)
{
    using namespace asmjit;

    x86::Gp pointer = cc.new_gp_ptr();

    cc.mov(pointer, x86::qword_ptr(address, static_cast<int32_t>(offsetof(lua50::TObject, value))));

    return pointer;
}

inline void emit_copy_tvalue(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& source,
                             const asmjit::x86::Gp& destination)
{
    using namespace asmjit;

    constexpr int value_offset = static_cast<int>(offsetof(lua50::TObject, value));

    constexpr int type_offset = static_cast<int>(offsetof(lua50::TObject, tt));

    x86::Gp value = cc.new_gp64();
    x86::Gp type  = cc.new_gp32();

    // Read both fields before writing so overlapping copies are safe.
    cc.mov(value, x86::qword_ptr(source, value_offset));
    cc.mov(type, x86::dword_ptr(source, type_offset));

    cc.mov(x86::qword_ptr(destination, value_offset), value);
    cc.mov(x86::dword_ptr(destination, type_offset), type);
}

// ============================================================
// Lua truthiness
// ============================================================

void emit_lua_truthiness(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& source,
                         const asmjit::x86::Gp& result, const asmjit::Label& false_value,
                         const asmjit::Label& have_result)
{
    using namespace asmjit;
    using namespace asmjit::x86;

    const Gp type = emit_load_tvalue_type(cc, source);

    // Everything is truthy by default.
    cc.mov(result, Imm(1));

    // nil is false.
    emit_branch_if_equal(cc, type, LUA_TNIL, false_value);

    // Non-boolean values are truthy.
    cc.cmp(type, Imm(LUA_TBOOLEAN));
    cc.jne(have_result);

    // Boolean: inspect TObject::value.b.
    cc.cmp(dword_ptr(source, static_cast<int32_t>(offsetof(lua50::TObject, value))), Imm(0));

    cc.je(false_value);
    cc.jmp(have_result);
}

// ============================================================
// Table helpers
// ============================================================

void emit_require_cached_no_newindex(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& table,
                                     const asmjit::Label& fallback)
{
    using namespace asmjit;
    using namespace asmjit::x86;

    Gp metatable = cc.new_gp_ptr();
    Gp flags     = cc.new_gp32();

    const uint32_t newindex_absent_mask = 1u << static_cast<uint32_t>(lua50::TM_NEWINDEX);

    cc.mov(metatable, qword_ptr(table, static_cast<int32_t>(offsetof(lua50::Table, metatable))));

    emit_branch_if_zero(cc, metatable, fallback);

    // A self-metatable could have its absence cache invalidated.
    cc.cmp(metatable, table);
    cc.je(fallback);

    cc.movzx(flags, byte_ptr(metatable, static_cast<int32_t>(offsetof(lua50::Table, flags))));

    cc.test(flags, Imm(newindex_absent_mask));
    cc.jz(fallback);
}

void emit_array_element_address(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L, int table_reg,
                                int key_reg, const asmjit::Label& fallback,
                                asmjit::x86::Gp& out_table, asmjit::x86::Gp& out_element)
{
    using namespace asmjit;
    using namespace asmjit::x86;

    emit_null_state_fallback(cc, L, fallback);

    const Gp base = emit_load_register_base(cc, L);

    const Gp table_object = emit_register_address_from_base(cc, base, table_reg);

    const Gp key_object = emit_register_address_from_base(cc, base, key_reg);

    Gp array       = cc.new_gp_ptr();
    Gp size_array  = cc.new_gp32();
    Gp key_integer = cc.new_gp32();
    Gp byte_offset = cc.new_gp_ptr();

    Vec key_number     = cc.new_xmm_sd();
    Vec zero           = cc.new_xmm_sd();
    Vec size_number    = cc.new_xmm_sd();
    Vec integer_number = cc.new_xmm_sd();

    emit_require_tvalue_type(cc, emit_load_tvalue_type(cc, table_object), LUA_TTABLE, fallback);

    out_table = emit_load_tvalue_pointer(cc, table_object);

    emit_require_tvalue_type(cc, emit_load_tvalue_type(cc, key_object), LUA_TNUMBER, fallback);

    emit_load_tvalue_number(cc, key_object, key_number);

    // Require key > 0. JBE also rejects NaN.
    cc.xorpd(zero, zero);
    cc.ucomisd(key_number, zero);
    cc.jbe(fallback);

    cc.mov(size_array,
           dword_ptr(out_table, static_cast<int32_t>(offsetof(lua50::Table, sizearray))));

    cc.cvtsi2sd(size_number, size_array);
    cc.ucomisd(key_number, size_number);
    cc.ja(fallback);

    // Require an integral array index.
    cc.cvttsd2si(key_integer, key_number);
    cc.cvtsi2sd(integer_number, key_integer);

    cc.ucomisd(key_number, integer_number);
    cc.jne(fallback);

    cc.mov(array, qword_ptr(out_table, static_cast<int32_t>(offsetof(lua50::Table, array))));

    emit_branch_if_zero(cc, array, fallback);

    // element = array + (key - 1) * sizeof(TObject).
    byte_offset = cc.new_gp_ptr();

    cc.mov(byte_offset.r32(), key_integer);
    cc.dec(byte_offset);

    cc.imul(byte_offset, byte_offset, Imm(static_cast<int32_t>(sizeof(lua50::TObject))));

    out_element = cc.new_gp_ptr();

    cc.mov(out_element, array);
    cc.add(out_element, byte_offset);
}

// ============================================================
// Lua 5.0 string comparison
// ============================================================

int jit_lua50_string_order(const lua50::GCObject* lhs_gc, const lua50::GCObject* rhs_gc) noexcept
{
    const lua50::TString* lhs = &lhs_gc->ts;
    const lua50::TString* rhs = &rhs_gc->ts;

    const char* left = reinterpret_cast<const char*>(lhs + 1);

    const char* right = reinterpret_cast<const char*>(rhs + 1);

    size_t left_remaining  = lhs->tsv.len;
    size_t right_remaining = rhs->tsv.len;

    for (;;) {
        const int result = ::strcoll(left, right);

        if (result != 0)
            return result;

        const size_t segment_length = ::strlen(left);

        if (segment_length == right_remaining) {
            return segment_length == left_remaining ? 0 : 1;
        }

        if (segment_length == left_remaining)
            return -1;

        const size_t advance = segment_length + 1;

        left += advance;
        right += advance;

        left_remaining -= advance;
        right_remaining -= advance;
    }
}

void emit_string_order_comparison(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& lhs,
                                  const asmjit::x86::Gp& rhs, lua50::OpCode op,
                                  const asmjit::x86::Gp& comparison,
                                  const asmjit::Label&   have_comparison)
{
    using namespace asmjit;

    const uint64_t helper_address =
        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&jit_lua50_string_order));

    InvokeNode* invoke = nullptr;

    cc.invoke(Out(invoke), helper_address,
              FuncSignature::build<int, const lua50::GCObject*, const lua50::GCObject*>());

    invoke->set_arg(0, lhs);
    invoke->set_arg(1, rhs);

    x86::Gp order = cc.new_gp32();
    invoke->set_ret(0, order);

    Label string_true = cc.new_label();

    cc.cmp(order, Imm(0));

    if (op == lua50::OP_LT)
        cc.jl(string_true);
    else
        cc.jle(string_true);

    // False.
    cc.xor_(comparison, comparison);
    cc.jmp(have_comparison);

    // True.
    cc.bind(string_true);
    cc.mov(comparison, Imm(1));
    cc.jmp(have_comparison);
}

// ============================================================
// Numeric comparison
// ============================================================

void emit_numeric_comparison(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& lhs,
                             const asmjit::x86::Vec& rhs, RuntimeCompareOp op,
                             const asmjit::x86::Gp& comparison,
                             const asmjit::Label&   have_comparison)
{
    using namespace asmjit;

    Label numeric_true  = cc.new_label();
    Label numeric_false = cc.new_label();

    cc.ucomisd(lhs, rhs);

    // Unordered (NaN) comparisons must be false.
    cc.jp(numeric_false);

    switch (op) {
    case RuntimeCompareOp::Equal:
        cc.je(numeric_true);
        break;

    case RuntimeCompareOp::Less:
        cc.jb(numeric_true);
        break;

    case RuntimeCompareOp::LessEqual:
        cc.jbe(numeric_true);
        break;
    }

    cc.jmp(numeric_false);

    cc.bind(numeric_true);
    cc.mov(comparison, Imm(1));
    cc.jmp(have_comparison);

    cc.bind(numeric_false);
    cc.xor_(comparison, comparison);
    cc.jmp(have_comparison);
}

// ============================================================
// Upvalue resolution shared by GETUPVAL and SETUPVAL
// ============================================================

asmjit::x86::Gp emit_current_lua_upvalue(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& ci,
                                         uint32_t upvalue_index, const asmjit::Label& fallback)
{
    using namespace asmjit;
    using namespace asmjit::x86;

    emit_branch_if_zero(cc, ci, fallback);

    Gp frame_base = cc.new_gp_ptr();

    cc.mov(frame_base, qword_ptr(ci, static_cast<int32_t>(offsetof(lua50::CallInfo, base))));

    emit_branch_if_zero(cc, frame_base, fallback);

    // Function object is at ci->base - 1.
    Gp function_object = cc.new_gp_ptr();

    cc.mov(function_object, frame_base);
    cc.sub(function_object, Imm(static_cast<int32_t>(sizeof(lua50::TObject))));

    emit_require_tvalue_type(cc, emit_load_tvalue_type(cc, function_object), LUA_TFUNCTION,
                             fallback);

    Gp closure = emit_load_tvalue_pointer(cc, function_object);

    emit_branch_if_zero(cc, closure, fallback);

    // Only Lua closures have upvals[].
    cc.cmp(byte_ptr(closure, static_cast<int32_t>(offsetof(lua50::LClosure, isC))), Imm(0));

    cc.jne(fallback);

    Gp upvalue_count = cc.new_gp32();

    cc.movzx(upvalue_count,
             byte_ptr(closure, static_cast<int32_t>(offsetof(lua50::LClosure, nupvalues))));

    cc.cmp(upvalue_count, Imm(upvalue_index + 1));
    cc.jb(fallback);

    const size_t upvalue_offset = offsetof(lua50::LClosure, upvals) +
                                  static_cast<size_t>(upvalue_index) * sizeof(lua50::UpVal*);

    if (upvalue_offset > static_cast<size_t>(std::numeric_limits<int32_t>::max())) {
        throw AsmJitCompileFailure{Error::kInvalidArgument};
    }

    Gp upvalue = cc.new_gp_ptr();

    cc.mov(upvalue, qword_ptr(closure, static_cast<int32_t>(upvalue_offset)));

    emit_branch_if_zero(cc, upvalue, fallback);

    return upvalue;
}

// ============================================================
// Operand validation
// ============================================================

bool is_valid_operand(const BytecodeChunk& chunk, const RuntimeOperand& operand)
{
    switch (operand.kind) {
    case RuntimeOperandKind::Register:
        return chunk.max_stack >= 0 && operand.index < static_cast<uint32_t>(chunk.max_stack);

    case RuntimeOperandKind::Constant:
        return operand.index < chunk.constants.size();

    default:
        return false;
    }
}

bool get_numeric_constant(const BytecodeChunk& chunk, const RuntimeOperand& operand, double& value)
{
    if (operand.kind != RuntimeOperandKind::Constant)
        return false;

    const auto& constant = chunk.constants[operand.index];

    if (const double* number = std::get_if<double>(&constant)) {
        value = *number;
        return true;
    }

    if (const int64_t* integer = std::get_if<int64_t>(&constant)) {
        value = static_cast<double>(*integer);
        return true;
    }

    return false;
}

// ============================================================
// PC update policy
// ============================================================

bool needs_pc_update(lua50::OpCode op) noexcept
{
    switch (op) {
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
    case lua50::OP_CALL:
    case lua50::OP_RETURN:
    case lua50::OP_GETTABLE:
    case lua50::OP_SETTABLE:
    case lua50::OP_GETUPVAL:
    case lua50::OP_SETUPVAL:
    case lua50::OP_TEST:
    case lua50::OP_EQ:
    case lua50::OP_LT:
    case lua50::OP_LE:
        return false;

    default:
        return true;
    }
}

} // namespace

// ============================================================
// Construction
// ============================================================

Lua50X64Translator::Lua50X64Translator(asmjit::JitRuntime& runtime)
    : AsmJitX64TranslatorBase(runtime)
{
}

// ============================================================
// Main compilation
// ============================================================

CompiledLuaFn Lua50X64Translator::compile_jit(const BytecodeChunk& chunk, std::string* out_error)
{
    using namespace asmjit;

    if (chunk.version != LuaVersion::Lua50) {
        if (out_error)
            *out_error = "Lua50X64Translator received non-Lua50 bytecode";

        return nullptr;
    }

    // Must outlive CodeHolder and Compiler.
    AsmJitThrowingErrorHandler error_handler;

    try {
        CodeHolder code;

        if (Error init_error = code.init(m_runtime.environment()); init_error != Error::kOk) {
            if (out_error)
                *out_error = stringify_error(init_error);

            return nullptr;
        }

        // Propagate the handler to the compiler when it attaches.
        code.set_error_handler(&error_handler);

        x86::Compiler cc(&code);

        FuncNode* func = nullptr;

        POLYLUA_EMIT(
            cc.add_func_node(Out(func), FuncSignature::build<void*, void*, const void*, void*>()));

        if (func == nullptr)
            throw AsmJitCompileFailure{Error::kInvalidArgument};

        x86::Gp L    = cc.new_gp_ptr("L");
        x86::Gp shim = cc.new_gp_ptr("shim");
        x86::Gp ci   = cc.new_gp_ptr("ci");

        func->set_arg(0, L);
        func->set_arg(1, shim);
        func->set_arg(2, ci);

        std::vector<Label> labels;
        labels.reserve(chunk.code.size() + 1);

        for (size_t i = 0; i <= chunk.code.size(); ++i)
            labels.push_back(cc.new_label());

        for (size_t pc = 0; pc < chunk.code.size(); ++pc) {
            cc.bind(labels[pc]);

            const lua50::Instruction inst = chunk.code[pc];
            const lua50::OpCode      op   = lua50::get_opcode(inst);

            // Native instructions with possible runtime fallbacks
            // manage their own PC updates.
            if (needs_pc_update(op)) {
                InvokeNode* invoke = nullptr;

                POLYLUA_EMIT(
                    emit_runtime_call(
                        cc,
                        L,
                        shim,
                        ci,
                        offsetof(RuntimeShim, save_pc),
                        FuncSignature::build<
                            void,
                            void*,
                            void*,
                            int>(),
                        invoke,
                        Imm(static_cast<int>(pc + 1))));
            }

            const int a  = lua50::get_arg_a(inst);
            const int b  = lua50::get_arg_b(inst);
            const int c  = lua50::get_arg_c(inst);
            const int bx = lua50::get_arg_bx(inst);

            switch (op) {
                // ----------------------------------------------------
                // MOVE
                // ----------------------------------------------------

            case lua50::OP_MOVE: {
                POLYLUA_EMIT(emit_move(cc, L, shim, ci, a, b));

                break;
            }

                // ----------------------------------------------------
                // LOADK
                // ----------------------------------------------------

            case lua50::OP_LOADK: {
                if (a < 0 || a >= chunk.max_stack || bx < 0 ||
                    static_cast<size_t>(bx) >= chunk.constants.size()) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                Label fallback = cc.new_label();
                Label done     = cc.new_label();

                emit_null_state_fallback(cc, L, fallback);

                const x86::Gp base = emit_load_register_base(cc, L);

                const int closure_value_offset = -static_cast<int>(sizeof(lua50::TObject)) +
                                                 static_cast<int>(offsetof(lua50::TObject, value));

                x86::Gp closure   = cc.new_gp_ptr();
                x86::Gp proto     = cc.new_gp_ptr();
                x86::Gp constants = cc.new_gp_ptr();

                cc.mov(closure, x86::qword_ptr(base, closure_value_offset));

                constexpr int closure_proto_offset = static_cast<int>(offsetof(lua50::Closure, l)) +
                                                     static_cast<int>(offsetof(lua50::LClosure, p));

                cc.mov(proto, x86::ptr(closure, closure_proto_offset));

                cc.mov(constants, x86::ptr(proto, static_cast<int32_t>(offsetof(lua50::Proto, k))));

                x86::Gp source      = cc.new_gp_ptr();
                x86::Gp destination = emit_register_address_from_base(cc, base, a);

                cc.lea(source, x86::ptr(constants, bx * static_cast<int>(sizeof(lua50::TObject))));

                emit_copy_tvalue(cc, source, destination);

                cc.jmp(done);

                // Synthetic translator test fallback.
                cc.bind(fallback);

                InvokeNode* invoke = nullptr;

                POLYLUA_EMIT(emit_runtime_call(
                    cc, L, shim, ci, offsetof(RuntimeShim, load_constant),
                    FuncSignature::build<void, void*, void*, int, int>(), invoke, Imm(a), Imm(bx)));

                cc.bind(done);

                break;
            }

                // ----------------------------------------------------
                // LOADBOOL
                // ----------------------------------------------------

            case lua50::OP_LOADBOOL: {
                POLYLUA_EMIT(emit_load_bool(cc, L, shim, ci, a, b));

                if (c != 0) {
                    const size_t target = pc + 2;

                    if (target >= labels.size()) {
                        throw AsmJitCompileFailure{Error::kInvalidArgument};
                    }

                    cc.jmp(labels[target]);
                }

                break;
            }

                // ----------------------------------------------------
                // LOADNIL
                // ----------------------------------------------------

            case lua50::OP_LOADNIL: {
                POLYLUA_EMIT(emit_load_nil(cc, L, shim, ci, a, b));

                break;
            }

                // ----------------------------------------------------
                // GETUPVAL
                // ----------------------------------------------------

            case lua50::OP_GETUPVAL: {
                POLYLUA_EMIT(emit_get_upvalue(cc, L, shim, ci, a, static_cast<uint32_t>(b),
                                              static_cast<int>(pc + 1)));

                break;
            }

                // ----------------------------------------------------
                // SETUPVAL
                // ----------------------------------------------------

            case lua50::OP_SETUPVAL: {
                POLYLUA_EMIT(emit_set_upvalue(cc, L, shim, ci, a, static_cast<uint32_t>(b),
                                              static_cast<int>(pc + 1)));

                break;
            }

                // ----------------------------------------------------
                // Arithmetic
                // ----------------------------------------------------

            case lua50::OP_ADD:
            case lua50::OP_SUB:
            case lua50::OP_MUL:
            case lua50::OP_DIV:
            case lua50::OP_POW: {
                POLYLUA_EMIT(emit_binary_arithmetic(cc, L, shim, ci, chunk, op, a, b, c));

                break;
            }

                // ----------------------------------------------------
                // UNM
                // ----------------------------------------------------

            case lua50::OP_UNM: {
                x86::Vec source      = cc.new_xmm_sd();
                x86::Vec destination = cc.new_xmm_sd();

                POLYLUA_EMIT(emit_load_register(cc, L, shim, ci, b, source));

                POLYLUA_EMIT(emit_unm(cc, destination, source));

                POLYLUA_EMIT(emit_store_register(cc, L, shim, ci, a, destination));

                break;
            }

                // ----------------------------------------------------
                // NOT
                // ----------------------------------------------------

            case lua50::OP_NOT: {
                x86::Gp truth = cc.new_gp32();

                InvokeNode* invoke = nullptr;

                POLYLUA_EMIT(emit_runtime_call(
                    cc, L, shim, ci, offsetof(RuntimeShim, is_truthy),
                    FuncSignature::build<int, void*, void*, int>(), invoke, Imm(b)));

                invoke->set_ret(0, truth);

                cc.xor_(truth, Imm(1));

                invoke = nullptr;

                POLYLUA_EMIT(emit_runtime_call(
                    cc, L, shim, ci, offsetof(RuntimeShim, set_boolean),
                    FuncSignature::build<void, void*, void*, int, int>(), invoke, Imm(a), truth));

                break;
            }

                // ----------------------------------------------------
                // CLOSE
                // ----------------------------------------------------

            case lua50::OP_CLOSE: {
                InvokeNode* invoke = nullptr;

                POLYLUA_EMIT(emit_runtime_call(
                    cc, L, shim, ci, offsetof(RuntimeShim, close_upvalues),
                    FuncSignature::build<void, void*, void*, int>(), invoke, Imm(a)));

                break;
            }

                // ----------------------------------------------------
                // CALL
                // ----------------------------------------------------

            case lua50::OP_CALL: {
                POLYLUA_EMIT(
                    emit_call_instruction(cc, L, shim, ci, a, b, c, static_cast<int>(pc + 1)));

                break;
            }

                // ----------------------------------------------------
                // TAILCALL
                // ----------------------------------------------------

            case lua50::OP_TAILCALL: {
                InvokeNode* invoke = nullptr;
                x86::Gp     result = cc.new_gp_ptr();

                POLYLUA_EMIT(emit_runtime_call(
                    cc, L, shim, ci, offsetof(RuntimeShim, tail_call),
                    FuncSignature::build<void*, void*, void*, int, int, int, int>(), invoke, Imm(a),
                    Imm(b), Imm(c), Imm(static_cast<int>(pc + 1))));

                invoke->set_ret(0, result);

                cc.mov(x86::rax, result);
                cc.ret();

                break;
            }

                // ----------------------------------------------------
                // RETURN
                // ----------------------------------------------------

            case lua50::OP_RETURN: {
                InvokeNode* invoke = nullptr;
                x86::Gp     result = cc.new_gp_ptr();

                const int nresults = (b == 0) ? -1 : b - 1;

                POLYLUA_EMIT(emit_runtime_call(
                    cc, L, shim, ci, offsetof(RuntimeShim, ret),
                    FuncSignature::build<void*, void*, void*, int, int, int>(), invoke, Imm(a),
                    Imm(nresults), Imm(static_cast<int>(pc + 1))));

                invoke->set_ret(0, result);

                cc.mov(x86::rax, result);
                cc.ret();

                break;
            }

                // ----------------------------------------------------
                // FORLOOP
                // ----------------------------------------------------

            case lua50::OP_FORLOOP: {
                const int sbx    = bx - MAXARG_sBx;
                const int target = static_cast<int>(pc) + 1 + sbx;

                if (a < 0 || a + 2 >= chunk.max_stack || target < 0 ||
                    target > static_cast<int>(chunk.code.size())) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                Label fallback      = cc.new_label();
                Label positive_step = cc.new_label();
                Label continue_loop = cc.new_label();
                Label done          = cc.new_label();

                emit_null_state_fallback(cc, L, fallback);

                const x86::Gp base = emit_load_register_base(cc, L);

                x86::Gp index_address = emit_register_address_from_base(cc, base, a);

                x86::Gp limit_address = emit_register_address_from_base(cc, base, a + 1);

                x86::Gp step_address = emit_register_address_from_base(cc, base, a + 2);

                // All three operands must already be numbers.
                const x86::Gp index_type = emit_load_tvalue_type(cc, index_address);

                const x86::Gp limit_type = emit_load_tvalue_type(cc, limit_address);

                const x86::Gp step_type = emit_load_tvalue_type(cc, step_address);

                emit_require_tvalue_type(cc, index_type, LUA_TNUMBER, fallback);

                emit_require_tvalue_type(cc, limit_type, LUA_TNUMBER, fallback);

                emit_require_tvalue_type(cc, step_type, LUA_TNUMBER, fallback);

                x86::Vec index = cc.new_xmm_sd();
                x86::Vec limit = cc.new_xmm_sd();
                x86::Vec step  = cc.new_xmm_sd();
                x86::Vec zero  = cc.new_xmm_sd();

                emit_load_tvalue_number(cc, index_address, index);

                emit_load_tvalue_number(cc, limit_address, limit);

                emit_load_tvalue_number(cc, step_address, step);

                // index += step.
                cc.addsd(index, step);

                cc.xorpd(zero, zero);

                // Positive or non-positive step?
                cc.ucomisd(step, zero);
                cc.ja(positive_step);

                // Non-positive step: index >= limit.
                cc.ucomisd(index, limit);
                cc.jae(continue_loop);
                cc.jmp(done);

                // Positive step: index <= limit.
                cc.bind(positive_step);

                cc.ucomisd(index, limit);
                cc.jp(done);
                cc.jbe(continue_loop);
                cc.jmp(done);

                // Update index and jump back to loop body.
                cc.bind(continue_loop);

                cc.movsd(x86::qword_ptr(index_address,
                                        static_cast<int32_t>(offsetof(lua50::TObject, value))),
                         index);

                cc.jmp(labels[static_cast<size_t>(target)]);

                // Lua fallback.
                cc.bind(fallback);

                InvokeNode* invoke = nullptr;

                POLYLUA_EMIT(emit_pc_runtime_call(
                    cc, L, shim, ci, static_cast<int>(pc + 1), offsetof(RuntimeShim, for_loop),
                    FuncSignature::build<int, void*, void*, int>(), invoke, Imm(a)));

                x86::Gp condition = cc.new_gp32();
                invoke->set_ret(0, condition);

                cc.test(condition, condition);
                cc.jnz(labels[static_cast<size_t>(target)]);

                cc.bind(done);

                break;
            }

                // ----------------------------------------------------
                // TFORPREP
                // ----------------------------------------------------

            case lua50::OP_TFORPREP: {
                const int sbx    = bx - MAXARG_sBx;
                const int target = static_cast<int>(pc) + 1 + sbx;

                if (target < 0 || target > static_cast<int>(chunk.code.size())) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                InvokeNode* invoke = nullptr;

                POLYLUA_EMIT(emit_runtime_call(
                    cc, L, shim, ci, offsetof(RuntimeShim, tfor_prep),
                    FuncSignature::build<int, void*, void*, int>(), invoke, Imm(a)));

                cc.jmp(labels[static_cast<size_t>(target)]);

                break;
            }

                // ----------------------------------------------------
                // TFORLOOP
                // ----------------------------------------------------

            case lua50::OP_TFORLOOP: {
                if (a + c + 2 >= chunk.max_stack || pc + 1 >= chunk.code.size() ||
                    lua50::get_opcode(chunk.code[pc + 1]) != lua50::OP_JMP) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                const int skip_target = static_cast<int>(pc) + 2;

                const int jump_sbx = lua50::get_arg_bx(chunk.code[pc + 1]) - MAXARG_sBx;

                const int jump_target = skip_target + jump_sbx;

                if (jump_target < 0 || jump_target > static_cast<int>(chunk.code.size())) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                InvokeNode* invoke = nullptr;

                POLYLUA_EMIT(emit_runtime_call(
                    cc, L, shim, ci, offsetof(RuntimeShim, tfor_loop),
                    FuncSignature::build<int, void*, void*, int, int>(), invoke, Imm(a), Imm(c)));

                x86::Gp condition = cc.new_gp32();
                invoke->set_ret(0, condition);

                cc.test(condition, condition);
                cc.jnz(labels[static_cast<size_t>(jump_target)]);
                cc.jmp(labels[static_cast<size_t>(skip_target)]);

                ++pc;

                break;
            }

                // ----------------------------------------------------
                // SETLIST
                // ----------------------------------------------------

            case lua50::OP_SETLIST:
            case lua50::OP_SETLISTO: {
                InvokeNode* invoke = nullptr;

                const int open = (op == lua50::OP_SETLISTO) ? 1 : 0;

                POLYLUA_EMIT(
                    emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, set_list),
                                      FuncSignature::build<void, void*, void*, int, int, int>(),
                                      invoke, Imm(a), Imm(bx), Imm(open)));

                break;
            }

                // ----------------------------------------------------
                // GETGLOBAL
                // ----------------------------------------------------

            case lua50::OP_GETGLOBAL: {
                if (a < 0 || a >= chunk.max_stack || bx < 0 ||
                    static_cast<size_t>(bx) >= chunk.constants.size() ||
                    !std::holds_alternative<std::string>(
                        chunk.constants[static_cast<size_t>(bx)])) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                InvokeNode* invoke = nullptr;

                POLYLUA_EMIT(emit_runtime_call(
                    cc, L, shim, ci, offsetof(RuntimeShim, get_global),
                    FuncSignature::build<void, void*, void*, int, int>(), invoke, Imm(a), Imm(bx)));

                break;
            }

                // ----------------------------------------------------
                // SETGLOBAL
                // ----------------------------------------------------

            case lua50::OP_SETGLOBAL: {
                if (a < 0 || a >= chunk.max_stack || bx < 0 ||
                    static_cast<size_t>(bx) >= chunk.constants.size() ||
                    !std::holds_alternative<std::string>(
                        chunk.constants[static_cast<size_t>(bx)])) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                InvokeNode* invoke = nullptr;

                POLYLUA_EMIT(emit_runtime_call(
                    cc, L, shim, ci, offsetof(RuntimeShim, set_global),
                    FuncSignature::build<void, void*, void*, int, int>(), invoke, Imm(a), Imm(bx)));

                break;
            }

                // ----------------------------------------------------
                // GETTABLE
                // ----------------------------------------------------

            case lua50::OP_GETTABLE: {
                if (a < 0 || a >= chunk.max_stack || b < 0 || b >= chunk.max_stack) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                const RuntimeOperand key = decode_rk(c);

                if (!is_valid_operand(chunk, key)) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                POLYLUA_EMIT(emit_get_table(cc, L, shim, ci, a, b, key.kind, key.index,
                                            static_cast<int>(pc + 1)));

                break;
            }

                // ----------------------------------------------------
                // SETTABLE
                // ----------------------------------------------------

            case lua50::OP_SETTABLE: {
                if (a < 0 || a >= chunk.max_stack) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                const RuntimeOperand key   = decode_rk(b);
                const RuntimeOperand value = decode_rk(c);

                if (!is_valid_operand(chunk, key) || !is_valid_operand(chunk, value)) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                POLYLUA_EMIT(emit_set_table(cc, L, shim, ci, a, key.kind, key.index, value.kind,
                                            value.index, static_cast<int>(pc + 1)));

                break;
            }

                // ----------------------------------------------------
                // NEWTABLE
                // ----------------------------------------------------

            case lua50::OP_NEWTABLE: {
                if (a < 0 || a >= chunk.max_stack) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                int array_size_hint = b;

                if (b >= 8) {
                    const unsigned int shift = static_cast<unsigned int>((b >> 3) - 1);

                    const unsigned int mantissa = static_cast<unsigned int>((b & 7) + 8);

                    if (shift >= static_cast<unsigned int>(std::numeric_limits<int>::digits) ||
                        mantissa >
                            (static_cast<unsigned int>(std::numeric_limits<int>::max()) >> shift)) {
                        throw AsmJitCompileFailure{Error::kInvalidArgument};
                    }

                    array_size_hint = static_cast<int>(mantissa << shift);
                }

                InvokeNode* invoke = nullptr;

                POLYLUA_EMIT(
                    emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, new_table),
                                      FuncSignature::build<void, void*, void*, int, int, int>(),
                                      invoke, Imm(a), Imm(array_size_hint), Imm(c)));

                break;
            }

                // ----------------------------------------------------
                // SELF
                // ----------------------------------------------------

            case lua50::OP_SELF: {
                if (a < 0 || a + 1 >= chunk.max_stack || b < 0 || b >= chunk.max_stack) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                const RuntimeOperand key = decode_rk(c);

                if (!is_valid_operand(chunk, key)) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                if (key.kind == RuntimeOperandKind::Constant &&
                    !std::holds_alternative<std::string>(chunk.constants[key.index])) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                InvokeNode* invoke = nullptr;

                POLYLUA_EMIT(emit_runtime_call(
                    cc, L, shim, ci, offsetof(RuntimeShim, self),
                    FuncSignature::build<void, void*, void*, int, int, uint32_t, uint32_t>(),
                    invoke, Imm(a), Imm(b), Imm(static_cast<uint32_t>(key.kind)), Imm(key.index)));

                break;
            }

                // ----------------------------------------------------
                // CONCAT
                // ----------------------------------------------------

            case lua50::OP_CONCAT: {
                if (a < 0 || a >= chunk.max_stack || b > c || c >= chunk.max_stack) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                InvokeNode* invoke = nullptr;

                POLYLUA_EMIT(
                    emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, concat),
                                      FuncSignature::build<void, void*, void*, int, int, int>(),
                                      invoke, Imm(a), Imm(b), Imm(c)));

                break;
            }

                // ----------------------------------------------------
                // JMP
                // ----------------------------------------------------

            case lua50::OP_JMP: {
                const int sbx    = bx - MAXARG_sBx;
                const int target = static_cast<int>(pc) + 1 + sbx;

                if (target < 0 || target > static_cast<int>(chunk.code.size())) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                cc.jmp(labels[static_cast<size_t>(target)]);

                break;
            }

                // ----------------------------------------------------
                // EQ / LT / LE
                // ----------------------------------------------------

            case lua50::OP_EQ:
            case lua50::OP_LT:
            case lua50::OP_LE: {
                if (a > 1 || pc + 1 >= chunk.code.size() ||
                    lua50::get_opcode(chunk.code[pc + 1]) != lua50::OP_JMP) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                const RuntimeOperand lhs = decode_rk(b);
                const RuntimeOperand rhs = decode_rk(c);

                if (!is_valid_operand(chunk, lhs) || !is_valid_operand(chunk, rhs)) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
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
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                Label fallback        = cc.new_label();
                Label have_comparison = cc.new_label();

                x86::Gp comparison = cc.new_gp32();

                double lhs_constant = 0.0;
                double rhs_constant = 0.0;

                const bool lhs_numeric_constant = get_numeric_constant(chunk, lhs, lhs_constant);

                const bool rhs_numeric_constant = get_numeric_constant(chunk, rhs, rhs_constant);

                const bool has_non_numeric_constant =
                    (lhs.kind == RuntimeOperandKind::Constant && !lhs_numeric_constant) ||
                    (rhs.kind == RuntimeOperandKind::Constant && !rhs_numeric_constant);

                if (has_non_numeric_constant) {
                    cc.jmp(fallback);
                } else {
                    const bool lhs_register = lhs.kind == RuntimeOperandKind::Register;

                    const bool rhs_register = rhs.kind == RuntimeOperandKind::Register;

                    const bool needs_lua_state = lhs_register || rhs_register;

                    x86::Gp lhs_address;
                    x86::Gp rhs_address;
                    x86::Gp lhs_type;
                    x86::Gp rhs_type;

                    // Resolve all register addresses and tags once.
                    if (needs_lua_state) {
                        emit_null_state_fallback(cc, L, fallback);

                        const x86::Gp base = emit_load_register_base(cc, L);

                        if (lhs_register) {
                            lhs_address = emit_register_address_from_base(
                                cc, base, static_cast<int>(lhs.index));

                            lhs_type = emit_load_tvalue_type(cc, lhs_address);
                        }

                        if (rhs_register) {
                            rhs_address = emit_register_address_from_base(
                                cc, base, static_cast<int>(rhs.index));

                            rhs_type = emit_load_tvalue_type(cc, rhs_address);
                        }
                    }

                    // ------------------------------------------------
                    // Native register/register OP_EQ.
                    // ------------------------------------------------

                    if (op == lua50::OP_EQ && lhs_register && rhs_register) {
                        Label non_string_lhs = cc.new_label();
                        Label equality_false = cc.new_label();

                        // Left string?
                        emit_branch_if_not_equal(cc, lhs_type, LUA_TSTRING, non_string_lhs);

                        // If lhs is string, rhs must also be string.
                        emit_branch_if_not_equal(cc, rhs_type, LUA_TSTRING, equality_false);

                        const x86::Gp lhs_string = emit_load_tvalue_pointer(cc, lhs_address);

                        const x86::Gp rhs_string = emit_load_tvalue_pointer(cc, rhs_address);

                        emit_branch_if_not_equal(cc, lhs_string, rhs_string, equality_false);

                        cc.mov(comparison, Imm(1));
                        cc.jmp(have_comparison);

                        cc.bind(equality_false);

                        cc.xor_(comparison, comparison);
                        cc.jmp(have_comparison);

                        cc.bind(non_string_lhs);

                        // Different tags cannot compare equal.
                        cc.cmp(lhs_type, rhs_type);
                        cc.jne(equality_false);

                        // Same non-number types use Lua's equality
                        // implementation, including its metamethod rules.
                        emit_require_tvalue_type(cc, lhs_type, LUA_TNUMBER, fallback);
                    }

                    // ------------------------------------------------
                    // Native register/register OP_LT / OP_LE.
                    // ------------------------------------------------

                    if ((op == lua50::OP_LT || op == lua50::OP_LE) && lhs_register &&
                        rhs_register) {
                        Label non_string_lhs = cc.new_label();

                        emit_branch_if_not_equal(cc, lhs_type, LUA_TSTRING, non_string_lhs);

                        // Lua string ordering requires two strings.
                        emit_require_tvalue_type(cc, rhs_type, LUA_TSTRING, fallback);

                        const x86::Gp lhs_string = emit_load_tvalue_pointer(cc, lhs_address);

                        const x86::Gp rhs_string = emit_load_tvalue_pointer(cc, rhs_address);

                        emit_string_order_comparison(cc, lhs_string, rhs_string, op, comparison,
                                                     have_comparison);

                        cc.bind(non_string_lhs);

                        // The remaining native path requires numbers.
                        emit_require_tvalue_type(cc, lhs_type, LUA_TNUMBER, fallback);

                        emit_require_tvalue_type(cc, rhs_type, LUA_TNUMBER, fallback);
                    }

                    // ------------------------------------------------
                    // Numeric comparisons.
                    //
                    // The register/register case already validated
                    // its type tags above. Mixed cases validate here.
                    // ------------------------------------------------

                    if (lhs_register && !rhs_register) {
                        emit_require_tvalue_type(cc, lhs_type, LUA_TNUMBER, fallback);
                    }

                    if (!lhs_register && rhs_register) {
                        emit_require_tvalue_type(cc, rhs_type, LUA_TNUMBER, fallback);
                    }

                    x86::Vec lhs_number = cc.new_xmm_sd();
                    x86::Vec rhs_number = cc.new_xmm_sd();

                    if (lhs_register) {
                        emit_load_tvalue_number(cc, lhs_address, lhs_number);
                    } else {
                        const x86::Mem constant =
                            cc.new_double_const(ConstPoolScope::kLocal, lhs_constant);

                        cc.movsd(lhs_number, constant);
                    }

                    if (rhs_register) {
                        emit_load_tvalue_number(cc, rhs_address, rhs_number);
                    } else {
                        const x86::Mem constant =
                            cc.new_double_const(ConstPoolScope::kLocal, rhs_constant);

                        cc.movsd(rhs_number, constant);
                    }

                    emit_numeric_comparison(cc, lhs_number, rhs_number, compare_op, comparison,
                                            have_comparison);
                }

                // ------------------------------------------------
                // Lua runtime fallback.
                // ------------------------------------------------

                cc.bind(fallback);

                InvokeNode* invoke = nullptr;

                POLYLUA_EMIT(emit_pc_runtime_call(
                    cc, L, shim, ci, static_cast<int>(pc + 1), offsetof(RuntimeShim, compare),
                    FuncSignature::build<int, void*, void*, uint32_t, uint32_t, uint32_t, uint32_t,
                                         uint32_t>(),
                    invoke, Imm(static_cast<uint32_t>(compare_op)),
                    Imm(static_cast<uint32_t>(lhs.kind)), Imm(lhs.index),
                    Imm(static_cast<uint32_t>(rhs.kind)), Imm(rhs.index)));

                invoke->set_ret(0, comparison);

                // ------------------------------------------------
                // Shared comparison result.
                // ------------------------------------------------

                cc.bind(have_comparison);

                cc.cmp(comparison, Imm(a));
                cc.jne(labels[static_cast<size_t>(skip_target)]);
                cc.jmp(labels[static_cast<size_t>(jump_target)]);

                ++pc;

                break;
            }

                // ----------------------------------------------------
                // TEST
                // ----------------------------------------------------

            case lua50::OP_TEST: {
                if (a < 0 || a >= chunk.max_stack || b < 0 || b >= chunk.max_stack || c > 1 ||
                    pc + 1 >= chunk.code.size() ||
                    lua50::get_opcode(chunk.code[pc + 1]) != lua50::OP_JMP) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                const int skip_target = static_cast<int>(pc) + 2;

                const int jump_sbx = lua50::get_arg_bx(chunk.code[pc + 1]) - MAXARG_sBx;

                const int jump_target = skip_target + jump_sbx;

                if (jump_target < 0 || jump_target > static_cast<int>(chunk.code.size())) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                Label fallback    = cc.new_label();
                Label false_value = cc.new_label();
                Label have_truth  = cc.new_label();

                x86::Gp truth = cc.new_gp32();

                // Native truthiness.
                emit_null_state_fallback(cc, L, fallback);

                const x86::Gp source = emit_register_address(cc, L, b);

                emit_lua_truthiness(cc, source, truth, false_value, have_truth);

                cc.bind(false_value);

                cc.xor_(truth, truth);
                cc.jmp(have_truth);

                // Synthetic/null-state fallback.
                cc.bind(fallback);

                InvokeNode* invoke = nullptr;

                POLYLUA_EMIT(emit_runtime_call(
                    cc, L, shim, ci, offsetof(RuntimeShim, is_truthy),
                    FuncSignature::build<int, void*, void*, int>(), invoke, Imm(b)));

                invoke->set_ret(0, truth);

                // Shared TEST logic.
                cc.bind(have_truth);

                cc.cmp(truth, Imm(c));
                cc.jne(labels[static_cast<size_t>(skip_target)]);

                POLYLUA_EMIT(emit_move(cc, L, shim, ci, a, b));

                cc.jmp(labels[static_cast<size_t>(jump_target)]);

                ++pc;

                break;
            }

                // ----------------------------------------------------
                // CLOSURE
                // ----------------------------------------------------

            case lua50::OP_CLOSURE: {
                if (a < 0 || a >= chunk.max_stack || bx < 0 ||
                    static_cast<size_t>(bx) >= chunk.prototype_upvalue_counts.size()) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                const size_t nups = chunk.prototype_upvalue_counts[static_cast<size_t>(bx)];

                if (pc + nups >= chunk.code.size()) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                for (size_t i = 1; i <= nups; ++i) {
                    const lua50::Instruction capture = chunk.code[pc + i];

                    const lua50::OpCode capture_op = lua50::get_opcode(capture);

                    if (capture_op != lua50::OP_MOVE && capture_op != lua50::OP_GETUPVAL) {
                        throw AsmJitCompileFailure{Error::kInvalidArgument};
                    }

                    if (capture_op == lua50::OP_MOVE &&
                        lua50::get_arg_b(capture) >= chunk.max_stack) {
                        throw AsmJitCompileFailure{Error::kInvalidArgument};
                    }
                }

                InvokeNode* invoke = nullptr;

                POLYLUA_EMIT(
                    emit_runtime_call(
                        cc,
                        L,
                        shim,
                        ci,
                        offsetof(RuntimeShim, create_closure),
                        FuncSignature::build<
                            void,
                            void*,
                            void*,
                            int,
                            int,
                            int>(),
                        invoke,
                        Imm(a),
                        Imm(bx),
                        Imm(static_cast<int>(pc))));

                pc += nups;

                break;
            }

            default: {
                if (out_error)
                    *out_error = "Unsupported Lua 5.0 opcode";

                return nullptr;
            }
            }
        }

        cc.bind(labels[chunk.code.size()]);

        // Defensive return for synthetic chunks that fall through.
        cc.xor_(x86::eax, x86::eax);
        cc.ret();

        cc.end_func();

        if (Error finalize_error = cc.finalize(); finalize_error != Error::kOk) {
            throw AsmJitCompileFailure{finalize_error};
        }

        CompiledLuaFn fn = nullptr;

        if (Error add_error = m_runtime.add(&fn, &code); add_error != Error::kOk) {
            if (out_error)
                *out_error = stringify_error(add_error);

            return nullptr;
        }

        return fn;
    } catch (const AsmJitCompileFailure& failure) {
        if (out_error)
            *out_error = stringify_error(failure.error);

        return nullptr;
    }
}

// ============================================================
// RK decoding
// ============================================================

RuntimeOperand Lua50X64Translator::decode_rk(int operand)
{
    if (operand < 0 || operand > 0x1FF)
        return {};

    if (operand < MAXSTACK) {
        return {RuntimeOperandKind::Register, static_cast<uint32_t>(operand)};
    }

    return {RuntimeOperandKind::Constant, static_cast<uint32_t>(operand - MAXSTACK)};
}

bool Lua50X64Translator::validate_chunk(const BytecodeChunk&, std::string*) const
{
    return false;
}

// ============================================================
// MOVE
// ============================================================

asmjit::Error Lua50X64Translator::emit_move(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                            const asmjit::x86::Gp& shim, const asmjit::x86::Gp& ci,
                                            int dst, int src)
{
    using namespace asmjit;

    Label fallback = cc.new_label();
    Label done     = cc.new_label();

    emit_null_state_fallback(cc, L, fallback);

    const x86::Gp base = emit_load_register_base(cc, L);

    const x86::Gp source = emit_register_address_from_base(cc, base, src);

    const x86::Gp destination = emit_register_address_from_base(cc, base, dst);

    emit_copy_tvalue(cc, source, destination);

    cc.jmp(done);

    cc.bind(fallback);

    InvokeNode* invoke = nullptr;

    POLYLUA_RETURN_IF_ERROR(emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, move),
                                              FuncSignature::build<void, void*, void*, int, int>(),
                                              invoke, Imm(dst), Imm(src)));

    cc.bind(done);

    return Error::kOk;
}

// ============================================================
// LOADBOOL
// ============================================================

asmjit::Error Lua50X64Translator::emit_load_bool(asmjit::x86::Compiler& cc,
                                                 const asmjit::x86::Gp& L,
                                                 const asmjit::x86::Gp& shim,
                                                 const asmjit::x86::Gp& ci, int dst, int value)
{
    using namespace asmjit;

    Label fallback = cc.new_label();
    Label done     = cc.new_label();

    emit_null_state_fallback(cc, L, fallback);

    const x86::Gp base = emit_load_register_base(cc, L);

    const int register_offset = dst * static_cast<int>(sizeof(lua50::TObject));

    cc.mov(
        x86::dword_ptr(base, register_offset + static_cast<int>(offsetof(lua50::TObject, value))),
        Imm(value));

    cc.mov(x86::dword_ptr(base, register_offset + static_cast<int>(offsetof(lua50::TObject, tt))),
           Imm(LUA_TBOOLEAN));

    cc.jmp(done);

    cc.bind(fallback);

    InvokeNode* invoke = nullptr;

    POLYLUA_RETURN_IF_ERROR(emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, set_boolean),
                                              FuncSignature::build<void, void*, void*, int, int>(),
                                              invoke, Imm(dst), Imm(value)));

    cc.bind(done);

    return Error::kOk;
}

// ============================================================
// LOADNIL
// ============================================================

asmjit::Error Lua50X64Translator::emit_load_nil(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                                const asmjit::x86::Gp& shim,
                                                const asmjit::x86::Gp& ci, int first, int last)
{
    using namespace asmjit;

    if (first < 0 || last < first)
        return Error::kInvalidArgument;

    Label fallback = cc.new_label();
    Label done     = cc.new_label();

    emit_null_state_fallback(cc, L, fallback);

    const x86::Gp base = emit_load_register_base(cc, L);

    // Equivalent to setnilvalue(). Only the type tag changes.
    for (int reg = first; reg <= last; ++reg) {
        const int offset = reg * static_cast<int>(sizeof(lua50::TObject)) +
                           static_cast<int>(offsetof(lua50::TObject, tt));

        cc.mov(x86::dword_ptr(base, offset), Imm(LUA_TNIL));
    }

    cc.jmp(done);

    cc.bind(fallback);

    InvokeNode* invoke = nullptr;

    POLYLUA_RETURN_IF_ERROR(emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, set_nil_range),
                                              FuncSignature::build<void, void*, void*, int, int>(),
                                              invoke, Imm(first), Imm(last)));

    cc.bind(done);

    return Error::kOk;
}

// ============================================================
// Binary arithmetic
// ============================================================

asmjit::Error
Lua50X64Translator::emit_binary_arithmetic(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                           const asmjit::x86::Gp& shim, const asmjit::x86::Gp& ci,
                                           const BytecodeChunk& chunk, lua50::OpCode op,
                                           int dst_reg, int lhs_operand, int rhs_operand)
{
    using namespace asmjit;

    const RuntimeOperand lhs_decoded = decode_rk(lhs_operand);

    const RuntimeOperand rhs_decoded = decode_rk(rhs_operand);

    if (!is_valid_operand(chunk, lhs_decoded) || !is_valid_operand(chunk, rhs_decoded)) {
        return Error::kInvalidArgument;
    }

    x86::Vec lhs = cc.new_xmm_sd();
    x86::Vec rhs = cc.new_xmm_sd();

    auto emit_operand = [&](const RuntimeOperand& operand, const x86::Vec& destination) -> Error {
        if (operand.kind == RuntimeOperandKind::Register) {
            return emit_load_register(cc, L, shim, ci, static_cast<int>(operand.index),
                                      destination);
        }

        const double* number = std::get_if<double>(&chunk.constants[operand.index]);

        if (number == nullptr)
            return Error::kInvalidArgument;

        return emit_load_constant(cc, *number, destination);
    };

    POLYLUA_RETURN_IF_ERROR(emit_operand(lhs_decoded, lhs));

    POLYLUA_RETURN_IF_ERROR(emit_operand(rhs_decoded, rhs));

    switch (op) {
    case lua50::OP_ADD:
        cc.addsd(lhs, rhs);
        break;

    case lua50::OP_SUB:
        cc.subsd(lhs, rhs);
        break;

    case lua50::OP_MUL:
        cc.mulsd(lhs, rhs);
        break;

    case lua50::OP_DIV:
        cc.divsd(lhs, rhs);
        break;

    case lua50::OP_POW:
        POLYLUA_RETURN_IF_ERROR(emit_pow(cc, lhs, lhs, rhs));
        break;

    default:
        return Error::kInvalidArgument;
    }

    return emit_store_register(cc, L, shim, ci, dst_reg, lhs);
}

// ============================================================
// Register load
// ============================================================

asmjit::Error Lua50X64Translator::emit_load_register(asmjit::x86::Compiler& cc,
                                                     const asmjit::x86::Gp& L,
                                                     const asmjit::x86::Gp& shim,
                                                     const asmjit::x86::Gp& ci, int reg,
                                                     const asmjit::x86::Vec& dst)
{
    using namespace asmjit;

    Label fallback = cc.new_label();
    Label done     = cc.new_label();

    emit_null_state_fallback(cc, L, fallback);

    const x86::Gp address = emit_register_address(cc, L, reg);

    const x86::Gp type = emit_load_tvalue_type(cc, address);

    emit_require_tvalue_type(cc, type, LUA_TNUMBER, fallback);

    emit_load_tvalue_number(cc, address, dst);

    cc.jmp(done);

    cc.bind(fallback);

    InvokeNode* invoke = nullptr;

    POLYLUA_RETURN_IF_ERROR(emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, get_num),
                                              FuncSignature::build<double, void*, void*, int>(),
                                              invoke, Imm(reg)));

    invoke->set_ret(0, dst);

    cc.bind(done);

    return Error::kOk;
}

// ============================================================
// Register store
// ============================================================

asmjit::Error Lua50X64Translator::emit_store_register(asmjit::x86::Compiler& cc,
                                                      const asmjit::x86::Gp& L,
                                                      const asmjit::x86::Gp& shim,
                                                      const asmjit::x86::Gp& ci, int reg,
                                                      const asmjit::x86::Vec& src)
{
    using namespace asmjit;

    Label fallback = cc.new_label();
    Label done     = cc.new_label();

    emit_null_state_fallback(cc, L, fallback);

    const x86::Gp address = emit_register_address(cc, L, reg);

    cc.mov(x86::dword_ptr(address, static_cast<int32_t>(offsetof(lua50::TObject, tt))),
           Imm(LUA_TNUMBER));

    cc.movsd(x86::qword_ptr(address, static_cast<int32_t>(offsetof(lua50::TObject, value))), src);

    cc.jmp(done);

    cc.bind(fallback);

    InvokeNode* invoke = nullptr;

    POLYLUA_RETURN_IF_ERROR(emit_runtime_call(
        cc, L, shim, ci, offsetof(RuntimeShim, set_num),
        FuncSignature::build<void, void*, void*, int, double>(), invoke, Imm(reg), src));

    cc.bind(done);

    return Error::kOk;
}

// ============================================================
// Constant load
// ============================================================

asmjit::Error Lua50X64Translator::emit_load_constant(asmjit::x86::Compiler& cc, double value,
                                                     const asmjit::x86::Vec& dst)
{
    using namespace asmjit;

    const x86::Mem constant = cc.new_double_const(ConstPoolScope::kLocal, value);

    cc.movsd(dst, constant);

    return Error::kOk;
}

// ============================================================
// Arithmetic primitives
// ============================================================

asmjit::Error Lua50X64Translator::emit_add(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& dst,
                                           const asmjit::x86::Vec& lhs, const asmjit::x86::Vec& rhs)
{
    cc.movsd(dst, lhs);
    cc.addsd(dst, rhs);
    return asmjit::Error::kOk;
}

asmjit::Error Lua50X64Translator::emit_sub(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& dst,
                                           const asmjit::x86::Vec& lhs, const asmjit::x86::Vec& rhs)
{
    cc.movsd(dst, lhs);
    cc.subsd(dst, rhs);
    return asmjit::Error::kOk;
}

asmjit::Error Lua50X64Translator::emit_mul(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& dst,
                                           const asmjit::x86::Vec& lhs, const asmjit::x86::Vec& rhs)
{
    cc.movsd(dst, lhs);
    cc.mulsd(dst, rhs);
    return asmjit::Error::kOk;
}

asmjit::Error Lua50X64Translator::emit_div(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& dst,
                                           const asmjit::x86::Vec& lhs, const asmjit::x86::Vec& rhs)
{
    cc.movsd(dst, lhs);
    cc.divsd(dst, rhs);
    return asmjit::Error::kOk;
}

asmjit::Error Lua50X64Translator::emit_pow(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& dst,
                                           const asmjit::x86::Vec& lhs, const asmjit::x86::Vec& rhs)
{
    using namespace asmjit;

    using PowFunction = double (*)(double, double);

    const PowFunction pow_function = static_cast<PowFunction>(&std::pow);

    const uint64_t target = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(pow_function));

    InvokeNode* invoke = nullptr;

    cc.invoke(Out(invoke), target, FuncSignature::build<double, double, double>());

    invoke->set_arg(0, lhs);
    invoke->set_arg(1, rhs);
    invoke->set_ret(0, dst);

    return Error::kOk;
}

asmjit::Error Lua50X64Translator::emit_unm(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& dst,
                                           const asmjit::x86::Vec& src)
{
    using namespace asmjit;

    static constexpr uint64_t sign_mask[2] = {0x8000000000000000ULL, 0};

    const x86::Mem mask = cc.new_const(ConstPoolScope::kLocal, sign_mask, sizeof(sign_mask));

    cc.movsd(dst, src);
    cc.xorpd(dst, mask);

    return Error::kOk;
}

// ============================================================
// C-call support
// ============================================================

void finish_c_call_with_return_hook(void* state, int nresults)
{
    lua50::lua_State* L = static_cast<lua50::lua_State*>(state);

    lua50::StkId first_result = L->top - nresults;

    lua50::luaD_poscall(L, 0, first_result);

    L->top = L->ci->top;
}

// ============================================================
// CALL instruction
// ============================================================

asmjit::Error Lua50X64Translator::emit_call_instruction(asmjit::x86::Compiler& cc,
                                                        const asmjit::x86::Gp& L,
                                                        const asmjit::x86::Gp& shim,
                                                        const asmjit::x86::Gp& ci, int base, int b,
                                                        int c, int next_pc)
{
    using namespace asmjit;

    Label fallback = cc.new_label();
    Label done     = cc.new_label();

#if !defined(LUA_COMPATUPVALUES) && !defined(LUA_HARDSTACKTESTS) && \
    !defined(POLYLUA_DISABLE_NATIVE_C_CALLS)

    // Native specialization: fixed zero-result C calls.
    if (c == 1) {
        Label yielded          = cc.new_label();
        Label finish_with_hook = cc.new_label();

        emit_null_state_fallback(cc, L, fallback);

        // Native fast path is only valid without active hooks.
        x86::Gp hookmask = cc.new_gp32();

        cc.movzx(hookmask,
                 x86::byte_ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, hookmask))));

        emit_branch_if_not_zero(cc, hookmask, fallback);

        // Do not grow CallInfo in the generated fast path.
        // Fall back to luaD_precall() when the array is full.
        x86::Gp current_ci = cc.new_gp_ptr();
        x86::Gp next_ci    = cc.new_gp_ptr();
        x86::Gp end_ci     = cc.new_gp_ptr();

        cc.mov(current_ci, x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, ci))));

        cc.lea(next_ci, x86::ptr(current_ci, static_cast<int32_t>(sizeof(lua50::CallInfo))));

        cc.mov(end_ci, x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, end_ci))));

        cc.cmp(next_ci, end_ci);
        cc.je(fallback);

        // Calculate R(A).
        const x86::Gp function_address = emit_register_address(cc, L, base);

        const x86::Gp type = emit_load_tvalue_type(cc, function_address);

        emit_require_tvalue_type(cc, type, LUA_TFUNCTION, fallback);

        const x86::Gp closure = emit_load_tvalue_pointer(cc, function_address);

        x86::Gp is_c = cc.new_gp32();

        cc.movzx(is_c,
                 x86::byte_ptr(closure, static_cast<int32_t>(offsetof(lua50::CClosure, isC))));

        // Closure::c.isC must be nonzero.
        cc.test(is_c, is_c);
        cc.jz(fallback);

        x86::Gp c_function = cc.new_gp_ptr();

        cc.mov(c_function,
               x86::qword_ptr(closure, static_cast<int32_t>(offsetof(lua50::CClosure, f))));

        // B == 0 means the previous instruction established L->top.
        if (b != 0) {
            const int64_t top_offset = static_cast<int64_t>(b) * sizeof(lua50::TObject);

            if (top_offset > std::numeric_limits<int32_t>::max()) {
                return Error::kInvalidArgument;
            }

            x86::Gp argument_top = cc.new_gp_ptr();

            cc.lea(argument_top, x86::ptr(function_address, static_cast<int32_t>(top_offset)));

            cc.mov(x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, top))),
                   argument_top);
        }

        // Save caller's next PC.
        const int64_t pc_byte_offset = static_cast<int64_t>(next_pc) * sizeof(lua50::Instruction);

        if (pc_byte_offset > std::numeric_limits<int32_t>::max()) {
            return Error::kInvalidArgument;
        }

        x86::Gp register_base  = cc.new_gp_ptr();
        x86::Gp parent_closure = cc.new_gp_ptr();
        x86::Gp parent_proto   = cc.new_gp_ptr();
        x86::Gp code           = cc.new_gp_ptr();
        x86::Gp saved_pc       = cc.new_gp_ptr();

        cc.mov(register_base, x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, base))));

        const int closure_value_offset = -static_cast<int>(sizeof(lua50::TObject)) +
                                         static_cast<int>(offsetof(lua50::TObject, value));

        cc.mov(parent_closure, x86::qword_ptr(register_base, closure_value_offset));

        constexpr int closure_proto_offset = static_cast<int>(offsetof(lua50::Closure, l)) +
                                             static_cast<int>(offsetof(lua50::LClosure, p));

        cc.mov(parent_proto, x86::ptr(parent_closure, closure_proto_offset));

        cc.mov(code, x86::ptr(parent_proto, static_cast<int32_t>(offsetof(lua50::Proto, code))));

        cc.lea(saved_pc, x86::ptr(code, static_cast<int32_t>(pc_byte_offset)));

        cc.mov(current_ci, x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, ci))));

        // CallInfo::u begins with u.l.savedpc.
        cc.mov(x86::qword_ptr(current_ci, static_cast<int32_t>(offsetof(lua50::CallInfo, u))),
               saved_pc);

        // Save the function's stack-relative position.
        // luaD_checkstack() may relocate the Lua stack.
        x86::Gp stack_base      = cc.new_gp_ptr();
        x86::Gp function_offset = cc.new_gp_ptr();

        cc.mov(stack_base, x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, stack))));

        cc.mov(function_offset, function_address);
        cc.sub(function_offset, stack_base);

        // Direct luaD_checkstack bridge.
        InvokeNode* checkstack_invoke = nullptr;

        const uint64_t checkstack_target =
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&lua50::jit_checkstack));

        cc.invoke(Out(checkstack_invoke), checkstack_target,
                  FuncSignature::build<void, void*, int>());

        checkstack_invoke->set_arg(0, L);
        checkstack_invoke->set_arg(1, Imm(LUA_MINSTACK));

        // Restore R(A) after potential stack relocation.
        cc.mov(stack_base, x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, stack))));

        cc.mov(function_address, stack_base);
        cc.add(function_address, function_offset);

        // Create the C CallInfo frame.
        x86::Gp callee_ci   = cc.new_gp_ptr();
        x86::Gp callee_base = cc.new_gp_ptr();
        x86::Gp current_top = cc.new_gp_ptr();
        x86::Gp callee_top  = cc.new_gp_ptr();

        cc.mov(current_ci, x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, ci))));

        cc.lea(callee_ci, x86::ptr(current_ci, static_cast<int32_t>(sizeof(lua50::CallInfo))));

        cc.mov(x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, ci))), callee_ci);

        cc.lea(callee_base,
               x86::ptr(function_address, static_cast<int32_t>(sizeof(lua50::TObject))));

        cc.mov(x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, base))), callee_base);

        cc.mov(x86::ptr(callee_ci, static_cast<int32_t>(offsetof(lua50::CallInfo, base))),
               callee_base);

        cc.mov(current_top, x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, top))));

        cc.lea(callee_top,
               x86::ptr(current_top, static_cast<int32_t>(LUA_MINSTACK * sizeof(lua50::TObject))));

        cc.mov(x86::ptr(callee_ci, static_cast<int32_t>(offsetof(lua50::CallInfo, top))),
               callee_top);

        cc.mov(x86::dword_ptr(callee_ci, static_cast<int32_t>(offsetof(lua50::CallInfo, state))),
               Imm(CI_C));

        // Direct native invocation of Closure::c.f.
        InvokeNode* c_call_invoke = nullptr;

        cc.invoke(Out(c_call_invoke), c_function, FuncSignature::build<int, void*>());

        x86::Gp nresults = cc.new_gp32();

        c_call_invoke->set_arg(0, L);
        c_call_invoke->set_ret(0, nresults);

        // Negative result means yielded.
        cc.test(nresults, nresults);
        cc.js(yielded);

        // The C function may have enabled return hooks.
        cc.movzx(hookmask,
                 x86::byte_ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, hookmask))));

        cc.and_(hookmask, Imm(LUA_MASKRET));
        cc.test(hookmask, hookmask);
        cc.jnz(finish_with_hook);

        // Fast completion.
        x86::Gp completed_ci = cc.new_gp_ptr();
        x86::Gp caller_ci    = cc.new_gp_ptr();
        x86::Gp caller_base  = cc.new_gp_ptr();
        x86::Gp caller_top   = cc.new_gp_ptr();

        cc.mov(completed_ci, x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, ci))));

        // Reload L->ci because nested Lua calls may have caused
        // CallInfo reallocation.
        cc.lea(caller_ci, x86::ptr(completed_ci, -static_cast<int32_t>(sizeof(lua50::CallInfo))));

        cc.mov(x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, ci))), caller_ci);

        cc.mov(caller_base,
               x86::ptr(caller_ci, static_cast<int32_t>(offsetof(lua50::CallInfo, base))));

        cc.mov(x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, base))), caller_base);

        cc.mov(caller_top,
               x86::ptr(caller_ci, static_cast<int32_t>(offsetof(lua50::CallInfo, top))));

        cc.mov(x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, top))), caller_top);

        cc.jmp(done);

        // Return-hook fallback.
        cc.bind(finish_with_hook);

        InvokeNode* hook_completion = nullptr;

        const uint64_t hook_completion_target =
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&finish_c_call_with_return_hook));

        cc.invoke(Out(hook_completion), hook_completion_target,
                  FuncSignature::build<void, void*, int>());

        hook_completion->set_arg(0, L);
        hook_completion->set_arg(1, nresults);

        cc.jmp(done);

        // Yield: preserve the C frame and return nullptr.
        cc.bind(yielded);

        x86::Gp yielding_ci     = cc.new_gp_ptr();
        x86::Gp yielding_caller = cc.new_gp_ptr();

        cc.mov(yielding_ci, x86::ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, ci))));

        cc.lea(yielding_caller,
               x86::ptr(yielding_ci, -static_cast<int32_t>(sizeof(lua50::CallInfo))));

        cc.mov(
            x86::dword_ptr(yielding_caller, static_cast<int32_t>(offsetof(lua50::CallInfo, state))),
            Imm(CI_SAVEDPC));

        cc.xor_(x86::eax, x86::eax);
        cc.ret();
    }

#endif

    // Generic callback fallback.
    cc.bind(fallback);

    InvokeNode* invoke = nullptr;

    POLYLUA_RETURN_IF_ERROR(
        emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, call),
                          FuncSignature::build<int, void*, void*, int, int, int, int>(), invoke,
                          Imm(base), Imm(b), Imm(c), Imm(next_pc)));

    x86::Gp status = cc.new_gp32();

    invoke->set_ret(0, status);

    cc.test(status, status);

    // Zero = normal completion. Nonzero = yielded.
    cc.jz(done);

    cc.xor_(x86::eax, x86::eax);
    cc.ret();

    cc.bind(done);

    return Error::kOk;
}

// ============================================================
// GETTABLE
// ============================================================

asmjit::Error Lua50X64Translator::emit_get_table(asmjit::x86::Compiler& cc,
                                                 const asmjit::x86::Gp& L,
                                                 const asmjit::x86::Gp& shim,
                                                 const asmjit::x86::Gp& ci, int dst, int table_reg,
                                                 RuntimeOperandKind key_kind, uint32_t key_index,
                                                 int next_pc)
{
    using namespace asmjit;

    Label fallback = cc.new_label();
    Label done     = cc.new_label();

    if (key_kind == RuntimeOperandKind::Register &&
        key_index <= static_cast<uint32_t>(std::numeric_limits<int>::max())) {
        x86::Gp table;
        x86::Gp element;

        emit_array_element_address(cc, L, table_reg, static_cast<int>(key_index), fallback, table,
                                   element);

        const x86::Gp element_type = emit_load_tvalue_type(cc, element);

        emit_branch_if_equal(cc, element_type, LUA_TNIL, fallback);

        const x86::Gp destination = emit_register_address(cc, L, dst);

        emit_copy_tvalue(cc, element, destination);

        cc.jmp(done);
    }

    cc.bind(fallback);

    InvokeNode* invoke = nullptr;

    POLYLUA_RETURN_IF_ERROR(emit_pc_runtime_call(
        cc, L, shim, ci, next_pc, offsetof(RuntimeShim, get_table),
        FuncSignature::build<void, void*, void*, int, int, uint32_t, uint32_t>(), invoke, Imm(dst),
        Imm(table_reg), Imm(static_cast<uint32_t>(key_kind)), Imm(key_index)));

    cc.bind(done);

    return Error::kOk;
}

// ============================================================
// SETTABLE
// ============================================================

asmjit::Error
Lua50X64Translator::emit_set_table(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                   const asmjit::x86::Gp& shim, const asmjit::x86::Gp& ci,
                                   int table_reg, RuntimeOperandKind key_kind, uint32_t key_index,
                                   RuntimeOperandKind value_kind, uint32_t value_index, int next_pc)
{
    using namespace asmjit;

    Label fallback = cc.new_label();
    Label done     = cc.new_label();

    if (key_kind == RuntimeOperandKind::Register && value_kind == RuntimeOperandKind::Register &&
        key_index <= static_cast<uint32_t>(std::numeric_limits<int>::max()) &&
        value_index <= static_cast<uint32_t>(std::numeric_limits<int>::max())) {
        x86::Gp table;
        x86::Gp element;

        emit_array_element_address(cc, L, table_reg, static_cast<int>(key_index), fallback, table,
                                   element);

        const x86::Gp element_type = emit_load_tvalue_type(cc, element);

        Label store_value = cc.new_label();

        // Existing non-nil elements can be overwritten directly.
        cc.cmp(element_type, Imm(LUA_TNIL));
        cc.jne(store_value);

        // Nil elements require a cached absence of __newindex.
        emit_require_cached_no_newindex(cc, table, fallback);

        cc.bind(store_value);

        const x86::Gp source = emit_register_address(cc, L, static_cast<int>(value_index));

        // Match luaH_set(): invalidate the tag-method cache.
        cc.mov(x86::byte_ptr(table, static_cast<int32_t>(offsetof(lua50::Table, flags))), Imm(0));

        emit_copy_tvalue(cc, source, element);

        cc.jmp(done);
    }

    cc.bind(fallback);

    InvokeNode* invoke = nullptr;

    POLYLUA_RETURN_IF_ERROR(emit_pc_runtime_call(
        cc, L, shim, ci, next_pc, offsetof(RuntimeShim, set_table),
        FuncSignature::build<void, void*, void*, int, uint32_t, uint32_t, uint32_t, uint32_t>(),
        invoke, Imm(table_reg), Imm(static_cast<uint32_t>(key_kind)), Imm(key_index),
        Imm(static_cast<uint32_t>(value_kind)), Imm(value_index)));

    cc.bind(done);

    return Error::kOk;
}

// ============================================================
// GETUPVAL
// ============================================================

asmjit::Error Lua50X64Translator::emit_get_upvalue(asmjit::x86::Compiler& cc,
                                                   const asmjit::x86::Gp& L,
                                                   const asmjit::x86::Gp& shim,
                                                   const asmjit::x86::Gp& ci, int dst,
                                                   uint32_t upvalue_index, int next_pc)
{
    using namespace asmjit;

    Label fallback = cc.new_label();
    Label done     = cc.new_label();

    emit_null_state_fallback(cc, L, fallback);

    const x86::Gp upvalue = emit_current_lua_upvalue(cc, ci, upvalue_index, fallback);

    x86::Gp source = cc.new_gp_ptr();

    cc.mov(source, x86::qword_ptr(upvalue, static_cast<int32_t>(offsetof(lua50::UpVal, v))));

    emit_branch_if_zero(cc, source, fallback);

    const x86::Gp destination = emit_register_address(cc, L, dst);

    emit_copy_tvalue(cc, source, destination);

    cc.jmp(done);

    cc.bind(fallback);

    InvokeNode* invoke = nullptr;

    POLYLUA_RETURN_IF_ERROR(
        emit_pc_runtime_call(cc, L, shim, ci, next_pc, offsetof(RuntimeShim, get_upvalue),
                             FuncSignature::build<void, void*, void*, int, int>(), invoke, Imm(dst),
                             Imm(static_cast<int>(upvalue_index))));

    cc.bind(done);

    return Error::kOk;
}

// ============================================================
// SETUPVAL
// ============================================================

asmjit::Error Lua50X64Translator::emit_set_upvalue(asmjit::x86::Compiler& cc,
                                                   const asmjit::x86::Gp& L,
                                                   const asmjit::x86::Gp& shim,
                                                   const asmjit::x86::Gp& ci, int src,
                                                   uint32_t upvalue_index, int next_pc)
{
    using namespace asmjit;

    Label fallback = cc.new_label();
    Label done     = cc.new_label();

    emit_null_state_fallback(cc, L, fallback);

    const x86::Gp upvalue = emit_current_lua_upvalue(cc, ci, upvalue_index, fallback);

    x86::Gp destination = cc.new_gp_ptr();

    cc.mov(destination, x86::qword_ptr(upvalue, static_cast<int32_t>(offsetof(lua50::UpVal, v))));

    emit_branch_if_zero(cc, destination, fallback);

    const x86::Gp source = emit_register_address(cc, L, src);

    emit_copy_tvalue(cc, source, destination);

    cc.jmp(done);

    cc.bind(fallback);

    InvokeNode* invoke = nullptr;

    POLYLUA_RETURN_IF_ERROR(
        emit_pc_runtime_call(cc, L, shim, ci, next_pc, offsetof(RuntimeShim, set_upvalue),
                             FuncSignature::build<void, void*, void*, int, int>(), invoke, Imm(src),
                             Imm(static_cast<int>(upvalue_index))));

    cc.bind(done);

    return Error::kOk;
}

#undef POLYLUA_RETURN_IF_ERROR
#undef POLYLUA_EMIT

} // namespace polylua