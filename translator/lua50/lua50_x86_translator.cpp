#include <core/lua50.hpp>
#include <translator/emitter_x86.hpp>
#include <translator/lua50/lua50_x86_translator.hpp>
#include <translator/lua50/lua50_x86_translator_metrics.hpp>
#include <translator/lua50/mem/lua_state.hpp>
#include <translator/lua50/mem/call_info.hpp>


#include <chrono>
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
static_assert(std::is_standard_layout_v<lua50::LClosure>);
static_assert(std::is_standard_layout_v<lua50::Table>);
static_assert(sizeof(lua50::lua_Number) == sizeof(double));
static_assert(sizeof(lua50::TObject) == 16, "Lua 5.0 x64 TValue layout expected");

thread_local Lua50CompileMetrics g_lua50_compile_metrics{};

class CompileTotalTimer final
{
public:
    CompileTotalTimer() noexcept : m_start(std::chrono::steady_clock::now()) {}

    ~CompileTotalTimer() noexcept
    {
        g_lua50_compile_metrics.total_nanoseconds =
            static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                      std::chrono::steady_clock::now() - m_start)
                                      .count());
    }

    CompileTotalTimer(const CompileTotalTimer&)            = delete;
    CompileTotalTimer& operator=(const CompileTotalTimer&) = delete;

private:
    std::chrono::steady_clock::time_point m_start;
};

// -----------------------------------------------------------------------------
// Runtime invocation helper
// -----------------------------------------------------------------------------

template <typename... Args>
inline asmjit::InvokeNode* emit_direct_call(asmjit::x86::Compiler& cc, uint64_t target,
                                            const asmjit::FuncSignature& signature, Args&&... args)
{
    using namespace asmjit;

    InvokeNode* invoke = nullptr;
    cc.invoke(Out(invoke), target, signature);

    uint32_t index = 0;
    (invoke->set_arg(index++, std::forward<Args>(args)), ...);
    return invoke;
}

// -----------------------------------------------------------------------------
// Register and TValue access
// -----------------------------------------------------------------------------

inline asmjit::x86::Gp emit_load_register_base(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L)
{
    LuaX86Emitter     emit(cc);
    const LuaStateMem lua(L);

    asmjit::x86::Gp base = cc.new_gp_ptr();
    emit.mov(base, lua.base);

    return base;
}   

inline asmjit::x86::Gp emit_register_address_from_base(asmjit::x86::Compiler& cc,
                                                       const asmjit::x86::Gp& base, int reg)
{
    using namespace asmjit;

    if (reg < 0)
        throw AsmJitCompileFailure{Error::kInvalidArgument};

    const size_t offset = static_cast<size_t>(reg) * sizeof(lua50::TObject);
    if (offset > static_cast<size_t>(std::numeric_limits<int32_t>::max()))
        throw AsmJitCompileFailure{Error::kInvalidArgument};

    x86::Gp address = cc.new_gp_ptr();
    cc.lea(address, x86::ptr(base, static_cast<int32_t>(offset)));
    return address;
}

inline asmjit::x86::Gp emit_register_address(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                             int reg)
{
    return emit_register_address_from_base(cc, emit_load_register_base(cc, L), reg);
}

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
    LuaX86Emitter(cc).branch_if_not_equal(type, expected, fallback);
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
                             const asmjit::x86::Gp& destination, const asmjit::x86::Gp& scratch)
{
    // TObject slots are naturally aligned and distinct slots do not partially
    // overlap. One GP scratch is therefore enough: copy the 64-bit Value and
    // 32-bit tag independently. This avoids both XMM pressure and a second GP
    // live range in small accessors such as GETUPVAL/SETUPVAL.
    constexpr int value_offset = static_cast<int>(offsetof(lua50::TObject, value));
    constexpr int type_offset  = static_cast<int>(offsetof(lua50::TObject, tt));

    cc.mov(scratch, asmjit::x86::qword_ptr(source, value_offset));
    cc.mov(asmjit::x86::qword_ptr(destination, value_offset), scratch);
    cc.mov(scratch.r32(), asmjit::x86::dword_ptr(source, type_offset));
    cc.mov(asmjit::x86::dword_ptr(destination, type_offset), scratch.r32());
}

inline void emit_copy_tvalue(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& source,
                             const asmjit::x86::Gp& destination)
{
    emit_copy_tvalue(cc, source, destination, cc.new_gp64());
}

// -----------------------------------------------------------------------------
// Lua truthiness
// -----------------------------------------------------------------------------

void emit_lua_truthiness(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& source,
                         const asmjit::x86::Gp& result, const asmjit::Label& false_value,
                         const asmjit::Label& have_result)
{
    using namespace asmjit;
    using namespace asmjit::x86;

    const Gp type = emit_load_tvalue_type(cc, source);

    cc.mov(result, Imm(1));
    LuaX86Emitter(cc).branch_if_equal(type, LUA_TNIL, false_value);

    LuaX86Emitter(cc).branch_if_not_equal(type, LUA_TBOOLEAN, have_result);

    LuaX86Emitter(cc).branch_if_equal(
        dword_ptr(source, static_cast<int32_t>(offsetof(lua50::TObject, value))), 0, false_value);
    LuaX86Emitter(cc).jump(have_result);
}

// Implements Lua 5.0's luaC_checkGC macro after the result is rooted.
void emit_lua_gc_check(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L)
{
    using namespace asmjit;
    using namespace asmjit::x86;

    LuaX86Emitter     emit(cc);
    const LuaStateMem lua(L);

    const Gp global = cc.new_gp_ptr();
    emit.mov(global, lua.l_G);

    Label no_collection = cc.new_label();

    if constexpr (sizeof(lua50::lu_mem) == sizeof(uint64_t)) {
        const Gp allocated = cc.new_gp64();
        const Gp threshold = cc.new_gp64();

        cc.mov(allocated,
               qword_ptr(global, static_cast<int32_t>(offsetof(lua50::global_State, nblocks))));
        cc.mov(threshold,
               qword_ptr(global, static_cast<int32_t>(offsetof(lua50::global_State, GCthreshold))));
        emit.branch_if_below(allocated, threshold, no_collection);
    } else if constexpr (sizeof(lua50::lu_mem) == sizeof(uint32_t)) {
        const Gp allocated = cc.new_gp32();
        const Gp threshold = cc.new_gp32();

        cc.mov(allocated,
               dword_ptr(global, static_cast<int32_t>(offsetof(lua50::global_State, nblocks))));
        cc.mov(threshold,
               dword_ptr(global, static_cast<int32_t>(offsetof(lua50::global_State, GCthreshold))));
        emit.branch_if_below(allocated, threshold, no_collection);
    } else {
        static_assert(sizeof(lua50::lu_mem) == sizeof(uint32_t) ||
                          sizeof(lua50::lu_mem) == sizeof(uint64_t),
                      "Unsupported Lua lu_mem width");
    }

    const uint64_t collect_address =
        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&lua50::luaC_collectgarbage));

    emit_direct_call(cc, collect_address, FuncSignature::build<void, void*>(), L);

    emit.bind(no_collection);
}

// -----------------------------------------------------------------------------
// Current Lua closure and constant access
// -----------------------------------------------------------------------------

inline asmjit::x86::Gp emit_current_lua_closure_from_base(asmjit::x86::Compiler& cc,
                                                          const asmjit::x86::Gp& base)
{
    // This helper is used only after the generated entry has established
    // L != nullptr. A running Lua bytecode frame guarantees base[-1] is its
    // Lua closure TValue, so function-tag, null-pointer and isC guards would
    // only duplicate VM invariants on every constant access.
    using namespace asmjit;
    using namespace asmjit::x86;

    Gp function_object = cc.new_gp_ptr();
    cc.lea(function_object, ptr(base, -static_cast<int32_t>(sizeof(lua50::TObject))));

    return emit_load_tvalue_pointer(cc, function_object);
}

// Emits Lua 5.0's OP_CLOSURE construction without going through RuntimeShim.
// All guards are emitted before the first allocation, so fallback never sees a
// partially-created closure.
void emit_create_closure_fast_path(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                   const BytecodeChunk& chunk, size_t pc, int destination_register,
                                   int child_proto_index, size_t capture_count,
                                   const asmjit::Label& fallback, const asmjit::Label& done)
{
    using namespace asmjit;
    using namespace asmjit::x86;

    if (capture_count > std::numeric_limits<uint8_t>::max())
        throw AsmJitCompileFailure{Error::kInvalidArgument};

    const Gp base           = emit_load_register_base(cc, L);
    const Gp parent_closure = emit_current_lua_closure_from_base(cc, base);

    Gp parent_proto = cc.new_gp_ptr();
    cc.mov(parent_proto, ptr(parent_closure, static_cast<int32_t>(offsetof(lua50::LClosure, p))));
    LuaX86Emitter(cc).branch_if_zero(parent_proto, fallback);

    Gp proto_count = cc.new_gp32();
    cc.mov(proto_count,
           dword_ptr(parent_proto, static_cast<int32_t>(offsetof(lua50::Proto, sizep))));
    LuaX86Emitter(cc).branch_if_below_or_equal(proto_count, child_proto_index, fallback);

    Gp child_protos = cc.new_gp_ptr();
    cc.mov(child_protos, ptr(parent_proto, static_cast<int32_t>(offsetof(lua50::Proto, p))));
    LuaX86Emitter(cc).branch_if_zero(child_protos, fallback);

    const size_t proto_offset = static_cast<size_t>(child_proto_index) * sizeof(lua50::Proto*);
    if (proto_offset > static_cast<size_t>(std::numeric_limits<int32_t>::max()))
        throw AsmJitCompileFailure{Error::kInvalidArgument};

    Gp child_proto = cc.new_gp_ptr();
    cc.mov(child_proto, ptr(child_protos, static_cast<int32_t>(proto_offset)));
    LuaX86Emitter(cc).branch_if_zero(child_proto, fallback);

    Gp child_upvalue_count = cc.new_gp32();
    cc.movzx(child_upvalue_count,
             byte_ptr(child_proto, static_cast<int32_t>(offsetof(lua50::Proto, nups))));
    LuaX86Emitter(cc).branch_if_not_equal(child_upvalue_count, static_cast<int32_t>(capture_count),
                                          fallback);

    Gp parent_upvalue_count = cc.new_gp32();
    cc.movzx(parent_upvalue_count,
             byte_ptr(parent_closure, static_cast<int32_t>(offsetof(lua50::LClosure, nupvalues))));

    // Resolve inherited upvalues before allocating anything. This also keeps
    // every possible validation failure on the safe fallback edge.
    std::vector<Gp> inherited_upvalues(capture_count);

    for (size_t index = 0; index < capture_count; ++index) {
        const lua50::Instruction capture = chunk.code[pc + index + 1];
        if (lua50::get_opcode(capture) != lua50::OP_GETUPVAL)
            continue;

        const int parent_index = lua50::get_arg_b(capture);
        if (parent_index < 0)
            throw AsmJitCompileFailure{Error::kInvalidArgument};

        LuaX86Emitter(cc).branch_if_below(parent_upvalue_count, parent_index + 1, fallback);

        const size_t upvalue_offset = offsetof(lua50::LClosure, upvals) +
                                      static_cast<size_t>(parent_index) * sizeof(lua50::UpVal*);

        if (upvalue_offset > static_cast<size_t>(std::numeric_limits<int32_t>::max())) {
            throw AsmJitCompileFailure{Error::kInvalidArgument};
        }

        Gp inherited = cc.new_gp_ptr();
        cc.mov(inherited, qword_ptr(parent_closure, static_cast<int32_t>(upvalue_offset)));
        LuaX86Emitter(cc).branch_if_zero(inherited, fallback);
        inherited_upvalues[index] = inherited;
    }

    // luaF_newLclosure copies the environment TValue from &parent->l.g.
    Gp environment = cc.new_gp_ptr();
    cc.lea(environment, ptr(parent_closure, static_cast<int32_t>(offsetof(lua50::LClosure, g))));

    const uint64_t new_closure_address =
        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&lua50::luaF_newLclosure));

    InvokeNode* new_closure_call = emit_direct_call(
        cc, new_closure_address,
        FuncSignature::build<lua50::Closure*, lua50::lua_State*, int, lua50::TObject*>(), L,
        Imm(static_cast<int>(capture_count)), environment);

    Gp new_closure = cc.new_gp_ptr();
    new_closure_call->set_ret(0, new_closure);

    // Store child Proto* into new_closure->l.p.
    Gp proto_slot = cc.new_gp_ptr();
    cc.lea(proto_slot, ptr(new_closure, static_cast<int32_t>(offsetof(lua50::LClosure, p))));
    cc.mov(ptr(proto_slot), child_proto);

    const uint64_t find_upvalue_address =
        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&lua50::luaF_findupval));

    for (size_t index = 0; index < capture_count; ++index) {
        const lua50::Instruction capture    = chunk.code[pc + index + 1];
        const lua50::OpCode      capture_op = lua50::get_opcode(capture);

        Gp captured_upvalue;

        if (capture_op == lua50::OP_GETUPVAL) {
            captured_upvalue = inherited_upvalues[index];
        } else {
            // OP_MOVE captures an open stack upvalue (or reuses an existing
            // one) through Lua's own luaF_findupval implementation.
            const int source_register = lua50::get_arg_b(capture);
            const Gp  source          = emit_register_address_from_base(cc, base, source_register);

            InvokeNode* find_upvalue_call = emit_direct_call(
                cc, find_upvalue_address,
                FuncSignature::build<lua50::UpVal*, lua50::lua_State*, lua50::TObject*>(), L,
                source);

            captured_upvalue = cc.new_gp_ptr();
            find_upvalue_call->set_ret(0, captured_upvalue);
        }

        const size_t destination_offset =
            offsetof(lua50::LClosure, upvals) + index * sizeof(lua50::UpVal*);

        Gp upvalue_slot = cc.new_gp_ptr();
        cc.lea(upvalue_slot, ptr(new_closure, static_cast<int32_t>(destination_offset)));
        cc.mov(ptr(upvalue_slot), captured_upvalue);
    }

    // Root the closure before running luaC_checkGC.
    const Gp destination = emit_register_address_from_base(cc, base, destination_register);

    cc.mov(dword_ptr(destination, static_cast<int32_t>(offsetof(lua50::TObject, tt))),
           Imm(LUA_TFUNCTION));
    cc.mov(qword_ptr(destination, static_cast<int32_t>(offsetof(lua50::TObject, value))),
           new_closure);

    emit_lua_gc_check(cc, L);
    LuaX86Emitter(cc).jump(done);
}

