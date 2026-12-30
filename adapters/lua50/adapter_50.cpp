#include <adapters/lua50/adapter_50.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>

// ============================================================
// Embed Lua 5.0 inside polylua::lua50
// ============================================================

namespace polylua {
namespace lua50 {

#include <lua-5.0/lapi.c>
#include <lua-5.0/lauxlib.c>
#include <lua-5.0/lcode.c>
#include <lua-5.0/ldebug.c>
#include <lua-5.0/ldo.c>
#include <lua-5.0/ldump.c>
#include <lua-5.0/lfunc.c>

// ============================================================
// GC interception
// ============================================================

void luaF_freeproto(lua_State* L, Proto* proto);
void luaF_freeproto_jit(lua_State* L, Proto* proto);

#define luaF_freeproto luaF_freeproto_jit
#include <lua-5.0/lgc.c>
#undef luaF_freeproto

#include <lua-5.0/llex.c>
#include <lua-5.0/lmem.c>
#include <lua-5.0/lobject.c>
#include <lua-5.0/lopcodes.c>
#include <lua-5.0/lparser.c>
#include <lua-5.0/lstate.c>
#include <lua-5.0/lstring.c>
#include <lua-5.0/ltable.c>
#include <lua-5.0/ltm.c>
#include <lua-5.0/lundump.c>

// Keep Lua's original interpreter available.
#define luaV_execute luaV_execute_interpreter
#include <lua-5.0/lvm.c>
#undef luaV_execute

#include <lua-5.0/lzio.c>

// ============================================================
// GC interception implementation
// ============================================================

void luaF_freeproto_jit(lua_State* L, Proto* proto)
{
    polylua::Lua50Host* host = polylua::Lua50Host::from_state(L);

    if (host != nullptr)
        host->on_proto_destroy(proto);

    // Release the original Lua prototype.
    luaF_freeproto(L, proto);
}
// ============================================================
// Common runtime helpers
// ============================================================

static lua_State* jit_state(void* state) noexcept
{
    return static_cast<lua_State*>(state);
}

static StkId jit_register(lua_State* L, int reg) noexcept
{
    return L->base + reg;
}

static bool jit_read_number(lua_State* L, int reg, double& result) noexcept
{
    const TObject* value = jit_register(L, reg);

    if (!ttisnumber(value)) {
        result = 0.0;
        return false;
    }

    result = static_cast<double>(nvalue(value));
    return true;
}

static bool jit_is_integer(double number) noexcept
{
    constexpr double MinInteger          = -9223372036854775808.0;
    constexpr double MaxIntegerExclusive = 9223372036854775808.0;

    return std::isfinite(number) && std::trunc(number) == number && number >= MinInteger &&
           number < MaxIntegerExclusive;
}

static void jit_write_number(lua_State* L, int reg, lua_Number value)
{
    setnvalue(jit_register(L, reg), value);
}

// ============================================================
// Numeric runtime callbacks
// ============================================================

double jit_get_number(void* state, void*, int reg)
{
    double result = 0.0;
    jit_read_number(jit_state(state), reg, result);
    return result;
}

RuntimeNumberKind jit_get_number_kind(void* state, void*, int reg)
{
    double number = 0.0;

    if (!jit_read_number(jit_state(state), reg, number))
        return RuntimeNumberKind::NotNumber;

    return jit_is_integer(number) ? RuntimeNumberKind::Integer : RuntimeNumberKind::Float;
}

int64_t jit_get_integer(void* state, void*, int reg)
{
    double number = 0.0;

    if (!jit_read_number(jit_state(state), reg, number))
        return 0;

    if (!jit_is_integer(number))
        return 0;

    return static_cast<int64_t>(number);
}

double jit_get_float(void* state, void*, int reg)
{
    return jit_get_number(state, nullptr, reg);
}

void jit_set_number(void* state, void*, int reg, double value)
{
    jit_write_number(jit_state(state), reg, static_cast<lua_Number>(value));
}

void jit_set_integer(void* state, void*, int reg, int64_t value)
{
    jit_write_number(jit_state(state), reg, static_cast<lua_Number>(value));
}

void jit_set_float(void* state, void*, int reg, double value)
{
    jit_set_number(state, nullptr, reg, value);
}

// ------------------------------------------------------------
// Common helpers
// ------------------------------------------------------------

lua50::LClosure* jit_current_closure(lua50::lua_State* L)
{
    return &clvalue(L->base - 1)->l;
}

lua50::TObject* jit_resolve_operand(lua50::lua_State* L, RuntimeOperandKind kind, uint32_t index)
{
    switch (kind) {
    case RuntimeOperandKind::Register:
        return L->base + index;

    case RuntimeOperandKind::Constant:
        return jit_current_closure(L)->p->k + index;

    default:
        lua50::luaG_runerror(L, "Invalid JIT operand");
        return nullptr;
    }
}

// ------------------------------------------------------------
// MOVE
// ------------------------------------------------------------

void jit_move(void* state, void*, int dst, int src)
{
    lua50::lua_State* L = static_cast<lua50::lua_State*>(state);

    setobjs2s(L->base + dst, L->base + src);
}

// ------------------------------------------------------------
// LOADK
// ------------------------------------------------------------

void jit_load_constant(void* state, void*, int dst, int constant_index)
{
    lua50::lua_State* L       = static_cast<lua50::lua_State*>(state);
    lua50::LClosure*  closure = jit_current_closure(L);

    setobj2s(L->base + dst, closure->p->k + constant_index);
}

// ------------------------------------------------------------
// LOADBOOL
// ------------------------------------------------------------

void jit_set_boolean(void* state, void*, int reg, int value)
{
    lua50::lua_State* L = static_cast<lua50::lua_State*>(state);

    setbvalue(L->base + reg, value);
}

// ------------------------------------------------------------
// LOADNIL
// ------------------------------------------------------------

void jit_set_nil_range(void* state, void*, int first, int last)
{
    lua50::lua_State* L = static_cast<lua50::lua_State*>(state);

    for (int reg = first; reg <= last; ++reg)
        setnilvalue(L->base + reg);
}

// ------------------------------------------------------------
// Comparisons
// ------------------------------------------------------------

int jit_compare(void* state, void*, RuntimeCompareOp op, RuntimeOperandKind lhs_kind,
                uint32_t lhs_index, RuntimeOperandKind rhs_kind, uint32_t rhs_index)
{
    lua50::lua_State* L = static_cast<lua50::lua_State*>(state);

    lua50::TObject* lhs = jit_resolve_operand(L, lhs_kind, lhs_index);
    lua50::TObject* rhs = jit_resolve_operand(L, rhs_kind, rhs_index);

    switch (op) {
    case RuntimeCompareOp::Equal:
        // Lua 5.0 only calls luaV_equalval for matching types.
        if (ttype(lhs) != ttype(rhs))
            return 0;

        return lua50::luaV_equalval(L, lhs, rhs);

    case RuntimeCompareOp::Less:
        return lua50::luaV_lessthan(L, lhs, rhs);

    case RuntimeCompareOp::LessEqual:
        // luaV_lessequal is static in Lua 5.0's lvm.c.
        // This adapter embeds lvm.c in the same translation unit.
        return lua50::luaV_lessequal(L, lhs, rhs);
    }

    lua50::luaG_runerror(L, "Invalid JIT comparison operation");
    return 0;
}

// ------------------------------------------------------------
// TEST / NOT
// ------------------------------------------------------------

int jit_is_truthy(void* state, void*, int reg)
{
    lua50::lua_State* L = static_cast<lua50::lua_State*>(state);

    return !l_isfalse(L->base + reg);
}

// ------------------------------------------------------------
// GETUPVAL
// ------------------------------------------------------------

void jit_get_upvalue(void* state, void*, int dst, int index)
{
    lua50::lua_State* L       = static_cast<lua50::lua_State*>(state);
    lua50::LClosure*  closure = jit_current_closure(L);

    if (index < 0 || index >= closure->nupvalues) {
        lua50::luaG_runerror(L, "JIT upvalue index out of range");
        return;
    }

    setobj2s(L->base + dst, closure->upvals[index]->v);
}

// ------------------------------------------------------------
// SETUPVAL
// ------------------------------------------------------------

void jit_set_upvalue(void* state, void*, int src, int index)
{
    lua50::lua_State* L       = static_cast<lua50::lua_State*>(state);
    lua50::LClosure*  closure = jit_current_closure(L);

    if (index < 0 || index >= closure->nupvalues) {
        lua50::luaG_runerror(L, "JIT upvalue index out of range");
        return;
    }

    setobj(closure->upvals[index]->v, L->base + src);
}

// ------------------------------------------------------------
// CLOSE
// ------------------------------------------------------------

void jit_close_upvalues(void* state, void*, int first_reg)
{
    lua50::lua_State* L = static_cast<lua50::lua_State*>(state);

    if (L->openupval != nullptr)
        lua50::luaF_close(L, L->base + first_reg);
}

// ------------------------------------------------------------
// GETGLOBAL
// ------------------------------------------------------------

void jit_get_global(void* state, void*, int dst, int constant_index)
{
    lua50::lua_State* L       = static_cast<lua50::lua_State*>(state);
    lua50::LClosure*  closure = jit_current_closure(L);

    lua50::TObject* key = closure->p->k + constant_index;

    const lua50::TObject* value = lua50::luaV_gettable(L, &closure->g, key, 0);

    // Reacquire L->base after a possible metamethod call.
    setobj2s(L->base + dst, value);
}

// ------------------------------------------------------------
// SETGLOBAL
// ------------------------------------------------------------

void jit_set_global(void* state, void*, int src, int constant_index)
{
    lua50::lua_State* L       = static_cast<lua50::lua_State*>(state);
    lua50::LClosure*  closure = jit_current_closure(L);

    lua50::TObject* key = closure->p->k + constant_index;

    lua50::luaV_settable(L, &closure->g, key, L->base + src);
}

// ------------------------------------------------------------
// GETTABLE
// ------------------------------------------------------------

void jit_get_table(void* state, void*, int dst, int table_reg, RuntimeOperandKind key_kind,
                   uint32_t key_index)
{
    lua50::lua_State* L = static_cast<lua50::lua_State*>(state);

    lua50::TObject* table = L->base + table_reg;

    lua50::TObject* key = jit_resolve_operand(L, key_kind, key_index);

    const lua50::TObject* value = lua50::luaV_gettable(L, table, key, 0);

    // luaV_gettable can invoke __index and reallocate the Lua stack.
    setobj2s(L->base + dst, value);
}

// ------------------------------------------------------------
// SETTABLE
// ------------------------------------------------------------

void jit_set_table(void* state, void*, int table_reg, RuntimeOperandKind key_kind,
                   uint32_t key_index, RuntimeOperandKind value_kind, uint32_t value_index)
{
    lua50::lua_State* L = static_cast<lua50::lua_State*>(state);

    lua50::TObject* table = L->base + table_reg;

    lua50::TObject* key = jit_resolve_operand(L, key_kind, key_index);

    lua50::TObject* value = jit_resolve_operand(L, value_kind, value_index);

    lua50::luaV_settable(L, table, key, value);
}

// ------------------------------------------------------------
// NEWTABLE
// ------------------------------------------------------------

void jit_new_table(void* state, void*, int dst, int array_size_hint, int hash_size_hint)
{
    lua50::lua_State* L = static_cast<lua50::lua_State*>(state);

    lua50::Table* table = lua50::luaH_new(L, array_size_hint, hash_size_hint);

    sethvalue(L->base + dst, table);

    luaC_checkGC(L);
}

// ------------------------------------------------------------
// SELF
// ------------------------------------------------------------

void jit_self(void* state, void*, int dst, int object_reg, RuntimeOperandKind key_kind,
              uint32_t key_index)
{
    lua50::lua_State* L = static_cast<lua50::lua_State*>(state);

    lua50::TObject* object = L->base + object_reg;

    lua50::TObject* key = jit_resolve_operand(L, key_kind, key_index);

    if (!ttisstring(key)) {
        lua50::luaG_runerror(L, "SELF expects a string key");
        return;
    }

    // OP_SELF also copies the receiver into A + 1.
    setobjs2s(L->base + dst + 1, object);

    const lua50::TObject* value = lua50::luaV_gettable(L, object, key, 0);

    setobj2s(L->base + dst, value);
}

// ------------------------------------------------------------
// CONCAT
// ------------------------------------------------------------

void jit_concat(void* state, void*, int dst, int first_reg, int last_reg)
{
    lua50::lua_State* L = static_cast<lua50::lua_State*>(state);

    const int count = last_reg - first_reg + 1;

    lua50::luaV_concat(L, count, last_reg);

    // luaV_concat can invoke __concat and reallocate the stack.
    setobjs2s(L->base + dst, L->base + first_reg);

    luaC_checkGC(L);
}

// ------------------------------------------------------------
// FORLOOP
// ------------------------------------------------------------

int jit_for_loop(void* state, void*, int base)
{
    lua50::lua_State* L = static_cast<lua50::lua_State*>(state);

    lua50::StkId ra = L->base + base;

    if (!ttisnumber(ra)) {
        lua50::luaG_runerror(L, "'for' initial value must be a number");
        return 0;
    }

    // Lua 5.0 converts numeric strings in the limit and step registers.
    if (!ttisnumber(ra + 1) && lua50::luaV_tonumber(ra + 1, ra + 1) == nullptr) {
        lua50::luaG_runerror(L, "'for' limit must be a number");
        return 0;
    }

    if (!ttisnumber(ra + 2) && lua50::luaV_tonumber(ra + 2, ra + 2) == nullptr) {
        lua50::luaG_runerror(L, "'for' step must be a number");
        return 0;
    }

    const lua50::lua_Number step  = nvalue(ra + 2);
    const lua50::lua_Number index = nvalue(ra) + step;
    const lua50::lua_Number limit = nvalue(ra + 1);

    if (step > 0 ? index <= limit : index >= limit) {
        setnvalue(ra, index);
        return 1;
    }

    return 0;
}

// ------------------------------------------------------------
// TFORPREP
// ------------------------------------------------------------

int jit_tfor_prep(void* state, void*, int base)
{
    lua50::lua_State* L = static_cast<lua50::lua_State*>(state);

    lua50::StkId ra = L->base + base;

    if (ttistable(ra)) {
        // Preserve the original table as the iterator state.
        setobjs2s(ra + 1, ra);

        // Replace A with the global next function.
        lua50::TString* next_name = luaS_new(L, "next");

        setobj2s(ra, lua50::luaH_getstr(hvalue(gt(L)), next_name));
    }

    // TFORPREP always performs its bytecode jump.
    return 1;
}

// ------------------------------------------------------------
// TFORLOOP
// ------------------------------------------------------------

int jit_tfor_loop(void* state, void*, int base, int c)
{
    lua50::lua_State* L = static_cast<lua50::lua_State*>(state);

    const int nvars = c + 1;

    lua50::StkId ra        = L->base + base;
    lua50::StkId call_base = ra + nvars + 2;

    // Push iterator, state and control variable.
    setobjs2s(call_base, ra);
    setobjs2s(call_base + 1, ra + 1);
    setobjs2s(call_base + 2, ra + 2);

    L->top = call_base + 3;

    // Call iterator and request nvars results.
    lua50::luaD_call(L, call_base, nvars);

    L->top = L->ci->top;

    // The call may have reallocated the stack. Reacquire pointers.
    ra        = L->base + base + 2;
    call_base = ra + nvars;

    for (int i = nvars - 1; i >= 0; --i)
        setobjs2s(ra + i, call_base + i);

    // A nil first result terminates the generic loop.
    return !ttisnil(ra);
}

// ------------------------------------------------------------
// SETLIST / SETLISTO
// ------------------------------------------------------------

void jit_set_list(void* state, void*, int table_reg, int bx, int open)
{
    lua50::lua_State* L = static_cast<lua50::lua_State*>(state);

    lua50::StkId table_value = L->base + table_reg;

    if (!ttistable(table_value)) {
        lua50::luaG_runerror(L, "SETLIST expects a table");
        return;
    }

    lua50::Table* table = hvalue(table_value);

    int count = 0;
    int block = bx;

    if (open != 0) {
        count = static_cast<int>(L->top - table_value - 1);

        // Restore the frame top after consuming open results.
        L->top = L->ci->top;
    } else {
        count = (block & (LFIELDS_PER_FLUSH - 1)) + 1;
    }

    block &= ~(LFIELDS_PER_FLUSH - 1);

    for (int i = 1; i <= count; ++i) {
        lua50::TObject* destination = lua50::luaH_setnum(L, table, block + i);

        lua50::TObject* source = L->base + table_reg + i;

        setobj2t(destination, source);
    }
}

// ------------------------------------------------------------
// CLOSURE
// ------------------------------------------------------------

void jit_create_closure(void* state, void*, int dst, int prototype_index, int pc)
{
    lua50::lua_State* L = static_cast<lua50::lua_State*>(state);

    lua50::LClosure* current      = jit_current_closure(L);
    lua50::Proto*    parent_proto = current->p;

    if (prototype_index < 0 || prototype_index >= parent_proto->sizep) {
        lua50::luaG_runerror(L, "JIT child prototype index out of range");
        return;
    }

    lua50::Proto* child_proto = parent_proto->p[prototype_index];

    const int nups = child_proto->nups;

    lua50::Closure* new_closure = lua50::luaF_newLclosure(L, nups, &current->g);

    new_closure->l.p = child_proto;

    // The instructions following OP_CLOSURE describe the captures.
    for (int i = 0; i < nups; ++i) {
        const lua50::Instruction capture = parent_proto->code[pc + i + 1];

        const lua50::OpCode capture_op = lua50::get_opcode(capture);

        const int capture_index = lua50::get_arg_b(capture);

        if (capture_op == lua50::OP_GETUPVAL) {
            if (capture_index < 0 || capture_index >= current->nupvalues) {
                lua50::luaG_runerror(L, "JIT closure upvalue index out of range");
                return;
            }

            new_closure->l.upvals[i] = current->upvals[capture_index];
        } else if (capture_op == lua50::OP_MOVE) {
            new_closure->l.upvals[i] = lua50::luaF_findupval(L, L->base + capture_index);
        } else {
            lua50::luaG_runerror(L, "Invalid JIT closure capture instruction");
            return;
        }
    }

    // Root the closure before allowing GC.
    setclvalue(L->base + dst, new_closure);

    luaC_checkGC(L);
}
static StkId jit_precall_c(lua_State* L, StkId function, bool& handled)
{
    handled = false;

    // Only handle actual C closures.
    if (!ttisfunction(function) || !clvalue(function)->l.isC)
        return nullptr;

    handled = true;

    // This is the original C branch of luaD_precall().

    ptrdiff_t funcr = savestack(L, function);

    if (L->ci + 1 == L->end_ci)
        luaD_growCI(L);
    else
        condhardstacktests(luaD_reallocCI(L, L->size_ci));

    luaD_checkstack(L, LUA_MINSTACK);

    CallInfo* ci = ++L->ci;

    L->base = L->ci->base = restorestack(L, funcr) + 1;

    ci->top   = L->top + LUA_MINSTACK;
    ci->state = CI_C;

    if (L->hookmask & LUA_MASKCALL)
        luaD_callhook(L, LUA_HOOKCALL, -1);

    lua_unlock(L);

#ifdef LUA_COMPATUPVALUES
    lua_pushupvalues(L);
#endif

    const int n = (*clvalue(L->base - 1)->c.f)(L);

    lua_lock(L);

    return L->top - n;
}

} // namespace lua50
} // namespace polylua