inline asmjit::x86::Gp emit_proto_constant_address(asmjit::x86::Compiler& cc,
                                                   const asmjit::x86::Gp& closure, uint32_t index)
{
    using namespace asmjit;
    using namespace asmjit::x86;

    const size_t offset = static_cast<size_t>(index) * sizeof(lua50::TObject);

    if (offset > static_cast<size_t>(std::numeric_limits<int32_t>::max()))
        throw AsmJitCompileFailure{Error::kInvalidArgument};

    Gp proto = cc.new_gp_ptr();
    cc.mov(proto, ptr(closure, static_cast<int32_t>(offsetof(lua50::LClosure, p))));

    Gp constants = cc.new_gp_ptr();
    cc.mov(constants, ptr(proto, static_cast<int32_t>(offsetof(lua50::Proto, k))));

    Gp constant = cc.new_gp_ptr();
    cc.lea(constant, ptr(constants, static_cast<int32_t>(offset)));
    return constant;
}

inline asmjit::x86::Gp emit_rk_object_address(asmjit::x86::Compiler& cc,
                                              const asmjit::x86::Gp& base, RuntimeOperandKind kind,
                                              uint32_t index, const asmjit::Label& fallback)
{
    if (kind == RuntimeOperandKind::Register) {
        if (index > static_cast<uint32_t>(std::numeric_limits<int>::max()))
            throw AsmJitCompileFailure{asmjit::Error::kInvalidArgument};

        return emit_register_address_from_base(cc, base, static_cast<int>(index));
    }

    if (kind == RuntimeOperandKind::Constant) {
        const asmjit::x86::Gp closure = emit_current_lua_closure_from_base(cc, base);
        return emit_proto_constant_address(cc, closure, index);
    }

    LuaX86Emitter(cc).jump(fallback);
    return cc.new_gp_ptr();
}

inline asmjit::x86::Gp emit_luaH_getstr(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& table,
                                        const asmjit::x86::Gp& key)
{
    using namespace asmjit;

    const uint64_t target = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&lua50::luaH_getstr));

    InvokeNode* invoke = emit_direct_call(
        cc, target, FuncSignature::build<const lua50::TObject*, lua50::Table*, lua50::TString*>(),
        table, key);

    x86::Gp slot = cc.new_gp_ptr();
    invoke->set_ret(0, slot);
    return slot;
}

inline asmjit::x86::Gp emit_luaH_get(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& table,
                                     const asmjit::x86::Gp& key)
{
    using namespace asmjit;

    const uint64_t target = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&lua50::luaH_get));

    InvokeNode* invoke = emit_direct_call(
        cc, target,
        FuncSignature::build<const lua50::TObject*, lua50::Table*, const lua50::TObject*>(), table,
        key);

    x86::Gp slot = cc.new_gp_ptr();
    invoke->set_ret(0, slot);
    return slot;
}

// Raw string lookup for GETGLOBAL/SETGLOBAL. Globals belong to the currently
// executing closure's environment; they are not necessarily L->_gt.
void emit_table_raw_lookup(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L, int table_reg,
                           RuntimeOperandKind key_kind, uint32_t key_index,
                           const asmjit::Label& fallback, asmjit::x86::Gp& out_table,
                           asmjit::x86::Gp& out_slot, asmjit::x86::Gp& out_base,
                           asmjit::x86::Gp* out_table_object = nullptr)
{
    using namespace asmjit;

    // Callers enter this helper only after selecting the non-null L path.
    out_base = emit_load_register_base(cc, L);

    const x86::Gp table_object = emit_register_address_from_base(cc, out_base, table_reg);

    if (out_table_object != nullptr)
        *out_table_object = table_object;

    emit_require_tvalue_type(cc, emit_load_tvalue_type(cc, table_object), LUA_TTABLE, fallback);

    out_table = emit_load_tvalue_pointer(cc, table_object);

    const x86::Gp key_object = emit_rk_object_address(cc, out_base, key_kind, key_index, fallback);

    out_slot = emit_luaH_get(cc, out_table, key_object);
}

// -----------------------------------------------------------------------------
// Table helpers
// -----------------------------------------------------------------------------

void emit_require_cached_no_newindex(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& table,
                                     const asmjit::Label& fallback)
{
    using namespace asmjit;
    using namespace asmjit::x86;

    Gp    metatable    = cc.new_gp_ptr();
    Gp    flags        = cc.new_gp32();
    Label no_metatable = cc.new_label();

    const uint32_t mask = 1u << static_cast<uint32_t>(lua50::TM_NEWINDEX);

    cc.mov(metatable, qword_ptr(table, static_cast<int32_t>(offsetof(lua50::Table, metatable))));

    // No metatable means there cannot be an __newindex method.
    LuaX86Emitter(cc).branch_if_zero(metatable, no_metatable);

    // A self-metatable invalidates the simple absence-cache assumption.
    LuaX86Emitter(cc).branch_if_equal(metatable, table, fallback);

    cc.movzx(flags, byte_ptr(metatable, static_cast<int32_t>(offsetof(lua50::Table, flags))));

    LuaX86Emitter(cc).branch_if_bits_clear(flags, mask, fallback);

    LuaX86Emitter(cc).bind(no_metatable);
}

void emit_array_element_address(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L, int table_reg,
                                RuntimeOperandKind key_kind, uint32_t key_index,
                                const asmjit::Label& fallback, asmjit::x86::Gp& out_table,
                                asmjit::x86::Gp& out_element, asmjit::x86::Gp* out_base = nullptr,
                                asmjit::x86::Gp* out_table_object = nullptr)
{
    using namespace asmjit;
    using namespace asmjit::x86;

    // Every caller has already selected the non-null Lua-state path.
    Gp base = emit_load_register_base(cc, L);
    if (out_base != nullptr)
        *out_base = base;

    Gp table_object = emit_register_address_from_base(cc, base, table_reg);
    if (out_table_object != nullptr)
        *out_table_object = table_object;

    const Gp key_object = emit_rk_object_address(cc, base, key_kind, key_index, fallback);

    Gp array       = cc.new_gp_ptr();
    Gp size_array  = cc.new_gp32();
    Gp key_integer = cc.new_gp32();
    Gp byte_offset = cc.new_gp_ptr();

    Vec key_number     = cc.new_xmm_sd();
    Vec integer_number = cc.new_xmm_sd();

    emit_require_tvalue_type(cc, emit_load_tvalue_type(cc, table_object), LUA_TTABLE, fallback);

    out_table = emit_load_tvalue_pointer(cc, table_object);

    emit_require_tvalue_type(cc, emit_load_tvalue_type(cc, key_object), LUA_TNUMBER, fallback);

    emit_load_tvalue_number(cc, key_object, key_number);

    // Convert once, reject non-positive/out-of-int-range values, then compare
    // the integer index directly with sizearray. The round-trip check rejects
    // fractional and NaN values. An out-of-range CVTTSD2SI result is INT_MIN,
    // which is rejected by the signed <= 0 test.
    cc.cvttsd2si(key_integer, key_number);
    LuaX86Emitter(cc).branch_if_less_or_equal(key_integer, 0, fallback);

    cc.cvtsi2sd(integer_number, key_integer);
    LuaX86Emitter(cc).compare_double(key_number, integer_number).branch_if_not_equal(fallback);

    cc.mov(size_array,
           dword_ptr(out_table, static_cast<int32_t>(offsetof(lua50::Table, sizearray))));
    LuaX86Emitter(cc).branch_if_above(key_integer, size_array, fallback);

    cc.mov(array, qword_ptr(out_table, static_cast<int32_t>(offsetof(lua50::Table, array))));
    LuaX86Emitter(cc).branch_if_zero(array, fallback);

    cc.mov(byte_offset.r32(), key_integer);
    LuaX86Emitter(cc).dec(byte_offset);
    cc.imul(byte_offset, byte_offset, Imm(static_cast<int32_t>(sizeof(lua50::TObject))));

    out_element = cc.new_gp_ptr();
    cc.mov(out_element, array);
    LuaX86Emitter(cc).add(out_element, byte_offset);
}

// SETLIST uses keys blockBase + 1 through blockBase + count. This fast path
// only writes into an already allocated array range; it never grows a table.
void emit_set_list_array_fast_path(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                   int table_reg, int block_base, int fixed_count,
                                   bool open_results, const asmjit::Label& fallback)
{
    using namespace asmjit;
    using namespace asmjit::x86;

    LuaX86Emitter     emit(cc);
    const LuaStateMem lua(L);

    // OP_SETLIST selects this path only after checking L != nullptr.
    const Gp base         = emit_load_register_base(cc, L);
    const Gp table_object = emit_register_address_from_base(cc, base, table_reg);

    emit_require_tvalue_type(cc, emit_load_tvalue_type(cc, table_object), LUA_TTABLE, fallback);

    const Gp table = emit_load_tvalue_pointer(cc, table_object);

    Gp size_array = cc.new_gp32();
    cc.mov(size_array, dword_ptr(table, static_cast<int32_t>(offsetof(lua50::Table, sizearray))));

    if (!open_results) {
        if (fixed_count <= 0 || block_base < 0 ||
            block_base > std::numeric_limits<int>::max() - fixed_count) {
            throw AsmJitCompileFailure{Error::kInvalidArgument};
        }

        const int required_array_size = block_base + fixed_count;
        LuaX86Emitter(cc).branch_if_below(size_array, required_array_size, fallback);

        const Gp array = cc.new_gp_ptr();
        cc.mov(array, qword_ptr(table, static_cast<int32_t>(offsetof(lua50::Table, array))));
        LuaX86Emitter(cc).branch_if_zero(array, fallback);

        // count is compile-time constant for OP_SETLIST. Reuse scratch
        // registers instead of allocating temporaries for every element.
        const Gp copy_scratch = cc.new_gp64();
        for (int index = 1; index <= fixed_count; ++index) {
            const Gp source = emit_register_address_from_base(cc, base, table_reg + index);

            const size_t destination_offset =
                static_cast<size_t>(block_base + index - 1) * sizeof(lua50::TObject);

            if (destination_offset > static_cast<size_t>(std::numeric_limits<int32_t>::max())) {
                throw AsmJitCompileFailure{Error::kInvalidArgument};
            }

            const Gp destination = cc.new_gp_ptr();
            cc.lea(destination, ptr(array, static_cast<int32_t>(destination_offset)));

            emit_copy_tvalue(cc, source, destination, copy_scratch);
        }

        return;
    }

    // OP_SETLISTO count is L->top - (R(A) + 1). The VM resets top to
    // L->ci->top before copying; do it only after the fast path is known safe.
    const Gp first_value = emit_register_address_from_base(cc, base, table_reg + 1);

    const Gp top = cc.new_gp_ptr();
    emit.mov(top, lua.top).branch_if_below(top, first_value, fallback);

    const Gp current_ci = cc.new_gp_ptr();
    emit.mov(current_ci, lua.ci).branch_if_zero(current_ci, fallback);

    const Gp count_bytes = cc.new_gp64();
    cc.mov(count_bytes, top);
    LuaX86Emitter(cc).sub(count_bytes, first_value);

    // Stack slots are TObject-aligned. Keep the guard so corrupted or
    // synthetic stack state falls back instead of truncating the count.
    LuaX86Emitter(cc).branch_if_bits_set(
        count_bytes, static_cast<uint32_t>(sizeof(lua50::TObject) - 1), fallback);
    cc.shr(count_bytes, Imm(4));

    Label copied = cc.new_label();
    LuaX86Emitter(cc).branch_if_zero(count_bytes, copied);

    // The highest destination index must fit in the existing array.
    LuaX86Emitter(cc).branch_if_below(size_array, block_base, fallback);

    const Gp capacity = cc.new_gp64();
    cc.mov(capacity.r32(), size_array);
    LuaX86Emitter(cc).sub(capacity, block_base);
    LuaX86Emitter(cc).branch_if_above(count_bytes, capacity, fallback);

    const Gp array = cc.new_gp_ptr();
    cc.mov(array, qword_ptr(table, static_cast<int32_t>(offsetof(lua50::Table, array))));
    LuaX86Emitter(cc).branch_if_zero(array, fallback);

    Gp source = cc.new_gp_ptr();
    cc.mov(source, first_value);

    Gp destination = cc.new_gp_ptr();
    cc.lea(destination, ptr(array, static_cast<int32_t>(static_cast<size_t>(block_base) *
                                                        sizeof(lua50::TObject))));

    Gp count = cc.new_gp32();
    cc.mov(count, count_bytes.r32());
    const Gp copy_scratch = cc.new_gp64();

    LuaX86Emitter(cc).while_loop(
        [&](LuaX86Emitter& loop_emitter, const Label& done) {
            loop_emitter.branch_if_zero(count, done);
        },
        [&](LuaX86Emitter& loop_emitter) {
            emit_copy_tvalue(cc, source, destination, copy_scratch);
            loop_emitter.add(source, static_cast<int32_t>(sizeof(lua50::TObject)))
                .add(destination, static_cast<int32_t>(sizeof(lua50::TObject)))
                .dec(count);
        });

    LuaX86Emitter(cc).bind(copied);

    // Match the OP_SETLISTO stack-top reset.
    const Gp             frame_top = cc.new_gp_ptr();
    const LuaCallInfoMem current_call_info(current_ci);

    emit.mov(frame_top, current_call_info.top).mov(lua.top, frame_top);
}

// -----------------------------------------------------------------------------
// Lua 5.0 string comparison
// -----------------------------------------------------------------------------

int jit_lua50_string_order(const lua50::GCObject* lhs_gc, const lua50::GCObject* rhs_gc) noexcept
{
    const lua50::TString* lhs = &lhs_gc->ts;
    const lua50::TString* rhs = &rhs_gc->ts;

    const char* left  = reinterpret_cast<const char*>(lhs + 1);
    const char* right = reinterpret_cast<const char*>(rhs + 1);

    size_t left_remaining  = lhs->tsv.len;
    size_t right_remaining = rhs->tsv.len;

    for (;;) {
        const int result = ::strcoll(left, right);
        if (result != 0)
            return result;

        const size_t segment_length = ::strlen(left);
        if (segment_length == right_remaining)
            return segment_length == left_remaining ? 0 : 1;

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

    const uint64_t target =
        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&jit_lua50_string_order));

    InvokeNode* invoke = nullptr;
    cc.invoke(Out(invoke), target,
              FuncSignature::build<int, const lua50::GCObject*, const lua50::GCObject*>());

    invoke->set_arg(0, lhs);
    invoke->set_arg(1, rhs);

    x86::Gp order = cc.new_gp32();
    invoke->set_ret(0, order);

    // Default to false and only materialize true on a successful comparison.
    LuaX86Emitter(cc).xor_(comparison, comparison);
    LuaX86Emitter(cc).if_then(
        [&](LuaX86Emitter&, const Label& done) {
            if (op == lua50::OP_LT)
                LuaX86Emitter(cc).branch_if_greater_or_equal(order, 0, done);
            else
                LuaX86Emitter(cc).branch_if_greater(order, 0, done);
        },
        [&](LuaX86Emitter& branch) { branch.mov(comparison, 1); });

    LuaX86Emitter(cc).jump(have_comparison);
}

void emit_numeric_comparison(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& lhs,
                             const asmjit::x86::Vec& rhs, RuntimeCompareOp op,
                             const asmjit::x86::Gp& comparison,
                             const asmjit::Label&   have_comparison)
{
    using namespace asmjit;

    // NaN/unordered comparisons are false, as in Lua's numeric comparison.
    LuaX86Emitter(cc).xor_(comparison, comparison);
    LuaX86Emitter(cc).if_then(
        [&](LuaX86Emitter&, const Label& done) {
            LuaX86Emitter(cc).compare_double(lhs, rhs).branch_if_unordered(done);

            switch (op) {
            case RuntimeCompareOp::Equal:
                LuaX86Emitter(cc).branch_if_not_equal(done);
                break;
            case RuntimeCompareOp::Less:
                LuaX86Emitter(cc).branch_if_above_or_equal(done);
                break;
            case RuntimeCompareOp::LessEqual:
                LuaX86Emitter(cc).branch_if_above(done);
                break;
            default:
                LuaX86Emitter(cc).jump(done);
                break;
            }
        },
        [&](LuaX86Emitter& branch) { branch.mov(comparison, 1); });

    LuaX86Emitter(cc).jump(have_comparison);
}

// -----------------------------------------------------------------------------
// Current upvalue resolution
// -----------------------------------------------------------------------------

asmjit::x86::Gp emit_current_lua_upvalue(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                         uint32_t upvalue_index, const asmjit::Label& fallback,
                                         asmjit::x86::Gp& out_base)
{
    using namespace asmjit;
    using namespace asmjit::x86;

    // The caller has already guarded L != nullptr. While luaV_execute is
    // executing this frame, L->base is the active Lua frame base and the
    // function TValue is exactly one TValue before it. This is an interpreter
    // invariant (L->base == L->ci->base), so another null branch here only
    // adds work to every GETUPVAL/SETUPVAL. The opcode can only execute in a
    // Lua closure; retain only the upvalue-count guard for malformed bytecode.
    out_base = emit_load_register_base(cc, L);

    constexpr int closure_value_offset = static_cast<int>(offsetof(lua50::TObject, value)) -
                                         static_cast<int>(sizeof(lua50::TObject));

    Gp closure = cc.new_gp_ptr();
    cc.mov(closure, qword_ptr(out_base, closure_value_offset));

    Gp upvalue_count = cc.new_gp32();
    cc.movzx(upvalue_count,
             byte_ptr(closure, static_cast<int32_t>(offsetof(lua50::LClosure, nupvalues))));
    LuaX86Emitter(cc).branch_if_below(upvalue_count, static_cast<int32_t>(upvalue_index + 1),
                                      fallback);

    const size_t upvalue_offset = offsetof(lua50::LClosure, upvals) +
                                  static_cast<size_t>(upvalue_index) * sizeof(lua50::UpVal*);

    if (upvalue_offset > static_cast<size_t>(std::numeric_limits<int32_t>::max()))
        throw AsmJitCompileFailure{Error::kInvalidArgument};

    Gp upvalue = cc.new_gp_ptr();
    cc.mov(upvalue, qword_ptr(closure, static_cast<int32_t>(upvalue_offset)));
    return upvalue;
}

// -----------------------------------------------------------------------------
// Operand and PC helpers
// -----------------------------------------------------------------------------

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
    if (operand.kind != RuntimeOperandKind::Constant || operand.index >= chunk.constants.size()) {
        return false;
    }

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
    case lua50::OP_GETGLOBAL:
    case lua50::OP_SETGLOBAL:
    case lua50::OP_SELF:
    case lua50::OP_SETLIST:
    case lua50::OP_SETLISTO:
        return false;

    default:
        return true;
    }
}

} // namespace

Lua50CompileMetrics last_lua50_compile_metrics() noexcept
{
    return g_lua50_compile_metrics;
}

// -----------------------------------------------------------------------------
// Construction and compilation
// -----------------------------------------------------------------------------

Lua50X64Translator::Lua50X64Translator(asmjit::JitRuntime& runtime)
    : AsmJitX64TranslatorBase(runtime)
{
}