// ============================================================
// JIT runtime callbacks
// ============================================================

namespace polylua {
namespace {

void update_jit_pc(lua50::lua_State* L, int next_pc)
{
    if (L == nullptr || L->ci == nullptr || L->base == nullptr)
        return;

    lua50::CallInfo* ci = L->ci;

    lua50::LClosure* closure = &clvalue(L->base - 1)->l;

    const lua50::Instruction* saved_pc = closure->p->code + next_pc;

    ci->u.l.savedpc = saved_pc;

    // luaV_execute stores the address of its local pc variable here.
    if (ci->u.l.pc != nullptr)
        *ci->u.l.pc = saved_pc;
}

int jit_debug_checkpoint(void* state, void* frame, int current_pc)
{
    (void)frame;

    lua50::lua_State* L = static_cast<lua50::lua_State*>(state);
    if (L == nullptr || L->ci == nullptr || L->base == nullptr)
        return 0;

    // Publish the next instruction before calling any hook or debugger code.
    // Lua's debug API uses this PC to determine the active source line.
    update_jit_pc(L, current_pc + 1);

    // Keep Lua 5.0's original line/count-hook semantics for JIT frames.
    if ((L->hookmask & (LUA_MASKLINE | LUA_MASKCOUNT)) != 0 &&
        (--L->hookcount == 0 || (L->hookmask & LUA_MASKLINE) != 0)) {
        lua50::traceexec(L);

        // Match the interpreter's resume position if a Lua hook yielded.
        if ((L->ci->state & CI_YIELD) != 0) {
            lua50::LClosure* closure = &clvalue(L->base - 1)->l;
            L->ci->u.l.savedpc       = closure->p->code + current_pc;
            L->ci->state             = CI_YIELD | CI_SAVEDPC;
            return 1;
        }
    }

    polylua::Lua50Host* host = polylua::Lua50Host::from_state(L);
    if (host != nullptr && host->debug_instruction_callback_enabled())
        host->dispatch_debug_instruction(L, current_pc);

    return 0;
}

// ------------------------------------------------------------
// Save program counter
// ------------------------------------------------------------

void jit_save_pc(void* state, void*, int next_pc)
{
    lua50::lua_State* L = static_cast<lua50::lua_State*>(state);

    update_jit_pc(L, next_pc);
}

// ------------------------------------------------------------
// Normal function call
// ------------------------------------------------------------

enum class JitCallStatus : int
{
    Completed = 0,
    Yielded   = 1
};

int jit_call(void* state, void* frame, int base, int b, int c, int next_pc)
{
    lua50::lua_State* L = static_cast<lua50::lua_State*>(state);

    // Keep the frame index because luaD_precall() can grow CallInfo
    // and invalidate the original frame pointer.
    lua50::CallInfo* caller_frame = static_cast<lua50::CallInfo*>(frame);
    const ptrdiff_t  caller_index = caller_frame - L->base_ci;

    update_jit_pc(L, next_pc);

    lua50::StkId function = L->base + base;

    if (b != 0)
        L->top = function + b;

    lua50::StkId first_result = lua50::luaD_precall(L, function);

    // A C function yielded. Do not pop its CallInfo.
    if (first_result != nullptr && first_result > L->top) {
        lua_assert(L->ci->state == (CI_C | CI_YIELD));

        (L->base_ci + caller_index)->state = CI_SAVEDPC;

        return static_cast<int>(JitCallStatus::Yielded);
    }

    const bool entered_lua_function = (first_result == nullptr);

    if (entered_lua_function) {
        if (++L->nCcalls >= LUA_MAXCCALLS) {
            if (L->nCcalls == LUA_MAXCCALLS)
                lua50::luaG_runerror(L, "C stack overflow");
            else if (L->nCcalls >= (LUA_MAXCCALLS + (LUA_MAXCCALLS >> 3)))
                lua50::luaD_throw(L, LUA_ERRERR);
        }

        polylua::Lua50Host*    host     = nullptr;
        polylua::CompiledLuaFn compiled = nullptr;

        host = polylua::Lua50Host::from_state(L);

        if (host != nullptr) {
            lua50::LClosure* closure = &clvalue(L->base - 1)->l;
            compiled                 = host->find_compiled_function(closure->p);
        }

        if (compiled != nullptr) {
            const lua50::Instruction* pc = L->ci->u.l.savedpc;

            L->ci->u.l.pc = &pc;
            L->ci->state  = CI_HASFRAME;

            if (L->hookmask & LUA_MASKCALL)
                lua50::luaD_callhook(L, LUA_HOOKCALL, -1);

            const RuntimeShim& shim = host->runtime_shim();

            first_result = static_cast<lua50::StkId>(compiled(L, &shim, L->ci));
        } else {
            first_result = lua50::luaV_execute(L);
        }

        // A nested compiled/interpreted function yielded.
        if (first_result == nullptr) {
            if (L->ci->state == (CI_C | CI_YIELD)) {
                (L->base_ci + caller_index)->state = CI_SAVEDPC;

                --L->nCcalls;

                return static_cast<int>(JitCallStatus::Yielded);
            }

            lua50::luaG_runerror(L, "JIT function returned a null result pointer");

            return static_cast<int>(JitCallStatus::Completed);
        }
    }

    // Normal call completion.
    if (c == 1 && (L->hookmask & LUA_MASKRET) == 0) {
        --L->ci;
        L->base = L->ci->base;
        L->top  = L->ci->top;
    } else {
        lua50::luaD_poscall(L, c - 1, first_result);

        if (c != 0)
            L->top = L->ci->top;
    }

    if (entered_lua_function)
        --L->nCcalls;

    return static_cast<int>(JitCallStatus::Completed);
}

// ------------------------------------------------------------
// Return from a JIT function
// ------------------------------------------------------------

void* jit_return(void* state, void*, int first_reg, int nresults, int next_pc)
{
    lua50::lua_State* L = static_cast<lua50::lua_State*>(state);

    lua50::StkId first_result = L->base + first_reg;

    update_jit_pc(L, next_pc);

    // nresults == -1 means variable number of results.
    if (nresults >= 0)
        L->top = first_result + nresults;

    if (L->openupval != nullptr)
        lua50::luaF_close(L, L->base);

    L->ci->state = CI_SAVEDPC;

    return first_result;
}

// ------------------------------------------------------------
// Tail call
// ------------------------------------------------------------
//
// This currently implements call + return semantics.
// It does not implement Lua's tail-call frame replacement
// or native stack-space optimisation.
//

void* jit_tail_call(void* state, void*, int base, int b, int, int next_pc)
{
    lua50::lua_State* L = static_cast<lua50::lua_State*>(state);

    update_jit_pc(L, next_pc);

    lua50::StkId function = L->base + base;

    if (b != 0)
        L->top = function + b;

    // Close the current frame's open upvalues before the tail call.
    if (L->openupval != nullptr)
        lua50::luaF_close(L, L->base);

    // Preserve all results. The caller determines its result count.
    lua50::luaD_call(L, function, LUA_MULTRET);

    // The results now occupy the original base register.
    lua50::StkId first_result = L->base + base;

    update_jit_pc(L, next_pc);

    L->ci->state = CI_SAVEDPC;

    return first_result;
}

} // namespace
} // namespace polylua