CompiledLuaFn Lua50X64Translator::compile_jit(const BytecodeChunk& chunk, std::string* out_error)
{
    using namespace asmjit;
    using Clock = std::chrono::steady_clock;

    g_lua50_compile_metrics = {};
    CompileTotalTimer total_timer;
    g_lua50_compile_metrics.bytecode_instruction_count = chunk.code.size();

    if (chunk.version != LuaVersion::Lua50) {
        if (out_error)
            *out_error = "Lua50X64Translator received non-Lua50 bytecode";
        return nullptr;
    }

    AsmJitThrowingErrorHandler error_handler;

    try {
        CodeHolder code;
        if (Error init_error = code.init(m_runtime.environment()); init_error != Error::kOk) {
            if (out_error)
                *out_error = stringify_error(init_error);
            return nullptr;
        }

        // The handler must be installed before the Compiler attaches itself.
        code.set_error_handler(&error_handler);

        x86::Compiler           cc(&code);
        const Clock::time_point emission_start = Clock::now();
        FuncNode*               func           = nullptr;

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

        Label yielded = cc.new_label();

        for (size_t pc = 0; pc < chunk.code.size(); ++pc) {
            LuaX86Emitter(cc).bind(labels[pc]);


            // Only enter the checkpoint when a debugger is attached or Lua has
            // line/count hooks installed. The common no-debugger path stays native.
#pragma region DEBUG_CHECK

            Label skip_debug_check   = cc.new_label();
            Label invoke_debug_check = cc.new_label();

            x86::Gp debug_enabled = cc.new_gp32();

            // The shim may be null in translator fallback/test invocations.
            LuaX86Emitter(cc).branch_if_zero(shim, skip_debug_check);

            cc.movzx(debug_enabled, x86::byte_ptr(shim, static_cast<int32_t>(
                                                            offsetof(RuntimeShim, debug_enabled))));

            LuaX86Emitter(cc).branch_if_not_zero(debug_enabled, invoke_debug_check);

            // Preserve Lua's own line/count hooks even when the debugger is disabled.
            LuaX86Emitter(cc).branch_if_zero(L, skip_debug_check);

            x86::Gp lua_hookmask = cc.new_gp32();

            cc.movzx(lua_hookmask,
                     x86::byte_ptr(L, static_cast<int32_t>(offsetof(lua50::lua_State, hookmask))));

            cc.and_(lua_hookmask, Imm(static_cast<int32_t>(LUA_MASKLINE | LUA_MASKCOUNT)));

            LuaX86Emitter(cc).branch_if_zero(lua_hookmask, skip_debug_check);

            LuaX86Emitter(cc).bind(invoke_debug_check);

            InvokeNode* debug_invoke = nullptr;

            POLYLUA_EMIT(emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, debug_check),
                                           FuncSignature::build<int, void*, void*, int>(),
                                           debug_invoke, Imm(static_cast<int>(pc))));

            x86::Gp debug_status = cc.new_gp32();
            debug_invoke->set_ret(0, debug_status);

            LuaX86Emitter(cc).branch_if_not_zero(debug_status, yielded);

            LuaX86Emitter(cc).bind(skip_debug_check);

#pragma endregion

            const lua50::Instruction inst = chunk.code[pc];
            const lua50::OpCode      op   = lua50::get_opcode(inst);

            // Opcodes with guarded native paths save PC only on their fallback.
            if (needs_pc_update(op)) {
                InvokeNode* invoke = nullptr;
                POLYLUA_EMIT(emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, save_pc),
                                               FuncSignature::build<void, void*, void*, int>(),
                                               invoke, Imm(static_cast<int>(pc + 1))));
            }

            const int a  = lua50::get_arg_a(inst);
            const int b  = lua50::get_arg_b(inst);
            const int c  = lua50::get_arg_c(inst);
            const int bx = lua50::get_arg_bx(inst);

            switch (op) {
            case lua50::OP_MOVE: {
                if (a < 0 || a >= chunk.max_stack || b < 0 || b >= chunk.max_stack)
                    throw AsmJitCompileFailure{Error::kInvalidArgument};

                POLYLUA_EMIT(emit_move(cc, L, shim, ci, a, b));
                break;
            }

            case lua50::OP_LOADK: {
                if (a < 0 || a >= chunk.max_stack || bx < 0 ||
                    static_cast<size_t>(bx) >= chunk.constants.size()) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                LuaX86Emitter(cc).if_else(
                    // Emit the cold null-state fallback first and branch over it
                    // to the hot native path. This preserves the original layout:
                    // the common L != nullptr path has a taken conditional jump,
                    // but no unconditional jump after the native code.
                    [&](LuaX86Emitter& emitter, const Label& native_path) {
                        emitter.branch_if_not_zero(L, native_path);
                    },
                    [&](LuaX86Emitter&) {
                        InvokeNode* invoke = nullptr;
                        POLYLUA_EMIT(
                            emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, load_constant),
                                              FuncSignature::build<void, void*, void*, int, int>(),
                                              invoke, Imm(a), Imm(bx)));
                    },
                    [&](LuaX86Emitter&) {
                        const x86::Gp base = emit_load_register_base(cc, L);
                        constexpr int closure_value_offset =
                            static_cast<int>(offsetof(lua50::TObject, value)) -
                            static_cast<int>(sizeof(lua50::TObject));
                        const x86::Gp closure = cc.new_gp_ptr();
                        cc.mov(closure, x86::qword_ptr(base, closure_value_offset));

                        constexpr int closure_proto_offset =
                            static_cast<int>(offsetof(lua50::Closure, l)) +
                            static_cast<int>(offsetof(lua50::LClosure, p));
                        const x86::Gp proto = cc.new_gp_ptr();
                        cc.mov(proto, x86::ptr(closure, closure_proto_offset));

                        const x86::Gp constants = cc.new_gp_ptr();
                        cc.mov(constants,
                               x86::ptr(proto, static_cast<int32_t>(offsetof(lua50::Proto, k))));

                        const x86::Gp source = cc.new_gp_ptr();
                        cc.lea(source,
                               x86::ptr(constants, bx * static_cast<int>(sizeof(lua50::TObject))));

                        const x86::Gp destination = emit_register_address_from_base(cc, base, a);
                        emit_copy_tvalue(cc, source, destination);
                    });
                break;
            }

            case lua50::OP_LOADBOOL: {
                if (a < 0 || a >= chunk.max_stack)
                    throw AsmJitCompileFailure{Error::kInvalidArgument};

                POLYLUA_EMIT(emit_load_bool(cc, L, shim, ci, a, b));

                if (c != 0) {
                    const size_t target = pc + 2;
                    if (target >= labels.size())
                        throw AsmJitCompileFailure{Error::kInvalidArgument};
                    LuaX86Emitter(cc).jump(labels[target]);
                }
                break;
            }

            case lua50::OP_LOADNIL: {
                if (a < 0 || b < a || b >= chunk.max_stack)
                    throw AsmJitCompileFailure{Error::kInvalidArgument};

                POLYLUA_EMIT(emit_load_nil(cc, L, shim, ci, a, b));
                break;
            }

            case lua50::OP_GETUPVAL: {
                POLYLUA_EMIT(emit_get_upvalue(cc, L, shim, ci, a, static_cast<uint32_t>(b),
                                              static_cast<int>(pc + 1)));
                break;
            }

            case lua50::OP_SETUPVAL: {
                POLYLUA_EMIT(emit_set_upvalue(cc, L, shim, ci, a, static_cast<uint32_t>(b),
                                              static_cast<int>(pc + 1)));
                break;
            }

            case lua50::OP_ADD:
            case lua50::OP_SUB:
            case lua50::OP_MUL:
            case lua50::OP_DIV:
            case lua50::OP_POW: {
                POLYLUA_EMIT(emit_binary_arithmetic(cc, L, shim, ci, chunk, op, a, b, c));
                break;
            }

            case lua50::OP_UNM: {
                if (a < 0 || a >= chunk.max_stack || b < 0 || b >= chunk.max_stack) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                Label fallback    = cc.new_label();
                Label native_path = cc.new_label();
                Label done        = cc.new_label();

                LuaX86Emitter(cc).branch_if_not_zero(L, native_path);

                // Cold path: preserves number-string conversion behavior.
                LuaX86Emitter(cc).bind(fallback);
                x86::Vec slow_source = cc.new_xmm_sd();
                x86::Vec slow_result = cc.new_xmm_sd();
                POLYLUA_EMIT(emit_load_register(cc, L, shim, ci, b, slow_source));
                POLYLUA_EMIT(emit_unm(cc, slow_result, slow_source));
                POLYLUA_EMIT(emit_store_register(cc, L, shim, ci, a, slow_result));
                LuaX86Emitter(cc).jump(done);

                // Hot path: one base load, one numeric guard, direct store.
                LuaX86Emitter(cc).bind(native_path);
                const x86::Gp base           = emit_load_register_base(cc, L);
                const x86::Gp source_address = emit_register_address_from_base(cc, base, b);
                emit_require_tvalue_type(cc, emit_load_tvalue_type(cc, source_address), LUA_TNUMBER,
                                         fallback);

                x86::Vec source = cc.new_xmm_sd();
                x86::Vec result = cc.new_xmm_sd();
                emit_load_tvalue_number(cc, source_address, source);
                POLYLUA_EMIT(emit_unm(cc, result, source));

                const x86::Gp destination = emit_register_address_from_base(cc, base, a);
                cc.mov(
                    x86::dword_ptr(destination, static_cast<int32_t>(offsetof(lua50::TObject, tt))),
                    Imm(LUA_TNUMBER));
                cc.movsd(x86::qword_ptr(destination,
                                        static_cast<int32_t>(offsetof(lua50::TObject, value))),
                         result);

                LuaX86Emitter(cc).bind(done);
                break;
            }

            case lua50::OP_NOT: {
                if (a < 0 || a >= chunk.max_stack || b < 0 || b >= chunk.max_stack) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                Label fallback    = cc.new_label();
                Label native_path = cc.new_label();
                Label false_value = cc.new_label();
                Label have_truth  = cc.new_label();
                Label done        = cc.new_label();

                x86::Gp truth = cc.new_gp32();
                LuaX86Emitter(cc).branch_if_not_zero(L, native_path);

                // Synthetic/null-state path is emitted first.
                LuaX86Emitter(cc).bind(fallback);
                InvokeNode* invoke = nullptr;
                POLYLUA_EMIT(emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, is_truthy),
                                               FuncSignature::build<int, void*, void*, int>(),
                                               invoke, Imm(b)));
                invoke->set_ret(0, truth);
                LuaX86Emitter(cc).xor_(truth, 1);

                invoke = nullptr;
                POLYLUA_EMIT(emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, set_boolean),
                                               FuncSignature::build<void, void*, void*, int, int>(),
                                               invoke, Imm(a), truth));
                LuaX86Emitter(cc).jump(done);

                // Normal Lua execution stays entirely native.
                LuaX86Emitter(cc).bind(native_path);
                const x86::Gp base   = emit_load_register_base(cc, L);
                const x86::Gp source = emit_register_address_from_base(cc, base, b);
                emit_lua_truthiness(cc, source, truth, false_value, have_truth);

                LuaX86Emitter(cc).bind(false_value);
                LuaX86Emitter(cc).xor_(truth, truth);
                LuaX86Emitter(cc).bind(have_truth);

                const x86::Gp destination = emit_register_address_from_base(cc, base, a);
                cc.mov(x86::dword_ptr(destination,
                                      static_cast<int32_t>(offsetof(lua50::TObject, value))),
                       truth);
                cc.mov(
                    x86::dword_ptr(destination, static_cast<int32_t>(offsetof(lua50::TObject, tt))),
                    Imm(LUA_TBOOLEAN));

                LuaX86Emitter(cc).bind(done);
                break;
            }

            case lua50::OP_CLOSE: {
                if (a < 0 || a > chunk.max_stack)
                    throw AsmJitCompileFailure{Error::kInvalidArgument};

                LuaX86Emitter(cc).if_else(
                    [&](LuaX86Emitter& emitter, const Label& native_path) {
                        emitter.branch_if_not_zero(L, native_path);
                    },
                    [&](LuaX86Emitter&) {
                        InvokeNode* invoke = nullptr;
                        POLYLUA_EMIT(emit_runtime_call(
                            cc, L, shim, ci, offsetof(RuntimeShim, close_upvalues),
                            FuncSignature::build<void, void*, void*, int>(), invoke, Imm(a)));
                    },
                    [&](LuaX86Emitter&) {
                        const x86::Gp  level = emit_register_address(cc, L, a);
                        const uint64_t target =
                            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&lua50::luaF_close));
                        InvokeNode* invoke = nullptr;
                        cc.invoke(Out(invoke), target, FuncSignature::build<void, void*, void*>());
                        invoke->set_arg(0, L);
                        invoke->set_arg(1, level);
                    });
                break;
            }

            case lua50::OP_CALL: {
                POLYLUA_EMIT(
                    emit_call_instruction(cc, L, shim, ci, a, b, c, static_cast<int>(pc + 1)));
                break;
            }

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

            case lua50::OP_RETURN: {
                InvokeNode* invoke   = nullptr;
                x86::Gp     result   = cc.new_gp_ptr();
                const int   nresults = (b == 0) ? -1 : b - 1;

                POLYLUA_EMIT(emit_runtime_call(
                    cc, L, shim, ci, offsetof(RuntimeShim, ret),
                    FuncSignature::build<void*, void*, void*, int, int, int>(), invoke, Imm(a),
                    Imm(nresults), Imm(static_cast<int>(pc + 1))));

                invoke->set_ret(0, result);
                cc.mov(x86::rax, result);
                cc.ret();
                break;
            }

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

                LuaX86Emitter(cc).branch_if_zero(L, fallback);
                const x86::Gp base          = emit_load_register_base(cc, L);
                const x86::Gp index_address = emit_register_address_from_base(cc, base, a);
                const x86::Gp limit_address = emit_register_address_from_base(cc, base, a + 1);
                const x86::Gp step_address  = emit_register_address_from_base(cc, base, a + 2);

                emit_require_tvalue_type(cc, emit_load_tvalue_type(cc, index_address), LUA_TNUMBER,
                                         fallback);
                emit_require_tvalue_type(cc, emit_load_tvalue_type(cc, limit_address), LUA_TNUMBER,
                                         fallback);
                emit_require_tvalue_type(cc, emit_load_tvalue_type(cc, step_address), LUA_TNUMBER,
                                         fallback);

                x86::Vec index = cc.new_xmm_sd();
                x86::Vec limit = cc.new_xmm_sd();
                x86::Vec step  = cc.new_xmm_sd();
                x86::Vec zero  = cc.new_xmm_sd();

                emit_load_tvalue_number(cc, index_address, index);
                emit_load_tvalue_number(cc, limit_address, limit);
                emit_load_tvalue_number(cc, step_address, step);

                LuaX86Emitter(cc).addsd(index, step);
                cc.xorpd(zero, zero);
                LuaX86Emitter(cc).compare_double(step, zero).branch_if_above(positive_step);

                LuaX86Emitter(cc)
                    .compare_double(index, limit)
                    .branch_if_above_or_equal(continue_loop);
                LuaX86Emitter(cc).jump(done);

                LuaX86Emitter(cc).bind(positive_step);
                LuaX86Emitter(cc)
                    .compare_double(index, limit)
                    .branch_if_unordered(done)
                    .branch_if_below_or_equal(continue_loop);
                LuaX86Emitter(cc).jump(done);

                LuaX86Emitter(cc).bind(continue_loop);
                cc.movsd(x86::qword_ptr(index_address,
                                        static_cast<int32_t>(offsetof(lua50::TObject, value))),
                         index);
                LuaX86Emitter(cc).jump(labels[static_cast<size_t>(target)]);

                LuaX86Emitter(cc).bind(fallback);
                InvokeNode* invoke = nullptr;
                POLYLUA_EMIT(emit_pc_runtime_call(
                    cc, L, shim, ci, static_cast<int>(pc + 1), offsetof(RuntimeShim, for_loop),
                    FuncSignature::build<int, void*, void*, int>(), invoke, Imm(a)));

                x86::Gp condition = cc.new_gp32();
                invoke->set_ret(0, condition);
                LuaX86Emitter(cc).branch_if_not_zero(condition,
                                                     labels[static_cast<size_t>(target)]);
                LuaX86Emitter(cc).bind(done);
                break;
            }

            case lua50::OP_TFORPREP: {
                const int sbx    = bx - MAXARG_sBx;
                const int target = static_cast<int>(pc) + 1 + sbx;
                if (a < 0 || a + 1 >= chunk.max_stack || target < 0 ||
                    target > static_cast<int>(chunk.code.size())) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                Label fallback  = cc.new_label();
                Label not_table = cc.new_label();

                LuaX86Emitter(cc).branch_if_zero(L, fallback);

                const x86::Gp base            = emit_load_register_base(cc, L);
                const x86::Gp iterator_object = emit_register_address_from_base(cc, base, a);

                const x86::Gp iterator_type = emit_load_tvalue_type(cc, iterator_object);
                LuaX86Emitter(cc).branch_if_not_equal(iterator_type, LUA_TTABLE, not_table);

                // Lua 5.0 copies the table to R(A+1) before loading global
                // "next" into R(A).
                const LuaStateMem lua(L);
                LuaX86Emitter     emit(cc);

                const x86::Gp global_object = cc.new_gp_ptr();
                emit.lea(global_object, lua._gt);

                emit_require_tvalue_type(cc, emit_load_tvalue_type(cc, global_object), LUA_TTABLE,
                                         fallback);

                const x86::Gp global_table = emit_load_tvalue_pointer(cc, global_object);

                const x86::Gp receiver = emit_register_address_from_base(cc, base, a + 1);
                emit_copy_tvalue(cc, iterator_object, receiver);

                static constexpr char next_name[] = "next";
                const uint64_t        intern_address =
                    static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&lua50::luaS_newlstr));

                InvokeNode* intern_call = emit_direct_call(
                    cc, intern_address,
                    FuncSignature::build<lua50::TString*, lua50::lua_State*, const char*, size_t>(),
                    L, Imm(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(next_name))),
                    Imm(static_cast<uint64_t>(sizeof(next_name) - 1)));

                x86::Gp next_string = cc.new_gp_ptr();
                intern_call->set_ret(0, next_string);

                const x86::Gp next_slot = emit_luaH_getstr(cc, global_table, next_string);
                emit_copy_tvalue(cc, next_slot, iterator_object);
                LuaX86Emitter(cc).jump(labels[static_cast<size_t>(target)]);

                // Non-table iterator: Lua performs no copies and only jumps.
                LuaX86Emitter(cc).bind(not_table);
                LuaX86Emitter(cc).jump(labels[static_cast<size_t>(target)]);

                // Synthetic state or an invalid global table uses the existing
                // compatibility implementation.
                LuaX86Emitter(cc).bind(fallback);
                InvokeNode* invoke = nullptr;
                POLYLUA_EMIT(emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, tfor_prep),
                                               FuncSignature::build<int, void*, void*, int>(),
                                               invoke, Imm(a)));
                LuaX86Emitter(cc).jump(labels[static_cast<size_t>(target)]);
                break;
            }

            case lua50::OP_TFORLOOP: {
                if (a < 0 || a + c + 2 >= chunk.max_stack || pc + 1 >= chunk.code.size() ||
                    lua50::get_opcode(chunk.code[pc + 1]) != lua50::OP_JMP) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                const int skip_target = static_cast<int>(pc) + 2;
                const int jump_sbx    = lua50::get_arg_bx(chunk.code[pc + 1]) - MAXARG_sBx;
                const int jump_target = skip_target + jump_sbx;

                if (jump_target < 0 || jump_target > static_cast<int>(chunk.code.size()))
                    throw AsmJitCompileFailure{Error::kInvalidArgument};

                InvokeNode* invoke = nullptr;
                POLYLUA_EMIT(emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, tfor_loop),
                                               FuncSignature::build<int, void*, void*, int, int>(),
                                               invoke, Imm(a), Imm(c)));

                x86::Gp condition = cc.new_gp32();
                invoke->set_ret(0, condition);
                LuaX86Emitter(cc).branch_if_not_zero(condition,
                                                     labels[static_cast<size_t>(jump_target)]);
                LuaX86Emitter(cc).jump(labels[static_cast<size_t>(skip_target)]);
                ++pc;
                break;
            }

            case lua50::OP_SETLIST:
            case lua50::OP_SETLISTO: {
                const bool open_results = op == lua50::OP_SETLISTO;
                const int  block_base   = bx & ~(LFIELDS_PER_FLUSH - 1);
                const int  fixed_count  = (bx & (LFIELDS_PER_FLUSH - 1)) + 1;

                if (a < 0 || a >= chunk.max_stack || block_base < 0 ||
                    (!open_results && a + fixed_count >= chunk.max_stack) ||
                    (open_results && a + 1 >= chunk.max_stack)) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                Label fallback    = cc.new_label();
                Label native_path = cc.new_label();
                Label done        = cc.new_label();
                LuaX86Emitter(cc).branch_if_not_zero(L, native_path);

                LuaX86Emitter(cc).bind(fallback);
                InvokeNode* invoke = nullptr;
                POLYLUA_EMIT(emit_pc_runtime_call(
                    cc, L, shim, ci, static_cast<int>(pc + 1), offsetof(RuntimeShim, set_list),
                    FuncSignature::build<void, void*, void*, int, int, int>(), invoke, Imm(a),
                    Imm(bx), Imm(open_results ? 1 : 0)));
                LuaX86Emitter(cc).jump(done);

                LuaX86Emitter(cc).bind(native_path);
                emit_set_list_array_fast_path(cc, L, a, block_base, fixed_count, open_results,
                                              fallback);

                LuaX86Emitter(cc).bind(done);
                break;
            }

            case lua50::OP_GETGLOBAL: {
                if (a < 0 || a >= chunk.max_stack || bx < 0 ||
                    static_cast<size_t>(bx) >= chunk.constants.size() ||
                    !std::holds_alternative<std::string>(
                        chunk.constants[static_cast<size_t>(bx)])) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                Label fallback    = cc.new_label();
                Label native_path = cc.new_label();
                Label done        = cc.new_label();
                LuaX86Emitter(cc).branch_if_not_zero(L, native_path);

                LuaX86Emitter(cc).bind(fallback);
                InvokeNode* invoke = nullptr;
                POLYLUA_EMIT(emit_pc_runtime_call(
                    cc, L, shim, ci, static_cast<int>(pc + 1), offsetof(RuntimeShim, get_global),
                    FuncSignature::build<void, void*, void*, int, int>(), invoke, Imm(a), Imm(bx)));
                LuaX86Emitter(cc).jump(done);

                LuaX86Emitter(cc).bind(native_path);
                const x86::Gp base               = emit_load_register_base(cc, L);
                const x86::Gp closure            = emit_current_lua_closure_from_base(cc, base);
                const x86::Gp environment_object = cc.new_gp_ptr();
                cc.lea(environment_object,
                       x86::ptr(closure, static_cast<int32_t>(offsetof(lua50::LClosure, g))));
                emit_require_tvalue_type(cc, emit_load_tvalue_type(cc, environment_object),
                                         LUA_TTABLE, fallback);
                const x86::Gp environment = emit_load_tvalue_pointer(cc, environment_object);
                LuaX86Emitter(cc).branch_if_zero(environment, fallback);

                const x86::Gp key_object =
                    emit_proto_constant_address(cc, closure, static_cast<uint32_t>(bx));
                emit_require_tvalue_type(cc, emit_load_tvalue_type(cc, key_object), LUA_TSTRING,
                                         fallback);
                const x86::Gp key  = emit_load_tvalue_pointer(cc, key_object);
                const x86::Gp slot = emit_luaH_getstr(cc, environment, key);
                LuaX86Emitter(cc).branch_if_equal(emit_load_tvalue_type(cc, slot), LUA_TNIL,
                                                  fallback);
                const x86::Gp destination = emit_register_address_from_base(cc, base, a);
                emit_copy_tvalue(cc, slot, destination);

                LuaX86Emitter(cc).bind(done);
                break;
            }

            case lua50::OP_SETGLOBAL: {
                if (a < 0 || a >= chunk.max_stack || bx < 0 ||
                    static_cast<size_t>(bx) >= chunk.constants.size() ||
                    !std::holds_alternative<std::string>(
                        chunk.constants[static_cast<size_t>(bx)])) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                Label fallback    = cc.new_label();
                Label native_path = cc.new_label();
                Label done        = cc.new_label();
                LuaX86Emitter(cc).branch_if_not_zero(L, native_path);

                LuaX86Emitter(cc).bind(fallback);
                InvokeNode* invoke = nullptr;
                POLYLUA_EMIT(emit_pc_runtime_call(
                    cc, L, shim, ci, static_cast<int>(pc + 1), offsetof(RuntimeShim, set_global),
                    FuncSignature::build<void, void*, void*, int, int>(), invoke, Imm(a), Imm(bx)));
                LuaX86Emitter(cc).jump(done);

                LuaX86Emitter(cc).bind(native_path);
                const x86::Gp base               = emit_load_register_base(cc, L);
                const x86::Gp closure            = emit_current_lua_closure_from_base(cc, base);
                const x86::Gp environment_object = cc.new_gp_ptr();
                cc.lea(environment_object,
                       x86::ptr(closure, static_cast<int32_t>(offsetof(lua50::LClosure, g))));
                emit_require_tvalue_type(cc, emit_load_tvalue_type(cc, environment_object),
                                         LUA_TTABLE, fallback);
                const x86::Gp environment = emit_load_tvalue_pointer(cc, environment_object);
                LuaX86Emitter(cc).branch_if_zero(environment, fallback);

                const x86::Gp key_object =
                    emit_proto_constant_address(cc, closure, static_cast<uint32_t>(bx));
                emit_require_tvalue_type(cc, emit_load_tvalue_type(cc, key_object), LUA_TSTRING,
                                         fallback);
                const x86::Gp key  = emit_load_tvalue_pointer(cc, key_object);
                const x86::Gp slot = emit_luaH_getstr(cc, environment, key);
                LuaX86Emitter(cc).branch_if_equal(emit_load_tvalue_type(cc, slot), LUA_TNIL,
                                                  fallback);

                const x86::Gp source = emit_register_address_from_base(cc, base, a);
                // luaH_set clears the tag-method cache before writing an
                // existing hash entry; keep the same observable cache state.
                cc.mov(
                    x86::byte_ptr(environment, static_cast<int32_t>(offsetof(lua50::Table, flags))),
                    Imm(0));
                emit_copy_tvalue(cc, source, slot);

                LuaX86Emitter(cc).bind(done);
                break;
            }

            case lua50::OP_GETTABLE: {
                if (a < 0 || a >= chunk.max_stack || b < 0 || b >= chunk.max_stack) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                const RuntimeOperand key = decode_rk(c);
                if (!is_valid_operand(chunk, key))
                    throw AsmJitCompileFailure{Error::kInvalidArgument};

                POLYLUA_EMIT(emit_get_table(cc, L, shim, ci, a, b, key.kind, key.index,
                                            static_cast<int>(pc + 1)));
                break;
            }

            case lua50::OP_SETTABLE: {
                if (a < 0 || a >= chunk.max_stack)
                    throw AsmJitCompileFailure{Error::kInvalidArgument};

                const RuntimeOperand key   = decode_rk(b);
                const RuntimeOperand value = decode_rk(c);
                if (!is_valid_operand(chunk, key) || !is_valid_operand(chunk, value))
                    throw AsmJitCompileFailure{Error::kInvalidArgument};

                POLYLUA_EMIT(emit_set_table(cc, L, shim, ci, a, key.kind, key.index, value.kind,
                                            value.index, static_cast<int>(pc + 1)));
                break;
            }

            case lua50::OP_NEWTABLE: {
                if (a < 0 || a >= chunk.max_stack || b > 0xFF || b < 0)
                    throw AsmJitCompileFailure{Error::kInvalidArgument};

                // Lua 5.0 fb2int(B) = (B & 7) << (B >> 3).
                const unsigned int shift    = static_cast<unsigned int>(b >> 3);
                const unsigned int mantissa = static_cast<unsigned int>(b & 7);
                if (shift >= static_cast<unsigned int>(std::numeric_limits<int>::digits) ||
                    mantissa >
                        (static_cast<unsigned int>(std::numeric_limits<int>::max()) >> shift)) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }
                const int array_size_hint = static_cast<int>(mantissa << shift);

                LuaX86Emitter(cc).if_else(
                    [&](LuaX86Emitter& emitter, const Label& native_path) {
                        emitter.branch_if_not_zero(L, native_path);
                    },
                    [&](LuaX86Emitter&) {
                        InvokeNode* invoke = nullptr;
                        POLYLUA_EMIT(emit_runtime_call(
                            cc, L, shim, ci, offsetof(RuntimeShim, new_table),
                            FuncSignature::build<void, void*, void*, int, int, int>(), invoke,
                            Imm(a), Imm(array_size_hint), Imm(c)));
                    },
                    [&](LuaX86Emitter&) {
                        const x86::Gp base        = emit_load_register_base(cc, L);
                        const x86::Gp destination = emit_register_address_from_base(cc, base, a);

                        const uint64_t new_table_address =
                            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&lua50::luaH_new));
                        InvokeNode* new_table_call = emit_direct_call(
                            cc, new_table_address,
                            FuncSignature::build<lua50::Table*, lua50::lua_State*, int, int>(), L,
                            Imm(array_size_hint), Imm(c));

                        x86::Gp table = cc.new_gp_ptr();
                        new_table_call->set_ret(0, table);

                        // Root the allocated table before luaC_checkGC can collect.
                        cc.mov(x86::qword_ptr(destination, static_cast<int32_t>(
                                                               offsetof(lua50::TObject, value))),
                               table);
                        cc.mov(x86::dword_ptr(destination,
                                              static_cast<int32_t>(offsetof(lua50::TObject, tt))),
                               Imm(LUA_TTABLE));
                        emit_lua_gc_check(cc, L);
                    });
                break;
            }

            case lua50::OP_SELF: {
                if (a < 0 || a + 1 >= chunk.max_stack || b < 0 || b >= chunk.max_stack) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                const RuntimeOperand key = decode_rk(c);
                if (!is_valid_operand(chunk, key))
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                if (key.kind == RuntimeOperandKind::Constant &&
                    !std::holds_alternative<std::string>(chunk.constants[key.index])) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                Label fallback    = cc.new_label();
                Label native_path = cc.new_label();
                Label done        = cc.new_label();
                LuaX86Emitter(cc).branch_if_not_zero(L, native_path);

                LuaX86Emitter(cc).bind(fallback);
                InvokeNode* fallback_invoke = nullptr;
                POLYLUA_EMIT(emit_pc_runtime_call(
                    cc, L, shim, ci, static_cast<int>(pc + 1), offsetof(RuntimeShim, self),
                    FuncSignature::build<void, void*, void*, int, int, uint32_t, uint32_t>(),
                    fallback_invoke, Imm(a), Imm(b), Imm(static_cast<uint32_t>(key.kind)),
                    Imm(key.index)));
                LuaX86Emitter(cc).jump(done);

                LuaX86Emitter(cc).bind(native_path);
                const x86::Gp base         = emit_load_register_base(cc, L);
                const x86::Gp table_object = emit_register_address_from_base(cc, base, b);
                emit_require_tvalue_type(cc, emit_load_tvalue_type(cc, table_object), LUA_TTABLE,
                                         fallback);
                const x86::Gp table = emit_load_tvalue_pointer(cc, table_object);
                const x86::Gp key_object =
                    emit_rk_object_address(cc, base, key.kind, key.index, fallback);
                emit_require_tvalue_type(cc, emit_load_tvalue_type(cc, key_object), LUA_TSTRING,
                                         fallback);

                // Lua stores the receiver before the lookup. If that would
                // overwrite the key register, use the normal interpreter path.
                if (key.kind == RuntimeOperandKind::Register &&
                    key.index == static_cast<uint32_t>(a + 1)) {
                    LuaX86Emitter(cc).jump(fallback);
                } else {
                    const x86::Gp receiver = emit_register_address_from_base(cc, base, a + 1);
                    emit_copy_tvalue(cc, table_object, receiver);

                    const x86::Gp key_string = emit_load_tvalue_pointer(cc, key_object);
                    const x86::Gp slot       = emit_luaH_getstr(cc, table, key_string);
                    LuaX86Emitter(cc).branch_if_equal(emit_load_tvalue_type(cc, slot), LUA_TNIL,
                                                      fallback);

                    const x86::Gp destination = emit_register_address_from_base(cc, base, a);
                    emit_copy_tvalue(cc, slot, destination);
                }

                LuaX86Emitter(cc).bind(done);
                break;
            }

            case lua50::OP_CONCAT: {
                if (a < 0 || a >= chunk.max_stack || b < 0 || b > c || c >= chunk.max_stack) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                LuaX86Emitter(cc).if_else(
                    [&](LuaX86Emitter& emitter, const Label& native_path) {
                        emitter.branch_if_not_zero(L, native_path);
                    },
                    [&](LuaX86Emitter&) {
                        InvokeNode* invoke = nullptr;
                        POLYLUA_EMIT(emit_runtime_call(
                            cc, L, shim, ci, offsetof(RuntimeShim, concat),
                            FuncSignature::build<void, void*, void*, int, int, int>(), invoke,
                            Imm(a), Imm(b), Imm(c)));
                    },
                    [&](LuaX86Emitter&) {
                        const uint64_t concat_address =
                            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&lua50::luaV_concat));
                        emit_direct_call(cc, concat_address,
                                         FuncSignature::build<void, void*, int, int>(), L,
                                         Imm(c - b + 1), Imm(c));

                        // luaV_concat can call metamethods; reload L->base after it.
                        const x86::Gp new_base = emit_load_register_base(cc, L);
                        const x86::Gp result_source =
                            emit_register_address_from_base(cc, new_base, b);
                        const x86::Gp destination =
                            emit_register_address_from_base(cc, new_base, a);
                        emit_copy_tvalue(cc, result_source, destination);
                        emit_lua_gc_check(cc, L);
                    });
                break;
            }

            case lua50::OP_JMP: {
                const int sbx    = bx - MAXARG_sBx;
                const int target = static_cast<int>(pc) + 1 + sbx;
                if (target < 0 || target > static_cast<int>(chunk.code.size()))
                    throw AsmJitCompileFailure{Error::kInvalidArgument};

                LuaX86Emitter(cc).jump(labels[static_cast<size_t>(target)]);
                break;
            }

            case lua50::OP_EQ:
            case lua50::OP_LT:
            case lua50::OP_LE: {
                if (a > 1 || pc + 1 >= chunk.code.size() ||
                    lua50::get_opcode(chunk.code[pc + 1]) != lua50::OP_JMP) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                const RuntimeOperand lhs = decode_rk(b);
                const RuntimeOperand rhs = decode_rk(c);
                if (!is_valid_operand(chunk, lhs) || !is_valid_operand(chunk, rhs))
                    throw AsmJitCompileFailure{Error::kInvalidArgument};

                RuntimeCompareOp compare_op = RuntimeCompareOp::Equal;
                if (op == lua50::OP_LT)
                    compare_op = RuntimeCompareOp::Less;
                else if (op == lua50::OP_LE)
                    compare_op = RuntimeCompareOp::LessEqual;

                const int skip_target = static_cast<int>(pc) + 2;
                const int jump_sbx    = lua50::get_arg_bx(chunk.code[pc + 1]) - MAXARG_sBx;
                const int jump_target = skip_target + jump_sbx;

                if (jump_target < 0 || jump_target > static_cast<int>(chunk.code.size()))
                    throw AsmJitCompileFailure{Error::kInvalidArgument};

                Label   fallback        = cc.new_label();
                Label   have_comparison = cc.new_label();
                x86::Gp comparison      = cc.new_gp32();

                double     lhs_constant         = 0.0;
                double     rhs_constant         = 0.0;
                const bool lhs_numeric_constant = get_numeric_constant(chunk, lhs, lhs_constant);
                const bool rhs_numeric_constant = get_numeric_constant(chunk, rhs, rhs_constant);

                const bool has_non_numeric_constant =
                    (lhs.kind == RuntimeOperandKind::Constant && !lhs_numeric_constant) ||
                    (rhs.kind == RuntimeOperandKind::Constant && !rhs_numeric_constant);

                if (has_non_numeric_constant) {
                    LuaX86Emitter(cc).jump(fallback);
                } else {
                    const bool lhs_register = lhs.kind == RuntimeOperandKind::Register;
                    const bool rhs_register = rhs.kind == RuntimeOperandKind::Register;

                    x86::Gp lhs_address;
                    x86::Gp rhs_address;
                    x86::Gp lhs_type;
                    x86::Gp rhs_type;

                    if (lhs_register || rhs_register) {
                        LuaX86Emitter(cc).branch_if_zero(L, fallback);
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

                    if (op == lua50::OP_EQ && lhs_register && rhs_register) {
                        Label non_string_lhs = cc.new_label();
                        Label equality_false = cc.new_label();

                        LuaX86Emitter(cc).branch_if_not_equal(lhs_type, LUA_TSTRING,
                                                              non_string_lhs);
                        LuaX86Emitter(cc).branch_if_not_equal(rhs_type, LUA_TSTRING,
                                                              equality_false);

                        const x86::Gp lhs_string = emit_load_tvalue_pointer(cc, lhs_address);
                        const x86::Gp rhs_string = emit_load_tvalue_pointer(cc, rhs_address);

                        LuaX86Emitter(cc).branch_if_not_equal(lhs_string, rhs_string,
                                                              equality_false);

                        cc.mov(comparison, Imm(1));
                        LuaX86Emitter(cc).jump(have_comparison);

                        LuaX86Emitter(cc).bind(equality_false);
                        LuaX86Emitter(cc).xor_(comparison, comparison);
                        LuaX86Emitter(cc).jump(have_comparison);

                        LuaX86Emitter(cc).bind(non_string_lhs);
                        LuaX86Emitter(cc).branch_if_not_equal(lhs_type, rhs_type, equality_false);
                        emit_require_tvalue_type(cc, lhs_type, LUA_TNUMBER, fallback);
                    }

                    if ((op == lua50::OP_LT || op == lua50::OP_LE) && lhs_register &&
                        rhs_register) {
                        Label non_string_lhs = cc.new_label();
                        LuaX86Emitter(cc).branch_if_not_equal(lhs_type, LUA_TSTRING,
                                                              non_string_lhs);
                        emit_require_tvalue_type(cc, rhs_type, LUA_TSTRING, fallback);

                        const x86::Gp lhs_string = emit_load_tvalue_pointer(cc, lhs_address);
                        const x86::Gp rhs_string = emit_load_tvalue_pointer(cc, rhs_address);

                        emit_string_order_comparison(cc, lhs_string, rhs_string, op, comparison,
                                                     have_comparison);

                        LuaX86Emitter(cc).bind(non_string_lhs);
                        emit_require_tvalue_type(cc, lhs_type, LUA_TNUMBER, fallback);
                        emit_require_tvalue_type(cc, rhs_type, LUA_TNUMBER, fallback);
                    }

                    if (lhs_register && !rhs_register)
                        emit_require_tvalue_type(cc, lhs_type, LUA_TNUMBER, fallback);
                    if (!lhs_register && rhs_register)
                        emit_require_tvalue_type(cc, rhs_type, LUA_TNUMBER, fallback);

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

                LuaX86Emitter(cc).bind(fallback);
                InvokeNode* invoke = nullptr;
                POLYLUA_EMIT(emit_pc_runtime_call(
                    cc, L, shim, ci, static_cast<int>(pc + 1), offsetof(RuntimeShim, compare),
                    FuncSignature::build<int, void*, void*, uint32_t, uint32_t, uint32_t, uint32_t,
                                         uint32_t>(),
                    invoke, Imm(static_cast<uint32_t>(compare_op)),
                    Imm(static_cast<uint32_t>(lhs.kind)), Imm(lhs.index),
                    Imm(static_cast<uint32_t>(rhs.kind)), Imm(rhs.index)));
                invoke->set_ret(0, comparison);

                LuaX86Emitter(cc).bind(have_comparison);
                LuaX86Emitter(cc).branch_if_not_equal(comparison, a,
                                                      labels[static_cast<size_t>(skip_target)]);
                LuaX86Emitter(cc).jump(labels[static_cast<size_t>(jump_target)]);
                ++pc;
                break;
            }

            case lua50::OP_TEST: {
                if (a < 0 || a >= chunk.max_stack || b < 0 || b >= chunk.max_stack || c > 1 ||
                    pc + 1 >= chunk.code.size() ||
                    lua50::get_opcode(chunk.code[pc + 1]) != lua50::OP_JMP) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                const int skip_target = static_cast<int>(pc) + 2;
                const int jump_sbx    = lua50::get_arg_bx(chunk.code[pc + 1]) - MAXARG_sBx;
                const int jump_target = skip_target + jump_sbx;

                if (jump_target < 0 || jump_target > static_cast<int>(chunk.code.size()))
                    throw AsmJitCompileFailure{Error::kInvalidArgument};

                Label fallback    = cc.new_label();
                Label false_value = cc.new_label();
                Label have_truth  = cc.new_label();

                x86::Gp truth = cc.new_gp32();
                LuaX86Emitter(cc).branch_if_zero(L, fallback);

                const x86::Gp base   = emit_load_register_base(cc, L);
                const x86::Gp source = emit_register_address_from_base(cc, base, b);

                emit_lua_truthiness(cc, source, truth, false_value, have_truth);

                LuaX86Emitter(cc).bind(false_value);
                LuaX86Emitter(cc).xor_(truth, truth);
                LuaX86Emitter(cc).bind(have_truth);

                LuaX86Emitter(cc).branch_if_not_equal(truth, c,
                                                      labels[static_cast<size_t>(skip_target)]);

                const x86::Gp destination = emit_register_address_from_base(cc, base, a);
                emit_copy_tvalue(cc, source, destination);
                LuaX86Emitter(cc).jump(labels[static_cast<size_t>(jump_target)]);

                LuaX86Emitter(cc).bind(fallback);
                InvokeNode* invoke = nullptr;
                POLYLUA_EMIT(emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, is_truthy),
                                               FuncSignature::build<int, void*, void*, int>(),
                                               invoke, Imm(b)));
                invoke->set_ret(0, truth);

                LuaX86Emitter(cc).branch_if_not_equal(truth, c,
                                                      labels[static_cast<size_t>(skip_target)]);
                POLYLUA_EMIT(emit_move(cc, L, shim, ci, a, b));
                LuaX86Emitter(cc).jump(labels[static_cast<size_t>(jump_target)]);

                ++pc;
                break;
            }

            case lua50::OP_CLOSURE: {
                if (a < 0 || a >= chunk.max_stack || bx < 0 ||
                    static_cast<size_t>(bx) >= chunk.prototype_upvalue_counts.size()) {
                    throw AsmJitCompileFailure{Error::kInvalidArgument};
                }

                const size_t nups = chunk.prototype_upvalue_counts[static_cast<size_t>(bx)];
                if (pc + nups >= chunk.code.size())
                    throw AsmJitCompileFailure{Error::kInvalidArgument};

                for (size_t i = 1; i <= nups; ++i) {
                    const lua50::Instruction capture    = chunk.code[pc + i];
                    const lua50::OpCode      capture_op = lua50::get_opcode(capture);

                    if (capture_op != lua50::OP_MOVE && capture_op != lua50::OP_GETUPVAL) {
                        throw AsmJitCompileFailure{Error::kInvalidArgument};
                    }

                    if (capture_op == lua50::OP_MOVE &&
                        lua50::get_arg_b(capture) >= chunk.max_stack) {
                        throw AsmJitCompileFailure{Error::kInvalidArgument};
                    }
                }

                Label fallback = cc.new_label();
                Label done     = cc.new_label();
                LuaX86Emitter(cc).branch_if_zero(L, fallback);

                emit_create_closure_fast_path(cc, L, chunk, pc, a, bx, nups, fallback, done);

                LuaX86Emitter(cc).bind(fallback);
                InvokeNode* invoke = nullptr;
                POLYLUA_EMIT(
                    emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, create_closure),
                                      FuncSignature::build<void, void*, void*, int, int, int>(),
                                      invoke, Imm(a), Imm(bx), Imm(static_cast<int>(pc))));
                LuaX86Emitter(cc).bind(done);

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

        LuaX86Emitter(cc).bind(labels[chunk.code.size()]);
        cc.xor_(x86::eax, x86::eax);
        cc.ret();
        LuaX86Emitter(cc).bind(yielded);
        cc.xor_(x86::eax, x86::eax);
        cc.ret();
        cc.end_func();

        const Clock::time_point finalize_start       = Clock::now();
        g_lua50_compile_metrics.emission_nanoseconds = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(finalize_start - emission_start)
                .count());

        if (Error finalize_error = cc.finalize(); finalize_error != Error::kOk)
            throw AsmJitCompileFailure{finalize_error};

        const Clock::time_point finalize_end         = Clock::now();
        g_lua50_compile_metrics.finalize_nanoseconds = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(finalize_end - finalize_start)
                .count());

        if (Section* text = code.text_section())
            g_lua50_compile_metrics.text_section_bytes = text->buffer_size();
        if (Section* address_table = code.address_table_section())
            g_lua50_compile_metrics.address_table_bytes = address_table->buffer_size();
        g_lua50_compile_metrics.total_code_bytes = code.code_size();

        CompiledLuaFn           fn            = nullptr;
        const Clock::time_point install_start = Clock::now();
        if (Error add_error = m_runtime.add(&fn, &code); add_error != Error::kOk) {
            if (out_error)
                *out_error = stringify_error(add_error);
            g_lua50_compile_metrics.install_nanoseconds = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - install_start)
                    .count());
            return nullptr;
        }

        const Clock::time_point compile_end         = Clock::now();
        g_lua50_compile_metrics.install_nanoseconds = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(compile_end - install_start)
                .count());
        return fn;
    } catch (const AsmJitCompileFailure& failure) {
        if (out_error)
            *out_error = stringify_error(failure.error);
        return nullptr;
    }
}

// -----------------------------------------------------------------------------
// RK decoding and chunk validation
// -----------------------------------------------------------------------------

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
    // Keep the existing validation contract. The translator's current entry
    // point performs per-instruction validation while emitting the code.
    return false;
}

// -----------------------------------------------------------------------------
// MOVE
// -----------------------------------------------------------------------------

asmjit::Error Lua50X64Translator::emit_move(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                            const asmjit::x86::Gp& shim, const asmjit::x86::Gp& ci,
                                            int dst, int src)
{
    using namespace asmjit;

    Label fallback    = cc.new_label();
    Label native_path = cc.new_label();
    Label done        = cc.new_label();

    LuaX86Emitter(cc).branch_if_not_zero(L, native_path);

    LuaX86Emitter(cc).bind(fallback);
    InvokeNode* invoke = nullptr;
    POLYLUA_RETURN_IF_ERROR(emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, move),
                                              FuncSignature::build<void, void*, void*, int, int>(),
                                              invoke, Imm(dst), Imm(src)));
    LuaX86Emitter(cc).jump(done);

    LuaX86Emitter(cc).bind(native_path);
    const x86::Gp base        = emit_load_register_base(cc, L);
    const x86::Gp source      = emit_register_address_from_base(cc, base, src);
    const x86::Gp destination = emit_register_address_from_base(cc, base, dst);
    emit_copy_tvalue(cc, source, destination);

    LuaX86Emitter(cc).bind(done);
    return Error::kOk;
}