// ============================================================
// Host registry
// ============================================================

namespace polylua {
namespace {

using HostRegistry = std::unordered_map<lua50::lua_State*, Lua50Host*>;

HostRegistry& host_registry()
{
    static HostRegistry registry;
    return registry;
}

std::atomic<std::uint64_t>& host_registry_generation() noexcept
{
    static std::atomic<std::uint64_t> generation{1};
    return generation;
}

struct HostRegistryCache
{
    lua50::lua_State* main_state = nullptr;
    Lua50Host*        host       = nullptr;
    std::uint64_t     generation = 0;
};

thread_local HostRegistryCache host_registry_cache;

void register_host(lua50::lua_State* main_state, Lua50Host* host)
{
    const bool inserted = host_registry().emplace(main_state, host).second;

    if (inserted)
        host_registry_generation().fetch_add(1, std::memory_order_release);
}

void unregister_host(lua50::lua_State* main_state, Lua50Host* host)
{
    const auto it = host_registry().find(main_state);

    if (it != host_registry().end() && it->second == host) {
        host_registry().erase(it);
        host_registry_generation().fetch_add(1, std::memory_order_release);
    }
}
lua50::lua_State* get_main_state(lua50::lua_State* state) noexcept
{
    if (state == nullptr || state->l_G == nullptr)
        return nullptr;

    return state->l_G->mainthread;
}

RuntimeShim make_lua50_runtime_shim()
{
    RuntimeShim shim{};

    // Register operations
    shim.move          = &lua50::jit_move;
    shim.load_constant = &lua50::jit_load_constant;
    shim.set_boolean   = &lua50::jit_set_boolean;
    shim.set_nil_range = &lua50::jit_set_nil_range;

    // Numeric operations.
    shim.get_num = &lua50::jit_get_number;
    shim.set_num = &lua50::jit_set_number;

    shim.get_number_kind = &lua50::jit_get_number_kind;
    shim.get_integer     = &lua50::jit_get_integer;
    shim.get_float       = &lua50::jit_get_float;

    shim.set_integer = &lua50::jit_set_integer;
    shim.set_float   = &lua50::jit_set_float;

    // Comparisons and conditions.
    shim.compare   = &lua50::jit_compare;
    shim.is_truthy = &lua50::jit_is_truthy;

    // Upvalues.
    shim.get_upvalue    = &lua50::jit_get_upvalue;
    shim.set_upvalue    = &lua50::jit_set_upvalue;
    shim.close_upvalues = &lua50::jit_close_upvalues;

    // Globals and tables.
    shim.get_global = &lua50::jit_get_global;
    shim.set_global = &lua50::jit_set_global;
    shim.get_table  = &lua50::jit_get_table;
    shim.set_table  = &lua50::jit_set_table;
    shim.new_table  = &lua50::jit_new_table;
    shim.self       = &lua50::jit_self;
    shim.concat     = &lua50::jit_concat;

    // Calls and returns.
    shim.save_pc   = &jit_save_pc;
    shim.call      = &jit_call;
    shim.tail_call = &jit_tail_call;
    shim.ret       = &jit_return;

    // Loops.
    shim.for_loop  = &lua50::jit_for_loop;
    shim.tfor_loop = &lua50::jit_tfor_loop;
    shim.tfor_prep = &lua50::jit_tfor_prep;

    // Other operations.
    shim.set_list       = &lua50::jit_set_list;
    shim.create_closure = &lua50::jit_create_closure;

    shim.debug_check = &jit_debug_checkpoint;
shim.debug_enabled = 0;

    return shim;
}
class LuaStackRestore
{
public:
    explicit LuaStackRestore(lua50::lua_State* state) noexcept
        : L_(state), top_(lua50::lua_gettop(state))
    {
    }