// -----------------------------------------------------------------------------
// LOADBOOL
// -----------------------------------------------------------------------------

asmjit::Error Lua50X64Translator::emit_load_bool(asmjit::x86::Compiler& cc,
                                                 const asmjit::x86::Gp& L,
                                                 const asmjit::x86::Gp& shim,
                                                 const asmjit::x86::Gp& ci, int dst, int value)
{
    using namespace asmjit;

    Label fallback    = cc.new_label();
    Label native_path = cc.new_label();
    Label done        = cc.new_label();

    LuaX86Emitter(cc).branch_if_not_zero(L, native_path);

    LuaX86Emitter(cc).bind(fallback);
    InvokeNode* invoke = nullptr;
    POLYLUA_RETURN_IF_ERROR(emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, set_boolean),
                                              FuncSignature::build<void, void*, void*, int, int>(),
                                              invoke, Imm(dst), Imm(value)));
    LuaX86Emitter(cc).jump(done);

    LuaX86Emitter(cc).bind(native_path);
    const x86::Gp base        = emit_load_register_base(cc, L);
    const x86::Gp destination = emit_register_address_from_base(cc, base, dst);
    cc.mov(x86::dword_ptr(destination, static_cast<int32_t>(offsetof(lua50::TObject, value))),
           Imm(value));
    cc.mov(x86::dword_ptr(destination, static_cast<int32_t>(offsetof(lua50::TObject, tt))),
           Imm(LUA_TBOOLEAN));

    LuaX86Emitter(cc).bind(done);
    return Error::kOk;
}

// -----------------------------------------------------------------------------
// LOADNIL
// -----------------------------------------------------------------------------

asmjit::Error Lua50X64Translator::emit_load_nil(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                                const asmjit::x86::Gp& shim,
                                                const asmjit::x86::Gp& ci, int first, int last)
{
    using namespace asmjit;

    if (first < 0 || last < first)
        return Error::kInvalidArgument;

    Label fallback    = cc.new_label();
    Label native_path = cc.new_label();
    Label done        = cc.new_label();

    LuaX86Emitter(cc).branch_if_not_zero(L, native_path);

    LuaX86Emitter(cc).bind(fallback);
    InvokeNode* invoke = nullptr;
    POLYLUA_RETURN_IF_ERROR(emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, set_nil_range),
                                              FuncSignature::build<void, void*, void*, int, int>(),
                                              invoke, Imm(first), Imm(last)));
    LuaX86Emitter(cc).jump(done);

    LuaX86Emitter(cc).bind(native_path);
    const x86::Gp base = emit_load_register_base(cc, L);
    for (int reg = first; reg <= last; ++reg) {
        const int offset = reg * static_cast<int>(sizeof(lua50::TObject)) +
                           static_cast<int>(offsetof(lua50::TObject, tt));
        cc.mov(x86::dword_ptr(base, offset), Imm(LUA_TNIL));
    }

    LuaX86Emitter(cc).bind(done);
    return Error::kOk;
}

// -----------------------------------------------------------------------------
// Binary arithmetic
// -----------------------------------------------------------------------------

asmjit::Error
Lua50X64Translator::emit_binary_arithmetic(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                           const asmjit::x86::Gp& shim, const asmjit::x86::Gp& ci,
                                           const BytecodeChunk& chunk, lua50::OpCode op,
                                           int dst_reg, int lhs_operand, int rhs_operand)
{
    using namespace asmjit;

    if (dst_reg < 0 || dst_reg >= chunk.max_stack)
        return Error::kInvalidArgument;

    const RuntimeOperand lhs_decoded = decode_rk(lhs_operand);
    const RuntimeOperand rhs_decoded = decode_rk(rhs_operand);
    if (!is_valid_operand(chunk, lhs_decoded) || !is_valid_operand(chunk, rhs_decoded)) {
        return Error::kInvalidArgument;
    }

    double     lhs_constant    = 0.0;
    double     rhs_constant    = 0.0;
    const bool lhs_is_constant = lhs_decoded.kind == RuntimeOperandKind::Constant;
    const bool rhs_is_constant = rhs_decoded.kind == RuntimeOperandKind::Constant;

    if (lhs_is_constant && !get_numeric_constant(chunk, lhs_decoded, lhs_constant)) {
        return Error::kInvalidArgument;
    }
    if (rhs_is_constant && !get_numeric_constant(chunk, rhs_decoded, rhs_constant)) {
        return Error::kInvalidArgument;
    }

    auto emit_operation = [&](const x86::Vec& lhs, const x86::Vec& rhs) -> Error {
        switch (op) {
        case lua50::OP_ADD:
            LuaX86Emitter(cc).addsd(lhs, rhs);
            return Error::kOk;
        case lua50::OP_SUB:
            LuaX86Emitter(cc).subsd(lhs, rhs);
            return Error::kOk;
        case lua50::OP_MUL:
            LuaX86Emitter(cc).mulsd(lhs, rhs);
            return Error::kOk;
        case lua50::OP_DIV:
            LuaX86Emitter(cc).divsd(lhs, rhs);
            return Error::kOk;
        case lua50::OP_POW:
            return emit_pow(cc, lhs, lhs, rhs);
        default:
            return Error::kInvalidArgument;
        }
    };

    const bool has_register_operand = lhs_decoded.kind == RuntimeOperandKind::Register ||
                                      rhs_decoded.kind == RuntimeOperandKind::Register;

    if (has_register_operand) {
        Label native_path = cc.new_label();
        Label slow_path   = cc.new_label();
        Label done        = cc.new_label();

        // The uncommon conversion path is laid out before the native path.
        LuaX86Emitter(cc).branch_if_not_zero(L, native_path);
        LuaX86Emitter(cc).bind(slow_path);

        x86::Vec slow_lhs = cc.new_xmm_sd();
        x86::Vec slow_rhs = cc.new_xmm_sd();

        auto emit_slow_operand = [&](const RuntimeOperand& operand,
                                     const x86::Vec&       destination) -> Error {
            if (operand.kind == RuntimeOperandKind::Register) {
                return emit_load_register(cc, L, shim, ci, static_cast<int>(operand.index),
                                          destination);
            }

            double value = 0.0;
            if (!get_numeric_constant(chunk, operand, value))
                return Error::kInvalidArgument;
            return emit_load_constant(cc, value, destination);
        };

        POLYLUA_RETURN_IF_ERROR(emit_slow_operand(lhs_decoded, slow_lhs));
        POLYLUA_RETURN_IF_ERROR(emit_slow_operand(rhs_decoded, slow_rhs));
        POLYLUA_RETURN_IF_ERROR(emit_operation(slow_lhs, slow_rhs));
        POLYLUA_RETURN_IF_ERROR(emit_store_register(cc, L, shim, ci, dst_reg, slow_lhs));
        LuaX86Emitter(cc).jump(done);

        // Hot path: one base load, numeric guards, one direct result store.
        LuaX86Emitter(cc).bind(native_path);
        const x86::Gp base = emit_load_register_base(cc, L);
        x86::Vec      lhs  = cc.new_xmm_sd();
        x86::Vec      rhs  = cc.new_xmm_sd();

        if (lhs_is_constant) {
            POLYLUA_RETURN_IF_ERROR(emit_load_constant(cc, lhs_constant, lhs));
        } else {
            const x86::Gp address =
                emit_register_address_from_base(cc, base, static_cast<int>(lhs_decoded.index));
            emit_require_tvalue_type(cc, emit_load_tvalue_type(cc, address), LUA_TNUMBER,
                                     slow_path);
            emit_load_tvalue_number(cc, address, lhs);
        }

        if (rhs_is_constant) {
            POLYLUA_RETURN_IF_ERROR(emit_load_constant(cc, rhs_constant, rhs));
        } else {
            const x86::Gp address =
                emit_register_address_from_base(cc, base, static_cast<int>(rhs_decoded.index));
            emit_require_tvalue_type(cc, emit_load_tvalue_type(cc, address), LUA_TNUMBER,
                                     slow_path);
            emit_load_tvalue_number(cc, address, rhs);
        }

        POLYLUA_RETURN_IF_ERROR(emit_operation(lhs, rhs));
        const x86::Gp destination = emit_register_address_from_base(cc, base, dst_reg);
        cc.mov(x86::dword_ptr(destination, static_cast<int32_t>(offsetof(lua50::TObject, tt))),
               Imm(LUA_TNUMBER));
        cc.movsd(x86::qword_ptr(destination, static_cast<int32_t>(offsetof(lua50::TObject, value))),
                 lhs);

        LuaX86Emitter(cc).bind(done);
        return Error::kOk;
    }

    // Constant/constant has no runtime type checks.
    x86::Vec lhs = cc.new_xmm_sd();
    x86::Vec rhs = cc.new_xmm_sd();
    POLYLUA_RETURN_IF_ERROR(emit_load_constant(cc, lhs_constant, lhs));
    POLYLUA_RETURN_IF_ERROR(emit_load_constant(cc, rhs_constant, rhs));
    POLYLUA_RETURN_IF_ERROR(emit_operation(lhs, rhs));
    return emit_store_register(cc, L, shim, ci, dst_reg, lhs);
}

asmjit::Error Lua50X64Translator::emit_load_register(asmjit::x86::Compiler& cc,
                                                     const asmjit::x86::Gp& L,
                                                     const asmjit::x86::Gp& shim,
                                                     const asmjit::x86::Gp& ci, int reg,
                                                     const asmjit::x86::Vec& dst)
{
    using namespace asmjit;

    Label fallback    = cc.new_label();
    Label native_path = cc.new_label();
    Label done        = cc.new_label();

    LuaX86Emitter(cc).branch_if_not_zero(L, native_path);

    LuaX86Emitter(cc).bind(fallback);
    InvokeNode* invoke = nullptr;
    POLYLUA_RETURN_IF_ERROR(emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, get_num),
                                              FuncSignature::build<double, void*, void*, int>(),
                                              invoke, Imm(reg)));
    invoke->set_ret(0, dst);
    LuaX86Emitter(cc).jump(done);

    LuaX86Emitter(cc).bind(native_path);
    const x86::Gp address = emit_register_address(cc, L, reg);
    emit_require_tvalue_type(cc, emit_load_tvalue_type(cc, address), LUA_TNUMBER, fallback);
    emit_load_tvalue_number(cc, address, dst);

    LuaX86Emitter(cc).bind(done);
    return Error::kOk;
}

asmjit::Error Lua50X64Translator::emit_store_register(asmjit::x86::Compiler& cc,
                                                      const asmjit::x86::Gp& L,
                                                      const asmjit::x86::Gp& shim,
                                                      const asmjit::x86::Gp& ci, int reg,
                                                      const asmjit::x86::Vec& src)
{
    using namespace asmjit;

    Label fallback    = cc.new_label();
    Label native_path = cc.new_label();
    Label done        = cc.new_label();

    LuaX86Emitter(cc).branch_if_not_zero(L, native_path);

    LuaX86Emitter(cc).bind(fallback);
    InvokeNode* invoke = nullptr;
    POLYLUA_RETURN_IF_ERROR(emit_runtime_call(
        cc, L, shim, ci, offsetof(RuntimeShim, set_num),
        FuncSignature::build<void, void*, void*, int, double>(), invoke, Imm(reg), src));
    LuaX86Emitter(cc).jump(done);

    LuaX86Emitter(cc).bind(native_path);
    const x86::Gp address = emit_register_address(cc, L, reg);
    cc.mov(x86::dword_ptr(address, static_cast<int32_t>(offsetof(lua50::TObject, tt))),
           Imm(LUA_TNUMBER));
    cc.movsd(x86::qword_ptr(address, static_cast<int32_t>(offsetof(lua50::TObject, value))), src);

    LuaX86Emitter(cc).bind(done);
    return Error::kOk;
}

// -----------------------------------------------------------------------------
// Numeric constants and operations
// -----------------------------------------------------------------------------

asmjit::Error Lua50X64Translator::emit_load_constant(asmjit::x86::Compiler& cc, double value,
                                                     const asmjit::x86::Vec& dst)
{
    using namespace asmjit;

    const x86::Mem constant = cc.new_double_const(ConstPoolScope::kLocal, value);
    cc.movsd(dst, constant);
    return Error::kOk;
}

asmjit::Error Lua50X64Translator::emit_add(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& dst,
                                           const asmjit::x86::Vec& lhs, const asmjit::x86::Vec& rhs)
{
    cc.movsd(dst, lhs);
    LuaX86Emitter(cc).addsd(dst, rhs);
    return asmjit::Error::kOk;
}

asmjit::Error Lua50X64Translator::emit_sub(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& dst,
                                           const asmjit::x86::Vec& lhs, const asmjit::x86::Vec& rhs)
{
    cc.movsd(dst, lhs);
    LuaX86Emitter(cc).subsd(dst, rhs);
    return asmjit::Error::kOk;
}

asmjit::Error Lua50X64Translator::emit_mul(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& dst,
                                           const asmjit::x86::Vec& lhs, const asmjit::x86::Vec& rhs)
{
    cc.movsd(dst, lhs);
    LuaX86Emitter(cc).mulsd(dst, rhs);
    return asmjit::Error::kOk;
}

asmjit::Error Lua50X64Translator::emit_div(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& dst,
                                           const asmjit::x86::Vec& lhs, const asmjit::x86::Vec& rhs)
{
    cc.movsd(dst, lhs);
    LuaX86Emitter(cc).divsd(dst, rhs);
    return asmjit::Error::kOk;
}

asmjit::Error Lua50X64Translator::emit_pow(asmjit::x86::Compiler& cc, const asmjit::x86::Vec& dst,
                                           const asmjit::x86::Vec& lhs, const asmjit::x86::Vec& rhs)
{
    using namespace asmjit;

    using PowFunction              = double (*)(double, double);
    const PowFunction pow_function = static_cast<PowFunction>(&std::pow);
    const uint64_t    target = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(pow_function));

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

// -----------------------------------------------------------------------------
// C-call return-hook bridge
// -----------------------------------------------------------------------------

void finish_c_call_with_return_hook(void* state, int nresults)
{
    lua50::lua_State* L            = static_cast<lua50::lua_State*>(state);
    lua50::StkId      first_result = L->top - nresults;

    lua50::luaD_poscall(L, 0, first_result);
    L->top = L->ci->top;
}

// -----------------------------------------------------------------------------
// CALL
// -----------------------------------------------------------------------------