    ~LuaStackRestore() noexcept
    {
        lua50::lua_settop(L_, top_);
    }

    LuaStackRestore(const LuaStackRestore&)            = delete;
    LuaStackRestore& operator=(const LuaStackRestore&) = delete;

private:
    lua50::lua_State* L_;
    int               top_;
};
} // namespace
// ============================================================
// Lua50Host
// ============================================================

Lua50Host::Lua50Host(uint32_t threshold, TargetArch arch)
    : L_(lua50::lua_open()), m_jit_threshold(threshold)
{
    m_shim       = make_lua50_runtime_shim();

    assert(m_shim.move && m_shim.load_constant && m_shim.set_boolean && m_shim.set_nil_range &&
           m_shim.get_num && m_shim.set_num && m_shim.get_number_kind && m_shim.get_integer &&
           m_shim.get_float && m_shim.set_integer && m_shim.set_float && m_shim.compare &&
           m_shim.is_truthy && m_shim.get_upvalue && m_shim.set_upvalue && m_shim.close_upvalues &&
           m_shim.get_global && m_shim.set_global && m_shim.get_table && m_shim.set_table &&
           m_shim.new_table && m_shim.self && m_shim.concat && m_shim.call && m_shim.tail_call &&
           m_shim.ret && m_shim.save_pc && m_shim.for_loop && m_shim.tfor_loop &&
           m_shim.tfor_prep && m_shim.set_list && m_shim.create_closure && m_shim.debug_check &&
           "Lua 5.0 RuntimeShim contains null callbacks");

    p_translator = create_translator(LuaVersion::Lua50, m_runtime, arch);

    if (L_)
        register_host(L_, this);
}

Lua50Host::~Lua50Host()
{
    if (L_) {
        // Keep the registry entry during lua_close().
        // Lua GC may call luaF_freeproto_jit during shutdown.
        lua50::lua_close(L_);
        unregister_host(L_, this);
        L_ = nullptr;
    }

    // Release anything remaining after GC cleanup.
    if (p_translator != nullptr) {
        for (const auto& [proto, entry] : m_registry) {
            if (entry.function != nullptr)
                p_translator->release_jit(entry.function);
        }
    }

    m_registry.clear();
}

void* Lua50Host::native_state() noexcept
{
    return L_;
}

Lua50Host* Lua50Host::from_state(lua50::lua_State* state) noexcept
{
    lua50::lua_State* main_state = get_main_state(state);

    if (main_state == nullptr)
        return nullptr;

    const std::uint64_t generation = host_registry_generation().load(std::memory_order_acquire);

    // Fast path: reuse the last lookup.
    if (host_registry_cache.main_state == main_state &&
        host_registry_cache.generation == generation) {
        return host_registry_cache.host;
    }

    // Slow path: perform the registry lookup.
    const auto it = host_registry().find(main_state);

    Lua50Host* host = (it != host_registry().end()) ? it->second : nullptr;

    host_registry_cache.main_state = main_state;
    host_registry_cache.host       = host;
    host_registry_cache.generation = generation;

    return host;
}

LuaVersion Lua50Host::version() const noexcept
{
    return LuaVersion::Lua50;
}

// ============================================================
// Source -> Proto -> BytecodeChunk
// ============================================================

BytecodeChunk Lua50Host::get_bytecode(std::string_view code)
{
    return get_bytecode(code, nullptr);
}

BytecodeChunk Lua50Host::get_bytecode(std::string_view code, std::string* out_error)
{
    if (out_error)
        out_error->clear();

    if (!L_) {
        if (out_error)
            *out_error = "Lua state is null";

        return {};
    }

    LuaStackRestore stack_restore(L_);

    const char* source = code.empty() ? "" : code.data();

    const int status = lua50::luaL_loadbuffer(L_, source, code.size(), "chunk");

    if (status != 0) {
        if (out_error) {
            const char* message = lua50::lua_tostring(L_, -1);

            *out_error = message ? std::string(message, lua50::lua_strlen(L_, -1))
                                 : "Lua failed to compile the source";
        }

        return {};
    }

    // Successful luaL_loadbuffer guarantees a Lua closure.
    lua50::TObject* function = L_->top - 1;

    assert(ttisfunction(function));
    assert(!clvalue(function)->c.isC);

    return get_bytecode(clvalue(function)->l.p, out_error);
}

// ============================================================
// Proto -> BytecodeChunk
// ============================================================
//
// IMPORTANT:
// This overload takes a Proto.
// It does not load source code.
// It does not use string_view.
// It does not call luaL_loadbuffer().
//

BytecodeChunk Lua50Host::get_bytecode(const lua50::Proto* proto, std::string* out_error)
{
    if (out_error)
        out_error->clear();

    if (!proto) {
        if (out_error)
            *out_error = "Cannot extract bytecode from a null Proto";

        return {};
    }

    if (proto->sizecode == 0) {
        if (out_error)
            *out_error = "Proto has no instructions";

        return {};
    }

    BytecodeChunk chunk{};

    chunk.version    = LuaVersion::Lua50;
    chunk.max_stack  = proto->maxstacksize;
    chunk.num_params = proto->numparams;

    // Instructions
    chunk.code.assign(proto->code, proto->code + proto->sizecode);

    // Constants
    chunk.constants.reserve(proto->sizek);

    for (int i = 0; i < proto->sizek; ++i) {
        const lua50::TObject* constant = &proto->k[i];

        if (ttisnil(constant)) {
            chunk.constants.emplace_back(std::monostate{});
        } else if (ttisboolean(constant)) {
            chunk.constants.emplace_back(bvalue(constant) != 0);
        } else if (ttisnumber(constant)) {
            chunk.constants.emplace_back(static_cast<double>(nvalue(constant)));
        } else if (ttisstring(constant)) {
            const lua50::TString* string = tsvalue(constant);

            chunk.constants.emplace_back(std::string(svalue(constant), string->tsv.len));
        } else {
            if (out_error) {
                *out_error = "Unsupported Lua 5.0 constant type at index " + std::to_string(i);
            }

            return {};
        }
    }

    // Child prototype metadata
    chunk.prototype_upvalue_counts.reserve(proto->sizep);

    for (int i = 0; i < proto->sizep; ++i) {
        const lua50::Proto* child = proto->p[i];

        assert(child != nullptr);

        chunk.prototype_upvalue_counts.push_back(child->nups);
    }

    return chunk;
}

// ============================================================
// JIT prototype lifecycle
// ============================================================

void Lua50Host::on_proto_destroy(const lua50::Proto* proto)
{
    invalidate_compiled_function(proto);

    const auto it = m_registry.find(proto);

    if (it == m_registry.end())
        return;

    if (it->second.function != nullptr && p_translator != nullptr) {
        p_translator->release_jit(it->second.function);
    }

    m_registry.erase(it);
}

// ============================================================
// JIT function entry
// ============================================================

CompiledLuaFn Lua50Host::on_function_entry(lua50::lua_State* L, lua50::Proto* proto)
{
    if (L == nullptr || proto == nullptr || p_translator == nullptr) {
        return nullptr;
    }

    if (CompiledLuaFn cached = find_cached_compiled_function(proto))
        return cached;

    JitEntry& entry = m_registry[proto];

    if (entry.function != nullptr) {
        cache_compiled_function(proto, entry.function);
        return entry.function;
    }

    // Already attempted and failed.
    if (entry.compilation_attempted)
        return nullptr;

    // Increment entry count.
    if (entry.call_count < std::numeric_limits<uint32_t>::max())
        ++entry.call_count;

    // Wait until threshold is reached.
    if (entry.call_count < m_jit_threshold)
        return nullptr;

    // Only attempt compilation once.
    entry.compilation_attempted = true;

    std::string error;

    BytecodeChunk chunk = get_bytecode(proto, &error);

    if (chunk.code.empty())
        return nullptr;

   entry.function = p_translator->compile_jit(chunk, &error);

    if (entry.function == nullptr) {
        m_last_jit_error = error.empty() ? "JIT compilation returned nullptr." : error;

        return nullptr;
    }

    ++m_jit_compilation_count;
    m_last_jit_error.clear();

    cache_compiled_function(proto, entry.function);

    return entry.function;
}

CompiledLuaFn Lua50Host::find_compiled_function(const lua50::Proto* proto) noexcept
{
    if (proto == nullptr)
        return nullptr;

    // Fast path: frequently used compiled prototypes.
    if (CompiledLuaFn cached = find_cached_compiled_function(proto))
        return cached;

    // Slow path: registry lookup.
    const auto it = m_registry.find(proto);

    if (it == m_registry.end())
        return nullptr;

    CompiledLuaFn function = it->second.function;

    if (function != nullptr)
        cache_compiled_function(proto, function);

    return function;
}

CompiledLuaFn Lua50Host::find_cached_compiled_function(const lua50::Proto* proto) noexcept
{
    if (proto == nullptr)
        return nullptr;

    for (CompiledFunctionCacheEntry& entry : m_compiled_function_cache) {
        if (entry.proto != proto)
            continue;

        if (entry.usage_count != UINT64_MAX)
            ++entry.usage_count;

        return entry.function;
    }

    return nullptr;
}

void Lua50Host::cache_compiled_function(const lua50::Proto* proto, CompiledLuaFn function) noexcept
{
    if (proto == nullptr || function == nullptr)
        return;

    CompiledFunctionCacheEntry* victim = nullptr;

    for (CompiledFunctionCacheEntry& entry : m_compiled_function_cache) {
        if (entry.proto == proto) {
            entry.function = function;

            if (entry.usage_count != UINT64_MAX)
                ++entry.usage_count;

            return;
        }

        // Prefer an unused entry.
        if (entry.proto == nullptr) {
            victim = &entry;
            break;
        }

        if (victim == nullptr || entry.usage_count < victim->usage_count) {
            victim = &entry;
        }
    }

    if (victim != nullptr) {
        victim->proto       = proto;
        victim->function    = function;
        victim->usage_count = 1;
    }
}

void Lua50Host::invalidate_compiled_function(const lua50::Proto* proto) noexcept
{
    for (CompiledFunctionCacheEntry& entry : m_compiled_function_cache) {
        if (entry.proto == proto) {
            entry = {};
            return;
        }
    }
}

std::size_t Lua50Host::jit_compilation_count() const noexcept
{
    return m_jit_compilation_count;
}

const std::string& Lua50Host::last_jit_error() const noexcept
{
    return m_last_jit_error;
}

void Lua50Host::set_debug_instruction_callback(DebugInstructionCallback callback)
{
    std::lock_guard<std::mutex> lock(m_debug_callback_mutex);

    m_debug_instruction_callback = std::move(callback);
    m_shim.debug_enabled         = m_debug_instruction_callback ? std::uint8_t{1} : std::uint8_t{0};
}

bool Lua50Host::debug_instruction_callback_enabled() const noexcept
{
    return m_shim.debug_enabled != 0;
}

void Lua50Host::dispatch_debug_instruction(lua50::lua_State* state, int pc)
{
    DebugInstructionCallback callback;

    {
        std::lock_guard<std::mutex> lock(m_debug_callback_mutex);
        callback = m_debug_instruction_callback;
    }

    if (callback)
        callback(state, pc);
}

} // namespace polylua