asmjit::Error Lua50X64Translator::emit_call_instruction(asmjit::x86::Compiler& cc,
                                                        const asmjit::x86::Gp& L,
                                                        const asmjit::x86::Gp& shim,
                                                        const asmjit::x86::Gp& ci, int base, int b,
                                                        int c, int next_pc)
{
    using namespace asmjit;

    LuaX86Emitter     emit(cc);
    const LuaStateMem lua(L);

    Label fallback = cc.new_label();
    Label done     = cc.new_label();

#if !defined(LUA_COMPATUPVALUES) && !defined(LUA_HARDSTACKTESTS) && \
    !defined(POLYLUA_DISABLE_NATIVE_C_CALLS)

    // Native specialization for fixed zero-result C calls.
    if (c == 1) {
        Label yielded          = cc.new_label();
        Label finish_with_hook = cc.new_label();

        emit.branch_if_zero(L, fallback);

        x86::Gp hookmask = cc.new_gp32();
        emit.movzx(hookmask, lua.hookmask).branch_if_not_zero(hookmask, fallback);

        // The fast path never reallocates the CallInfo array.
        x86::Gp current_ci = cc.new_gp_ptr();
        x86::Gp next_ci    = cc.new_gp_ptr();
        x86::Gp end_ci     = cc.new_gp_ptr();

        emit.mov(current_ci, lua.ci)
            .lea(next_ci, x86::ptr(current_ci, static_cast<int32_t>(sizeof(lua50::CallInfo))))
            .mov(end_ci, lua.end_ci)
            .branch_if_equal(next_ci, end_ci, fallback);

        const x86::Gp function_address = emit_register_address(cc, L, base);
        emit_require_tvalue_type(cc, emit_load_tvalue_type(cc, function_address), LUA_TFUNCTION,
                                 fallback);

        const x86::Gp closure = emit_load_tvalue_pointer(cc, function_address);

        x86::Gp is_c = cc.new_gp32();
        emit.movzx(is_c,
                   x86::byte_ptr(closure, static_cast<int32_t>(offsetof(lua50::CClosure, isC))))
            .branch_if_zero(is_c, fallback);

        x86::Gp c_function = cc.new_gp_ptr();
        emit.mov(c_function,
                 x86::qword_ptr(closure, static_cast<int32_t>(offsetof(lua50::CClosure, f))));

        // B == 0 means the previous instruction established L->top.
        if (b != 0) {
            const int64_t top_offset = static_cast<int64_t>(b) * sizeof(lua50::TObject);
            if (top_offset > std::numeric_limits<int32_t>::max())
                return Error::kInvalidArgument;

            x86::Gp argument_top = cc.new_gp_ptr();

            emit.lea(argument_top, x86::ptr(function_address, static_cast<int32_t>(top_offset)))
                .mov(lua.top, argument_top);
        }

        // Save the caller's next bytecode instruction for resume/return.
        const int64_t pc_byte_offset = static_cast<int64_t>(next_pc) * sizeof(lua50::Instruction);
        if (pc_byte_offset > std::numeric_limits<int32_t>::max())
            return Error::kInvalidArgument;

        x86::Gp register_base  = cc.new_gp_ptr();
        x86::Gp parent_closure = cc.new_gp_ptr();
        x86::Gp parent_proto   = cc.new_gp_ptr();
        x86::Gp code           = cc.new_gp_ptr();
        x86::Gp saved_pc       = cc.new_gp_ptr();

        constexpr int closure_value_offset = -static_cast<int>(sizeof(lua50::TObject)) +
                                             static_cast<int>(offsetof(lua50::TObject, value));

        constexpr int closure_proto_offset = static_cast<int>(offsetof(lua50::Closure, l)) +
                                             static_cast<int>(offsetof(lua50::LClosure, p));

        const LuaCallInfoMem current_call_info(current_ci);

        emit.mov(register_base, lua.base)
            .mov(parent_closure, x86::qword_ptr(register_base, closure_value_offset))
            .mov(parent_proto, x86::ptr(parent_closure, closure_proto_offset))
            .mov(code, x86::ptr(parent_proto, static_cast<int32_t>(offsetof(lua50::Proto, code))))
            .lea(saved_pc, x86::ptr(code, static_cast<int32_t>(pc_byte_offset)))
            .mov(current_ci, lua.ci).mov(current_call_info.savedpc, saved_pc);

        // luaD_checkstack can move the Lua stack, so retain R(A) as an offset.
        x86::Gp stack_base      = cc.new_gp_ptr();
        x86::Gp function_offset = cc.new_gp_ptr();

        emit.mov(stack_base, lua.stack)
            .mov(function_offset, function_address)
            .sub(function_offset, stack_base);

        InvokeNode*    checkstack_invoke = nullptr;
        const uint64_t checkstack_target =
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&lua50::jit_checkstack));

        cc.invoke(Out(checkstack_invoke), checkstack_target,
                  FuncSignature::build<void, void*, int>());
        checkstack_invoke->set_arg(0, L);
        checkstack_invoke->set_arg(1, Imm(LUA_MINSTACK));

        emit.mov(stack_base, lua.stack)
            .mov(function_address, stack_base)
            .add(function_address, function_offset);

        // Create the callee's C CallInfo frame.
        x86::Gp callee_ci   = cc.new_gp_ptr();
        x86::Gp callee_base = cc.new_gp_ptr();
        x86::Gp current_top = cc.new_gp_ptr();
        x86::Gp callee_top  = cc.new_gp_ptr();

        emit.mov(current_ci, lua.ci)
            .lea(callee_ci, x86::ptr(current_ci, static_cast<int32_t>(sizeof(lua50::CallInfo))));

        const LuaCallInfoMem callee_call_info(callee_ci);

        emit.mov(lua.ci, callee_ci)
            .lea(callee_base,
                 x86::ptr(function_address, static_cast<int32_t>(sizeof(lua50::TObject))))
            .mov(lua.base, callee_base)
            .mov(callee_call_info.base, callee_base)
            .mov(current_top, lua.top)
            .lea(callee_top,
                 x86::ptr(current_top, static_cast<int32_t>(LUA_MINSTACK * sizeof(lua50::TObject))))
            .mov(callee_call_info.top, callee_top)
            .mov(callee_call_info.state, Imm(CI_C));

        // Invoke CClosure::f directly.
        InvokeNode* c_call_invoke = nullptr;
        cc.invoke(Out(c_call_invoke), c_function, FuncSignature::build<int, void*>());

        x86::Gp nresults = cc.new_gp32();
        c_call_invoke->set_arg(0, L);
        c_call_invoke->set_ret(0, nresults);

        // Negative result count is the Lua 5.0 C-function yield convention.
        emit.branch_if_negative(nresults, yielded);

        // A C function may install a return hook while running.
        emit.movzx(hookmask, lua.hookmask)
            .and_(hookmask, LUA_MASKRET)
            .branch_if_not_zero(hookmask, finish_with_hook);

        // Complete the zero-result C call without luaD_poscall().
        x86::Gp completed_ci = cc.new_gp_ptr();
        x86::Gp caller_ci    = cc.new_gp_ptr();
        x86::Gp caller_base  = cc.new_gp_ptr();
        x86::Gp caller_top   = cc.new_gp_ptr();

        emit.mov(completed_ci, lua.ci)
            .lea(caller_ci, x86::ptr(completed_ci, -static_cast<int32_t>(sizeof(lua50::CallInfo))));

        const LuaCallInfoMem caller_call_info(caller_ci);

        emit.mov(lua.ci, caller_ci)
            .mov(caller_base, caller_call_info.base)
            .mov(lua.base, caller_base)
            .mov(caller_top, caller_call_info.top)
            .mov(lua.top, caller_top)
            .jump(done)
            .bind(finish_with_hook);

        // Preserve the full Lua return-hook path when required.
        InvokeNode*    hook_completion = nullptr;
        const uint64_t hook_completion_target =
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&finish_c_call_with_return_hook));

        cc.invoke(Out(hook_completion), hook_completion_target,
                  FuncSignature::build<void, void*, int>());
        hook_completion->set_arg(0, L);
        hook_completion->set_arg(1, nresults);

        emit.jump(done).bind(yielded);

        // Leave the C frame active for the resumption path.
        x86::Gp yielding_ci     = cc.new_gp_ptr();
        x86::Gp yielding_caller = cc.new_gp_ptr();

        emit.mov(yielding_ci, lua.ci)
            .lea(yielding_caller,
                 x86::ptr(yielding_ci, -static_cast<int32_t>(sizeof(lua50::CallInfo))));

        const LuaCallInfoMem yielding_call_info(yielding_caller);

        emit.mov(yielding_call_info.state, Imm(CI_SAVEDPC)).xor_(x86::eax, x86::eax).ret();
    }

#endif

    // Generic interpreter-equivalent callback path.
    emit.bind(fallback);

    InvokeNode* invoke = nullptr;
    POLYLUA_RETURN_IF_ERROR(
        emit_runtime_call(cc, L, shim, ci, offsetof(RuntimeShim, call),
                          FuncSignature::build<int, void*, void*, int, int, int, int>(), invoke,
                          Imm(base), Imm(b), Imm(c), Imm(next_pc)));

    x86::Gp status = cc.new_gp32();
    invoke->set_ret(0, status);

    emit.branch_if_zero(status, done).xor_(x86::eax, x86::eax).ret().bind(done);

    return Error::kOk;
}

// -----------------------------------------------------------------------------
// GETTABLE / SETTABLE
// -----------------------------------------------------------------------------

asmjit::Error Lua50X64Translator::emit_get_table(asmjit::x86::Compiler& cc,
                                                 const asmjit::x86::Gp& L,
                                                 const asmjit::x86::Gp& shim,
                                                 const asmjit::x86::Gp& ci, int dst, int table_reg,
                                                 RuntimeOperandKind key_kind, uint32_t key_index,
                                                 int next_pc)
{
    using namespace asmjit;

    Label fallback   = cc.new_label();
    Label raw_lookup = cc.new_label();
    Label array_path = cc.new_label();
    Label done       = cc.new_label();

    LuaX86Emitter(cc).branch_if_not_zero(L, array_path);

    LuaX86Emitter(cc).bind(fallback);
    InvokeNode* invoke = nullptr;
    POLYLUA_RETURN_IF_ERROR(emit_pc_runtime_call(
        cc, L, shim, ci, next_pc, offsetof(RuntimeShim, get_table),
        FuncSignature::build<void, void*, void*, int, int, uint32_t, uint32_t>(), invoke, Imm(dst),
        Imm(table_reg), Imm(static_cast<uint32_t>(key_kind)), Imm(key_index)));
    LuaX86Emitter(cc).jump(done);

    // Non-array keys can still hit an existing hash slot without invoking
    // __index. This path is colder than the array path.
    LuaX86Emitter(cc).bind(raw_lookup);
    x86::Gp raw_table;
    x86::Gp slot;
    x86::Gp raw_base;
    emit_table_raw_lookup(cc, L, table_reg, key_kind, key_index, fallback, raw_table, slot,
                          raw_base);

    LuaX86Emitter(cc).branch_if_equal(emit_load_tvalue_type(cc, slot), LUA_TNIL, fallback);

    const x86::Gp raw_destination = emit_register_address_from_base(cc, raw_base, dst);
    emit_copy_tvalue(cc, slot, raw_destination);
    LuaX86Emitter(cc).jump(done);

    LuaX86Emitter(cc).bind(array_path);
    x86::Gp table;
    x86::Gp element;
    x86::Gp base;
    emit_array_element_address(cc, L, table_reg, key_kind, key_index, raw_lookup, table, element,
                               &base);

    LuaX86Emitter(cc).branch_if_equal(emit_load_tvalue_type(cc, element), LUA_TNIL, fallback);

    const x86::Gp destination = emit_register_address_from_base(cc, base, dst);
    emit_copy_tvalue(cc, element, destination);

    LuaX86Emitter(cc).bind(done);
    return Error::kOk;
}

asmjit::Error
Lua50X64Translator::emit_set_table(asmjit::x86::Compiler& cc, const asmjit::x86::Gp& L,
                                   const asmjit::x86::Gp& shim, const asmjit::x86::Gp& ci,
                                   int table_reg, RuntimeOperandKind key_kind, uint32_t key_index,
                                   RuntimeOperandKind value_kind, uint32_t value_index, int next_pc)
{
    using namespace asmjit;

    Label fallback    = cc.new_label();
    Label native_path = cc.new_label();
    Label done        = cc.new_label();

    // Put the callback path first. The common non-null Lua-state path jumps
    // over it, executes the array fast path, and falls straight into done.
    LuaX86Emitter(cc).branch_if_not_zero(L, native_path);

    LuaX86Emitter(cc).bind(fallback);
    InvokeNode* invoke = nullptr;
    POLYLUA_RETURN_IF_ERROR(emit_pc_runtime_call(
        cc, L, shim, ci, next_pc, offsetof(RuntimeShim, set_table),
        FuncSignature::build<void, void*, void*, int, uint32_t, uint32_t, uint32_t, uint32_t>(),
        invoke, Imm(table_reg), Imm(static_cast<uint32_t>(key_kind)), Imm(key_index),
        Imm(static_cast<uint32_t>(value_kind)), Imm(value_index)));
    LuaX86Emitter(cc).jump(done);

    LuaX86Emitter(cc).bind(native_path);

    // Keep SETTABLE's common array path compact. Out-of-array keys go
    // directly to luaV_settable instead of paying for a speculative luaH_get
    // lookup. The previous hash-probe fast path added a call and another
    // branch to every failed array guard; the 20k-write benchmark showed that
    // this was slower than using Lua's normal insertion path.
    x86::Gp table;
    x86::Gp element;
    x86::Gp base;
    emit_array_element_address(cc, L, table_reg, key_kind, key_index, fallback, table, element,
                               &base);

    const x86::Gp element_type = emit_load_tvalue_type(cc, element);
    Label         array_store  = cc.new_label();
    LuaX86Emitter(cc).branch_if_not_equal(element_type, LUA_TNIL, array_store);

    // A nil slot may invoke __newindex. Only bypass Lua when the metatable's
    // cached absence bit proves that no such metamethod exists.
    emit_require_cached_no_newindex(cc, table, fallback);

    LuaX86Emitter(cc).bind(array_store);
    const x86::Gp source = emit_rk_object_address(cc, base, value_kind, value_index, fallback);

    // Match luaH_set(): invalidate the tag-method cache before overwriting.
    cc.mov(x86::byte_ptr(table, static_cast<int32_t>(offsetof(lua50::Table, flags))), Imm(0));
    emit_copy_tvalue(cc, source, element);

    LuaX86Emitter(cc).bind(done);
    return Error::kOk;
}

// -----------------------------------------------------------------------------
// GETUPVAL / SETUPVAL
// -----------------------------------------------------------------------------

asmjit::Error Lua50X64Translator::emit_get_upvalue(asmjit::x86::Compiler& cc,
                                                   const asmjit::x86::Gp& L,
                                                   const asmjit::x86::Gp& shim,
                                                   const asmjit::x86::Gp& ci, int dst,
                                                   uint32_t upvalue_index, int next_pc)
{
    using namespace asmjit;

    Label fallback    = cc.new_label();
    Label native_path = cc.new_label();
    Label done        = cc.new_label();

    LuaX86Emitter(cc).branch_if_not_zero(L, native_path);

    LuaX86Emitter(cc).bind(fallback);
    InvokeNode* invoke = nullptr;
    POLYLUA_RETURN_IF_ERROR(
        emit_pc_runtime_call(cc, L, shim, ci, next_pc, offsetof(RuntimeShim, get_upvalue),
                             FuncSignature::build<void, void*, void*, int, int>(), invoke, Imm(dst),
                             Imm(static_cast<int>(upvalue_index))));
    LuaX86Emitter(cc).jump(done);

    LuaX86Emitter(cc).bind(native_path);
    x86::Gp       base;
    const x86::Gp upvalue = emit_current_lua_upvalue(cc, L, upvalue_index, fallback, base);

    x86::Gp source = cc.new_gp_ptr();
    cc.mov(source, x86::qword_ptr(upvalue, static_cast<int32_t>(offsetof(lua50::UpVal, v))));

    const x86::Gp destination = emit_register_address_from_base(cc, base, dst);
    emit_copy_tvalue(cc, source, destination);

    LuaX86Emitter(cc).bind(done);
    return Error::kOk;
}

asmjit::Error Lua50X64Translator::emit_set_upvalue(asmjit::x86::Compiler& cc,
                                                   const asmjit::x86::Gp& L,
                                                   const asmjit::x86::Gp& shim,
                                                   const asmjit::x86::Gp& ci, int src,
                                                   uint32_t upvalue_index, int next_pc)
{
    using namespace asmjit;

    Label fallback    = cc.new_label();
    Label native_path = cc.new_label();
    Label done        = cc.new_label();

    LuaX86Emitter(cc).branch_if_not_zero(L, native_path);

    LuaX86Emitter(cc).bind(fallback);
    InvokeNode* invoke = nullptr;
    POLYLUA_RETURN_IF_ERROR(
        emit_pc_runtime_call(cc, L, shim, ci, next_pc, offsetof(RuntimeShim, set_upvalue),
                             FuncSignature::build<void, void*, void*, int, int>(), invoke, Imm(src),
                             Imm(static_cast<int>(upvalue_index))));
    LuaX86Emitter(cc).jump(done);

    LuaX86Emitter(cc).bind(native_path);
    x86::Gp       base;
    const x86::Gp upvalue = emit_current_lua_upvalue(cc, L, upvalue_index, fallback, base);

    x86::Gp destination = cc.new_gp_ptr();
    cc.mov(destination, x86::qword_ptr(upvalue, static_cast<int32_t>(offsetof(lua50::UpVal, v))));

    const x86::Gp source = emit_register_address_from_base(cc, base, src);
    emit_copy_tvalue(cc, source, destination);

    LuaX86Emitter(cc).bind(done);
    return Error::kOk;
}

#undef POLYLUA_RETURN_IF_ERROR
#undef POLYLUA_EMIT

} // namespace polylua