// ============================================================
// Modified Lua 5.0 VM
// ============================================================

namespace polylua::lua50 {

StkId luaV_execute(lua_State* L)
{
    LClosure*          cl;
    TObject*           k;
    const Instruction* pc;

    polylua::Lua50Host* host = nullptr;

    // True only when entering a new Lua function.
    int entering_new_function = 0;

callentry:

    entering_new_function = 1;

    L->ci->u.l.pc = &pc;

    if (L->hookmask & LUA_MASKCALL)
        luaD_callhook(L, LUA_HOOKCALL, -1);

    goto frameentry;

retentry:

    entering_new_function = 0;

frameentry:

    L->ci->u.l.pc = &pc;

    lua_assert(L->ci->state == CI_SAVEDPC || L->ci->state == (CI_SAVEDPC | CI_CALLING));

    // Activate frame.
    L->ci->state = CI_HASFRAME;

    pc = L->ci->u.l.savedpc;

    cl = &clvalue(L->base - 1)->l;

    k = cl->p->k;

    // ========================================================
    // JIT DISPATCH
    // ========================================================

    host = polylua::Lua50Host::from_state(L);

    if (entering_new_function && pc == cl->p->code) {

        if (host != nullptr) {
            polylua::CompiledLuaFn compiled = host->on_function_entry(L, cl->p);

            if (compiled != nullptr) {
                const RuntimeShim& shim = host->runtime_shim();

                StkId first_result = static_cast<StkId>(compiled(static_cast<void*>(L),
                                                                 static_cast<const void*>(&shim),
                                                                 static_cast<void*>(L->ci)));

                if (first_result == nullptr) {
                    if ((L->ci->state & CI_YIELD) != 0)
                        return nullptr;

                    luaG_runerror(L, "JIT function returned a null result pointer");
                    return nullptr;
                }

                // Determine who owns completion of the call.
                CallInfo* caller = L->ci - 1;

                if (!(caller->state & CI_CALLING)) {
                    // Called by luaD_call, a C function,
                    // or another call path without an interpreted
                    // Lua OP_CALL waiting to resume.
                    return first_result;
                }

                // An interpreted OP_CALL was waiting for this result.
                lua_assert(caller->u.l.savedpc != nullptr);

                lua_assert(GET_OPCODE(*(caller->u.l.savedpc - 1)) == OP_CALL);

                const int nresults = GETARG_C(*(caller->u.l.savedpc - 1)) - 1;

                luaD_poscall(L, nresults, first_result);

                if (nresults >= 0)
                    L->top = L->ci->top;

                // Resume the interpreted caller.
                goto retentry;
            }
        }
    }

    // ========================================================
    // ORIGINAL INTERPRETER FALLBACK
    // ========================================================
    //
    // Do NOT initialize CI, pc, cl, or k again here.
    // frameentry already did this.
    //

    for (;;) {
        const Instruction i = *pc++;

        StkId base;
        StkId ra;

        if ((L->hookmask & (LUA_MASKLINE | LUA_MASKCOUNT)) &&
    (--L->hookcount == 0 || (L->hookmask & LUA_MASKLINE)))
{
    traceexec(L);

    if (L->ci->state & CI_YIELD)
    {
        L->ci->u.l.savedpc = pc - 1;
        L->ci->state = CI_YIELD | CI_SAVEDPC;

        return nullptr;
    }
}

// Debugger instrumentation is independent of Lua's own hook mask.
// The debugger must still receive checkpoints when the script has not
// installed debug.sethook().
if (host != nullptr && host->debug_instruction_callback_enabled())
{
    const int current_pc =
        static_cast<int>((pc - 1) - cl->p->code);

    host->dispatch_debug_instruction(L, current_pc);
}

        // Several calls may realloc the stack and invalidate ra.
        base = L->base;
        ra   = RA(i);

        lua_assert(L->ci->state & CI_HASFRAME);
        lua_assert(base == L->ci->base);

        lua_assert(L->top <= L->stack + L->stacksize && L->top >= base);

        lua_assert(L->top == L->ci->top || GET_OPCODE(i) == OP_CALL ||
                   GET_OPCODE(i) == OP_TAILCALL || GET_OPCODE(i) == OP_RETURN ||
                   GET_OPCODE(i) == OP_SETLISTO);

        switch (GET_OPCODE(i)) {
            // ----------------------------------------------------
            // MOVE
            // ----------------------------------------------------

        case OP_MOVE: {
            setobjs2s(ra, RB(i));
            break;
        }

            // ----------------------------------------------------
            // LOADK
            // ----------------------------------------------------

        case OP_LOADK: {
            setobj2s(ra, KBx(i));
            break;
        }

            // ----------------------------------------------------
            // LOADBOOL
            // ----------------------------------------------------

        case OP_LOADBOOL: {
            setbvalue(ra, GETARG_B(i));

            if (GETARG_C(i))
                pc++;

            break;
        }

            // ----------------------------------------------------
            // LOADNIL
            // ----------------------------------------------------

        case OP_LOADNIL: {
            TObject* rb = RB(i);

            do {
                setnilvalue(rb--);
            } while (rb >= ra);

            break;
        }

            // ----------------------------------------------------
            // GETUPVAL
            // ----------------------------------------------------

        case OP_GETUPVAL: {
            int b = GETARG_B(i);

            setobj2s(ra, cl->upvals[b]->v);

            break;
        }

            // ----------------------------------------------------
            // GETGLOBAL
            // ----------------------------------------------------

        case OP_GETGLOBAL: {
            TObject*       rb = KBx(i);
            const TObject* v;

            lua_assert(ttisstring(rb) && ttistable(&cl->g));

            v = luaH_getstr(hvalue(&cl->g), tsvalue(rb));

            if (!ttisnil(v)) {
                setobj2s(ra, v);
            } else {
                setobj2s(XRA(i), luaV_index(L, &cl->g, rb, 0));
            }

            break;
        }

            // ----------------------------------------------------
            // GETTABLE
            // ----------------------------------------------------

        case OP_GETTABLE: {
            StkId    rb = RB(i);
            TObject* rc = RKC(i);

            if (ttistable(rb)) {
                const TObject* v = luaH_get(hvalue(rb), rc);

                if (!ttisnil(v)) {
                    setobj2s(ra, v);
                } else {
                    setobj2s(XRA(i), luaV_index(L, rb, rc, 0));
                }
            } else {
                setobj2s(XRA(i), luaV_getnotable(L, rb, rc, 0));
            }

            break;
        }

            // ----------------------------------------------------
            // SETGLOBAL
            // ----------------------------------------------------

        case OP_SETGLOBAL: {
            lua_assert(ttisstring(KBx(i)) && ttistable(&cl->g));

            luaV_settable(L, &cl->g, KBx(i), ra);

            break;
        }

            // ----------------------------------------------------
            // SETUPVAL
            // ----------------------------------------------------

        case OP_SETUPVAL: {
            int b = GETARG_B(i);

            setobj(cl->upvals[b]->v, ra);

            break;
        }

            // ----------------------------------------------------
            // SETTABLE
            // ----------------------------------------------------

        case OP_SETTABLE: {
            luaV_settable(L, ra, RKB(i), RKC(i));

            break;
        }

            // ----------------------------------------------------
            // NEWTABLE
            // ----------------------------------------------------

        case OP_NEWTABLE: {
            int b = GETARG_B(i);

            b = fb2int(b);

            sethvalue(ra, luaH_new(L, b, GETARG_C(i)));

            luaC_checkGC(L);

            break;
        }

            // ----------------------------------------------------
            // SELF
            // ----------------------------------------------------

        case OP_SELF: {
            StkId    rb = RB(i);
            TObject* rc = RKC(i);

            runtime_check(L, ttisstring(rc));

            setobjs2s(ra + 1, rb);

            if (ttistable(rb)) {
                const TObject* v = luaH_getstr(hvalue(rb), tsvalue(rc));

                if (!ttisnil(v)) {
                    setobj2s(ra, v);
                } else {
                    setobj2s(XRA(i), luaV_index(L, rb, rc, 0));
                }
            } else {
                setobj2s(XRA(i), luaV_getnotable(L, rb, rc, 0));
            }

            break;
        }

            // ----------------------------------------------------
            // ADD
            // ----------------------------------------------------

        case OP_ADD: {
            TObject* rb = RKB(i);
            TObject* rc = RKC(i);

            if (ttisnumber(rb) && ttisnumber(rc)) {
                setnvalue(ra, nvalue(rb) + nvalue(rc));
            } else {
                Arith(L, ra, rb, rc, TM_ADD);
            }

            break;
        }

            // ----------------------------------------------------
            // SUB
            // ----------------------------------------------------

        case OP_SUB: {
            TObject* rb = RKB(i);
            TObject* rc = RKC(i);

            if (ttisnumber(rb) && ttisnumber(rc)) {
                setnvalue(ra, nvalue(rb) - nvalue(rc));
            } else {
                Arith(L, ra, rb, rc, TM_SUB);
            }

            break;
        }

            // ----------------------------------------------------
            // MUL
            // ----------------------------------------------------

        case OP_MUL: {
            TObject* rb = RKB(i);
            TObject* rc = RKC(i);

            if (ttisnumber(rb) && ttisnumber(rc)) {
                setnvalue(ra, nvalue(rb) * nvalue(rc));
            } else {
                Arith(L, ra, rb, rc, TM_MUL);
            }

            break;
        }

            // ----------------------------------------------------
            // DIV
            // ----------------------------------------------------

        case OP_DIV: {
            TObject* rb = RKB(i);
            TObject* rc = RKC(i);

            if (ttisnumber(rb) && ttisnumber(rc)) {
                setnvalue(ra, nvalue(rb) / nvalue(rc));
            } else {
                Arith(L, ra, rb, rc, TM_DIV);
            }

            break;
        }

            // ----------------------------------------------------
            // POW
            // ----------------------------------------------------

        case OP_POW: {
            Arith(L, ra, RKB(i), RKC(i), TM_POW);

            break;
        }

            // ----------------------------------------------------
            // UNM
            // ----------------------------------------------------

        case OP_UNM: {
            const TObject* rb = RB(i);
            TObject        temp;

            if (tonumber(rb, &temp)) {
                setnvalue(ra, -nvalue(&temp));
            } else {
                setnilvalue(&temp);

                if (!call_binTM(L, RB(i), &temp, ra, TM_UNM)) {
                    luaG_aritherror(L, RB(i), &temp);
                }
            }

            break;
        }

            // ----------------------------------------------------
            // NOT
            // ----------------------------------------------------

        case OP_NOT: {
            int res = l_isfalse(RB(i));

            setbvalue(ra, res);

            break;
        }

            // ----------------------------------------------------
            // CONCAT
            // ----------------------------------------------------

        case OP_CONCAT: {
            int b = GETARG_B(i);
            int c = GETARG_C(i);

            luaV_concat(L, c - b + 1, c);

            // luaV_concat may change the stack.
            base = L->base;

            setobjs2s(RA(i), base + b);

            luaC_checkGC(L);

            break;
        }

            // ----------------------------------------------------
            // JMP
            // ----------------------------------------------------

        case OP_JMP: {
            dojump(pc, GETARG_sBx(i));

            break;
        }

            // ----------------------------------------------------
            // EQ
            // ----------------------------------------------------

        case OP_EQ: {
            if (equalobj(L, RKB(i), RKC(i)) != GETARG_A(i)) {
                pc++;
            } else {
                dojump(pc, GETARG_sBx(*pc) + 1);
            }

            break;
        }

            // ----------------------------------------------------
            // LT
            // ----------------------------------------------------

        case OP_LT: {
            if (luaV_lessthan(L, RKB(i), RKC(i)) != GETARG_A(i)) {
                pc++;
            } else {
                dojump(pc, GETARG_sBx(*pc) + 1);
            }

            break;
        }

            // ----------------------------------------------------
            // LE
            // ----------------------------------------------------

        case OP_LE: {
            if (luaV_lessequal(L, RKB(i), RKC(i)) != GETARG_A(i)) {
                pc++;
            } else {
                dojump(pc, GETARG_sBx(*pc) + 1);
            }

            break;
        }

            // ----------------------------------------------------
            // TEST
            // ----------------------------------------------------

        case OP_TEST: {
            TObject* rb = RB(i);

            if (l_isfalse(rb) == GETARG_C(i)) {
                pc++;
            } else {
                setobjs2s(ra, rb);

                dojump(pc, GETARG_sBx(*pc) + 1);
            }

            break;
        }

            // ----------------------------------------------------
            // CALL / TAILCALL
            // ----------------------------------------------------

        case OP_CALL:
        case OP_TAILCALL: {
            StkId firstResult;

            int b = GETARG_B(i);
            int nresults;

            if (b != 0)
                L->top = ra + b;

            nresults = GETARG_C(i) - 1;

            firstResult = luaD_precall(L, ra);

            if (firstResult) {
                // C function.
                if (firstResult > L->top) {
                    lua_assert(L->ci->state == (CI_C | CI_YIELD));

                    (L->ci - 1)->u.l.savedpc = pc;
                    (L->ci - 1)->state       = CI_SAVEDPC;

                    return nullptr;
                }

                luaD_poscall(L, nresults, firstResult);

                if (nresults >= 0)
                    L->top = L->ci->top;
            } else {
                // Lua function.
                if (GET_OPCODE(i) == OP_CALL) {
                    // Normal call.
                    (L->ci - 1)->u.l.savedpc = pc;

                    (L->ci - 1)->state = (CI_SAVEDPC | CI_CALLING);
                } else {
                    // Original Lua tail-call frame replacement.
                    int aux;

                    base = (L->ci - 1)->base;
                    ra   = RA(i);

                    if (L->openupval)
                        luaF_close(L, base);

                    for (aux = 0; ra + aux < L->top; aux++) {
                        setobjs2s(base + aux - 1, ra + aux);
                    }

                    (L->ci - 1)->top = L->top = base + aux;

                    lua_assert(L->ci->state & CI_SAVEDPC);

                    (L->ci - 1)->u.l.savedpc = L->ci->u.l.savedpc;

                    (L->ci - 1)->u.l.tailcalls++;

                    (L->ci - 1)->state = CI_SAVEDPC;

                    L->ci--;

                    L->base = L->ci->base;
                }

                goto callentry;
            }

            break;
        }

            // ----------------------------------------------------
            // RETURN
            // ----------------------------------------------------

        case OP_RETURN: {
            CallInfo* ci = L->ci - 1;

            int b = GETARG_B(i);

            if (b != 0)
                L->top = ra + b - 1;

            lua_assert(L->ci->state & CI_HASFRAME);

            if (L->openupval)
                luaF_close(L, base);

            L->ci->state       = CI_SAVEDPC;
            L->ci->u.l.savedpc = pc;

            // Was the previous function running here?
            if (!(ci->state & CI_CALLING)) {
                lua_assert((ci->state & CI_C) || ci->u.l.pc != &pc);

                return ra;
            } else {
                int nresults;

                lua_assert(ci->u.l.pc == &pc && ttisfunction(ci->base - 1) &&
                           (ci->state & CI_SAVEDPC));

                lua_assert(GET_OPCODE(*(ci->u.l.savedpc - 1)) == OP_CALL);

                nresults = GETARG_C(*(ci->u.l.savedpc - 1)) - 1;

                luaD_poscall(L, nresults, ra);

                if (nresults >= 0)
                    L->top = L->ci->top;

                goto retentry;
            }
        }

            // ----------------------------------------------------
            // FORLOOP
            // ----------------------------------------------------

        case OP_FORLOOP: {
            lua_Number step;
            lua_Number idx;
            lua_Number limit;

            const TObject* plimit = ra + 1;
            const TObject* pstep  = ra + 2;

            if (!ttisnumber(ra))
                luaG_runerror(L, "`for' initial value must be a number");

            if (!tonumber(plimit, ra + 1))
                luaG_runerror(L, "`for' limit must be a number");

            if (!tonumber(pstep, ra + 2))
                luaG_runerror(L, "`for' step must be a number");

            step  = nvalue(pstep);
            idx   = nvalue(ra) + step;
            limit = nvalue(plimit);

            if (step > 0 ? idx <= limit : idx >= limit) {
                dojump(pc, GETARG_sBx(i));

                chgnvalue(ra, idx);
            }

            break;
        }

            // ----------------------------------------------------
            // TFORLOOP
            // ----------------------------------------------------

        case OP_TFORLOOP: {
            int nvar = GETARG_C(i) + 1;

            StkId cb = ra + nvar + 2;

            setobjs2s(cb, ra);
            setobjs2s(cb + 1, ra + 1);
            setobjs2s(cb + 2, ra + 2);

            L->top = cb + 3;

            luaD_call(L, cb, nvar);

            L->top = L->ci->top;

            ra = XRA(i) + 2;
            cb = ra + nvar;

            do {
                nvar--;

                setobjs2s(ra + nvar, cb + nvar);
            } while (nvar > 0);

            if (ttisnil(ra)) {
                pc++;
            } else {
                dojump(pc, GETARG_sBx(*pc) + 1);
            }

            break;
        }

            // ----------------------------------------------------
            // TFORPREP
            // ----------------------------------------------------

        case OP_TFORPREP: {
            if (ttistable(ra)) {
                setobjs2s(ra + 1, ra);

                setobj2s(ra, luaH_getstr(hvalue(gt(L)), luaS_new(L, "next")));
            }

            dojump(pc, GETARG_sBx(i));

            break;
        }

            // ----------------------------------------------------
            // SETLIST / SETLISTO
            // ----------------------------------------------------

        case OP_SETLIST:
        case OP_SETLISTO: {
            int    bc;
            int    n;
            Table* h;

            runtime_check(L, ttistable(ra));

            h = hvalue(ra);

            bc = GETARG_Bx(i);

            if (GET_OPCODE(i) == OP_SETLIST) {
                n = (bc & (LFIELDS_PER_FLUSH - 1)) + 1;
            } else {
                n = L->top - ra - 1;

                L->top = L->ci->top;
            }

            bc &= ~(LFIELDS_PER_FLUSH - 1);

            for (; n > 0; n--) {
                setobj2t(luaH_setnum(L, h, bc + n), ra + n);
            }

            break;
        }

            // ----------------------------------------------------
            // CLOSE
            // ----------------------------------------------------

        case OP_CLOSE: {
            luaF_close(L, ra);

            break;
        }

            // ----------------------------------------------------
            // CLOSURE
            // ----------------------------------------------------

        case OP_CLOSURE: {
            Proto*   p;
            Closure* ncl;

            int nup;
            int j;

            p = cl->p->p[GETARG_Bx(i)];

            nup = p->nups;

            ncl = luaF_newLclosure(L, nup, &cl->g);

            ncl->l.p = p;

            for (j = 0; j < nup; j++, pc++) {
                if (GET_OPCODE(*pc) == OP_GETUPVAL) {
                    ncl->l.upvals[j] = cl->upvals[GETARG_B(*pc)];
                } else {
                    lua_assert(GET_OPCODE(*pc) == OP_MOVE);

                    ncl->l.upvals[j] = luaF_findupval(L, base + GETARG_B(*pc));
                }
            }

            setclvalue(ra, ncl);

            luaC_checkGC(L);

            break;
        }

        } // switch
    } // for
}

} // namespace polylua::lua50