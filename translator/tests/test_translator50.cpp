#include <asmjit/core.h>
#include <catch2/catch_test_macros.hpp>
#include <core/lua50.hpp>
#include <core/polylua.hpp>
#include <translator/translator_base.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace polylua {
namespace {

enum class TestValueKind : std::uint8_t
{
    Nil,
    Boolean,
    Number
};

struct TranslatorFixture
{
    // Declaration order matters.
    // Runtime must outlive translator.
    asmjit::JitRuntime runtime;

    std::unique_ptr<IBytecodeTranslator> translator;

    TranslatorFixture() : translator(create_translator(LuaVersion::Lua50, runtime, TargetArch::X64))
    {
        REQUIRE(translator != nullptr);
    }
};

struct TestValue
{
    TestValueKind kind    = TestValueKind::Nil;
    bool          boolean = false;
    double        number  = 0.0;
};

TestValue make_nil()
{
    return {};
}

TestValue make_boolean(bool value)
{
    TestValue result{};
    result.kind    = TestValueKind::Boolean;
    result.boolean = value;
    return result;
}

TestValue make_number(double value)
{
    TestValue result{};
    result.kind   = TestValueKind::Number;
    result.number = value;
    return result;
}

struct TestFrame
{
    std::array<TestValue, 16> registers{};
    std::array<TestValue, 16> upvalues{};
    std::array<TestValue, 16> constants{};

    int save_pc_count = 0;
    int last_saved_pc = -1;

    int close_count      = 0;
    int last_closed_from = -1;

    int call_count        = 0;
    int last_call_base    = -1;
    int last_call_b       = -1;
    int last_call_c       = -1;
    int last_call_next_pc = -1;

    int tail_call_count        = 0;
    int last_tail_call_base    = -1;
    int last_tail_call_b       = -1;
    int last_tail_call_c       = -1;
    int last_tail_call_next_pc = -1;

    int return_count        = 0;
    int last_return_first   = -1;
    int last_return_count   = -1;
    int last_return_next_pc = -1;

    bool for_loop_result    = false;
    int  for_loop_count     = 0;
    int  last_for_loop_base = -1;

    int tfor_prep_count     = 0;
    int last_tfor_prep_base = -1;

    bool tfor_loop_result    = false;
    int  tfor_loop_count     = 0;
    int  last_tfor_loop_base = -1;
    int  last_tfor_loop_c    = -1;

    int set_list_count      = 0;
    int last_set_list_table = -1;
    int last_set_list_bx    = -1;
    int last_set_list_open  = -1;

    int get_global_count         = 0;
    int last_get_global_dst      = -1;
    int last_get_global_constant = -1;

    int set_global_count         = 0;
    int last_set_global_src      = -1;
    int last_set_global_constant = -1;

    int                get_table_count          = 0;
    int                last_get_table_dst       = -1;
    int                last_get_table_reg       = -1;
    RuntimeOperandKind last_get_table_key_kind  = RuntimeOperandKind::Invalid;
    std::uint32_t      last_get_table_key_index = 0;

    int                set_table_count            = 0;
    int                last_set_table_reg         = -1;
    RuntimeOperandKind last_set_table_key_kind    = RuntimeOperandKind::Invalid;
    std::uint32_t      last_set_table_key_index   = 0;
    RuntimeOperandKind last_set_table_value_kind  = RuntimeOperandKind::Invalid;
    std::uint32_t      last_set_table_value_index = 0;

    int new_table_count           = 0;
    int last_new_table_dst        = -1;
    int last_new_table_array_hint = -1;
    int last_new_table_hash_hint  = -1;

    int                self_count           = 0;
    int                last_self_dst        = -1;
    int                last_self_object_reg = -1;
    RuntimeOperandKind last_self_key_kind   = RuntimeOperandKind::Invalid;
    std::uint32_t      last_self_key_index  = 0;

    int concat_count      = 0;
    int last_concat_dst   = -1;
    int last_concat_first = -1;
    int last_concat_last  = -1;

    int                compare_count         = 0;
    int                compare_result        = 0;
    RuntimeCompareOp   last_compare_op       = RuntimeCompareOp::Equal;
    RuntimeOperandKind last_compare_lhs_kind = RuntimeOperandKind::Invalid;
    std::uint32_t      last_compare_lhs      = 0;
    RuntimeOperandKind last_compare_rhs_kind = RuntimeOperandKind::Invalid;
    std::uint32_t      last_compare_rhs      = 0;

    int create_closure_count          = 0;
    int last_create_closure_dst       = -1;
    int last_create_closure_prototype = -1;
    int last_create_closure_pc        = -1;
};

TestFrame& get_frame(void* frame)
{
    if (frame == nullptr)
        std::abort();

    return *static_cast<TestFrame*>(frame);
}

TestValue& get_register(TestFrame& frame, int reg)
{
    if (reg < 0 || reg >= static_cast<int>(frame.registers.size()))
        std::abort();

    return frame.registers[static_cast<std::size_t>(reg)];
}

void test_move(void*, void* frame, int dst, int src)
{
    TestFrame& test_frame         = get_frame(frame);
    get_register(test_frame, dst) = get_register(test_frame, src);
}

void test_load_constant(void*, void* frame, int dst, int constant_index)
{
    TestFrame& test_frame = get_frame(frame);

    if (constant_index < 0 || constant_index >= static_cast<int>(test_frame.constants.size()))
        std::abort();

    get_register(test_frame, dst) = test_frame.constants[static_cast<std::size_t>(constant_index)];
}

void test_set_boolean(void*, void* frame, int reg, int value)
{
    get_register(get_frame(frame), reg) = make_boolean(value != 0);
}

void test_set_nil_range(void*, void* frame, int first, int last)
{
    TestFrame& test_frame = get_frame(frame);

    if (first < 0 || last < first || last >= static_cast<int>(test_frame.registers.size()))
        std::abort();

    for (int reg = first; reg <= last; ++reg)
        get_register(test_frame, reg) = make_nil();
}

double test_get_num(void*, void* frame, int reg)
{
    const TestValue& value = get_register(get_frame(frame), reg);

    if (value.kind != TestValueKind::Number)
        std::abort();

    return value.number;
}

void test_set_num(void*, void* frame, int reg, double value)
{
    get_register(get_frame(frame), reg) = make_number(value);
}

void test_get_upvalue(void*, void* frame, int dst, int upvalue_index)
{
    TestFrame& test_frame = get_frame(frame);

    if (upvalue_index < 0 || upvalue_index >= static_cast<int>(test_frame.upvalues.size()))
        std::abort();

    get_register(test_frame, dst) = test_frame.upvalues[static_cast<std::size_t>(upvalue_index)];
}

void test_set_upvalue(void*, void* frame, int src, int upvalue_index)
{
    TestFrame& test_frame = get_frame(frame);

    if (upvalue_index < 0 || upvalue_index >= static_cast<int>(test_frame.upvalues.size()))
        std::abort();

    test_frame.upvalues[static_cast<std::size_t>(upvalue_index)] = get_register(test_frame, src);
}

void test_close_upvalues(void*, void* frame, int first_reg)
{
    TestFrame& test_frame = get_frame(frame);
    ++test_frame.close_count;
    test_frame.last_closed_from = first_reg;
}

int test_is_truthy(void*, void* frame, int reg)
{
    const TestValue& value = get_register(get_frame(frame), reg);

    switch (value.kind) {
    case TestValueKind::Nil:
        return 0;
    case TestValueKind::Boolean:
        return value.boolean ? 1 : 0;
    case TestValueKind::Number:
        // Lua treats numeric zero as truthy.
        return 1;
    }

    return 0;
}

int test_call(void*, void* frame, int base, int b, int c, int next_pc)
{
    TestFrame& test_frame = get_frame(frame);
    ++test_frame.call_count;
    test_frame.last_call_base    = base;
    test_frame.last_call_b       = b;
    test_frame.last_call_c       = c;
    test_frame.last_call_next_pc = next_pc;

    // Test double for a call that places one numeric result at R(A).
    get_register(test_frame, base) = make_number(123.0);
    return 0;
}

void* test_tail_call(void*, void* frame, int base, int b, int c, int next_pc)
{
    TestFrame& test_frame = get_frame(frame);
    ++test_frame.tail_call_count;
    test_frame.last_tail_call_base    = base;
    test_frame.last_tail_call_b       = b;
    test_frame.last_tail_call_c       = c;
    test_frame.last_tail_call_next_pc = next_pc;

    get_register(test_frame, base) = make_number(456.0);
    return static_cast<void*>(&test_frame.registers[static_cast<std::size_t>(base)]);
}

void* test_return(void*, void* frame, int first_reg, int nresults, int next_pc)
{
    TestFrame& test_frame = get_frame(frame);
    ++test_frame.return_count;
    test_frame.last_return_first   = first_reg;
    test_frame.last_return_count   = nresults;
    test_frame.last_return_next_pc = next_pc;

    return static_cast<void*>(&test_frame.registers[static_cast<std::size_t>(first_reg)]);
}

int test_for_loop(void*, void* frame, int base)
{
    TestFrame& test_frame = get_frame(frame);
    ++test_frame.for_loop_count;
    test_frame.last_for_loop_base = base;
    return test_frame.for_loop_result ? 1 : 0;
}

int test_tfor_loop(void*, void* frame, int base, int c)
{
    TestFrame& test_frame = get_frame(frame);
    ++test_frame.tfor_loop_count;
    test_frame.last_tfor_loop_base = base;
    test_frame.last_tfor_loop_c    = c;
    return test_frame.tfor_loop_result ? 1 : 0;
}

int test_tfor_prep(void*, void* frame, int base)
{
    TestFrame& test_frame = get_frame(frame);
    ++test_frame.tfor_prep_count;
    test_frame.last_tfor_prep_base = base;
    return 1;
}

void test_set_list(void*, void* frame, int table_reg, int bx, int open)
{
    TestFrame& test_frame = get_frame(frame);
    ++test_frame.set_list_count;
    test_frame.last_set_list_table = table_reg;
    test_frame.last_set_list_bx    = bx;
    test_frame.last_set_list_open  = open;
}

void test_get_global(void*, void* frame, int dst, int constant_index)
{
    TestFrame& test_frame = get_frame(frame);
    ++test_frame.get_global_count;
    test_frame.last_get_global_dst      = dst;
    test_frame.last_get_global_constant = constant_index;
    get_register(test_frame, dst)       = make_number(100.0 + constant_index);
}

void test_set_global(void*, void* frame, int src, int constant_index)
{
    TestFrame& test_frame = get_frame(frame);
    ++test_frame.set_global_count;
    test_frame.last_set_global_src      = src;
    test_frame.last_set_global_constant = constant_index;
}

void test_get_table(void*, void* frame, int dst, int table_reg, RuntimeOperandKind key_kind,
                    std::uint32_t key_index)
{
    TestFrame& test_frame = get_frame(frame);
    ++test_frame.get_table_count;
    test_frame.last_get_table_dst       = dst;
    test_frame.last_get_table_reg       = table_reg;
    test_frame.last_get_table_key_kind  = key_kind;
    test_frame.last_get_table_key_index = key_index;
    get_register(test_frame, dst)       = make_number(200.0);
}

void test_set_table(void*, void* frame, int table_reg, RuntimeOperandKind key_kind,
                    std::uint32_t key_index, RuntimeOperandKind value_kind,
                    std::uint32_t value_index)
{
    TestFrame& test_frame = get_frame(frame);
    ++test_frame.set_table_count;
    test_frame.last_set_table_reg         = table_reg;
    test_frame.last_set_table_key_kind    = key_kind;
    test_frame.last_set_table_key_index   = key_index;
    test_frame.last_set_table_value_kind  = value_kind;
    test_frame.last_set_table_value_index = value_index;
}

void test_new_table(void*, void* frame, int dst, int array_size_hint, int hash_size_hint)
{
    TestFrame& test_frame = get_frame(frame);
    ++test_frame.new_table_count;
    test_frame.last_new_table_dst        = dst;
    test_frame.last_new_table_array_hint = array_size_hint;
    test_frame.last_new_table_hash_hint  = hash_size_hint;
    get_register(test_frame, dst)        = make_number(300.0);
}

void test_self(void*, void* frame, int dst, int object_reg, RuntimeOperandKind key_kind,
               std::uint32_t key_index)
{
    TestFrame& test_frame = get_frame(frame);
    ++test_frame.self_count;
    test_frame.last_self_dst        = dst;
    test_frame.last_self_object_reg = object_reg;
    test_frame.last_self_key_kind   = key_kind;
    test_frame.last_self_key_index  = key_index;

    get_register(test_frame, dst + 1) = get_register(test_frame, object_reg);
    get_register(test_frame, dst)     = make_number(400.0);
}

void test_concat(void*, void* frame, int dst, int first_reg, int last_reg)
{
    TestFrame& test_frame = get_frame(frame);
    ++test_frame.concat_count;
    test_frame.last_concat_dst    = dst;
    test_frame.last_concat_first  = first_reg;
    test_frame.last_concat_last   = last_reg;
    get_register(test_frame, dst) = make_number(500.0);
}

int test_compare(void*, void* frame, RuntimeCompareOp op, RuntimeOperandKind lhs_kind,
                 std::uint32_t lhs, RuntimeOperandKind rhs_kind, std::uint32_t rhs)
{
    TestFrame& test_frame = get_frame(frame);
    ++test_frame.compare_count;
    test_frame.last_compare_op       = op;
    test_frame.last_compare_lhs_kind = lhs_kind;
    test_frame.last_compare_lhs      = lhs;
    test_frame.last_compare_rhs_kind = rhs_kind;
    test_frame.last_compare_rhs      = rhs;
    return test_frame.compare_result;
}

void test_create_closure(void*, void* frame, int dst, int prototype_index, int pc)
{
    TestFrame& test_frame = get_frame(frame);
    ++test_frame.create_closure_count;
    test_frame.last_create_closure_dst       = dst;
    test_frame.last_create_closure_prototype = prototype_index;
    test_frame.last_create_closure_pc        = pc;
    get_register(test_frame, dst)            = make_number(600.0);
}
void test_save_pc(void*, void* frame, int next_pc)
{
    TestFrame& test_frame = get_frame(frame);

    ++test_frame.save_pc_count;
    test_frame.last_saved_pc = next_pc;
}
RuntimeShim make_test_shim()
{
    RuntimeShim shim{};
    shim.move           = &test_move;
    shim.load_constant  = &test_load_constant;
    shim.set_boolean    = &test_set_boolean;
    shim.set_nil_range  = &test_set_nil_range;
    shim.get_num        = &test_get_num;
    shim.set_num        = &test_set_num;
    shim.is_truthy      = &test_is_truthy;
    shim.get_upvalue    = &test_get_upvalue;
    shim.set_upvalue    = &test_set_upvalue;
    shim.close_upvalues = &test_close_upvalues;
    shim.call           = &test_call;
    shim.tail_call      = &test_tail_call;
    shim.ret            = &test_return;
    shim.for_loop       = &test_for_loop;
    shim.tfor_loop      = &test_tfor_loop;
    shim.tfor_prep      = &test_tfor_prep;
    shim.set_list       = &test_set_list;
    shim.get_global     = &test_get_global;
    shim.set_global     = &test_set_global;
    shim.get_table      = &test_get_table;
    shim.set_table      = &test_set_table;
    shim.new_table      = &test_new_table;
    shim.self           = &test_self;
    shim.concat         = &test_concat;
    shim.compare        = &test_compare;
    shim.create_closure = &test_create_closure;
    shim.save_pc        = &test_save_pc;
    return shim;
}

std::uint32_t make_abc(lua50::OpCode op, std::uint32_t a, std::uint32_t b, std::uint32_t c)
{
    return static_cast<std::uint32_t>(op) | (c << 6U) | (b << 15U) | (a << 24U);
}

std::uint32_t make_abx(lua50::OpCode op, std::uint32_t a, std::uint32_t bx)
{
    return static_cast<std::uint32_t>(op) | (bx << 6U) | (a << 24U);
}

std::uint32_t make_asbx(lua50::OpCode op, std::uint32_t a, int sbx)
{
    return make_abx(op, a, static_cast<std::uint32_t>(sbx + MAXARG_sBx));
}

BytecodeChunk make_chunk(std::vector<std::uint32_t> instructions,
                         std::vector<LuaConstant>   constants = {})
{
    BytecodeChunk chunk{};
    chunk.version   = LuaVersion::Lua50;
    chunk.max_stack = 16;
    chunk.code      = std::move(instructions);
    chunk.constants = std::move(constants);
    return chunk;
}

CompiledLuaFn compile_or_require(IBytecodeTranslator& translator, const BytecodeChunk& chunk)
{
    std::string   error;
    CompiledLuaFn function = translator.compile_jit(chunk, &error);
    INFO("JIT error: " << error);
    REQUIRE(function != nullptr);
    return function;
}

void execute_and_release(IBytecodeTranslator& translator, const BytecodeChunk& chunk,
                         RuntimeShim& shim, TestFrame& frame)
{
    CompiledLuaFn function = compile_or_require(translator, chunk);
    (void)function(nullptr, &shim, &frame);
    translator.release_jit(function);
}

} // namespace

TEST_CASE("Factory selects Lua50 X64 translator", "[translator][lua50]")
{
    TranslatorFixture    fixture;
    IBytecodeTranslator& translator = *fixture.translator;

    REQUIRE(fixture.translator != nullptr);
    REQUIRE(translator.source_version() == LuaVersion::Lua50);
    REQUIRE(translator.target_arch() == TargetArch::X64);
}

TEST_CASE("Lua50 JIT executes register and constant operations", "[translator][lua50]")
{
    TranslatorFixture    fixture;
    IBytecodeTranslator& translator = *fixture.translator;
    REQUIRE(fixture.translator != nullptr);

    SECTION("MOVE copies a register")
    {
        BytecodeChunk chunk = make_chunk({make_abc(lua50::OP_MOVE, 0, 1, 0)});
        RuntimeShim   shim  = make_test_shim();
        TestFrame     frame{};
        frame.registers[1] = make_number(42.0);

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.registers[0].kind == TestValueKind::Number);
        REQUIRE(frame.registers[0].number == 42.0);
    }

    SECTION("LOADK loads a constant through the shim")
    {
        // The current translator validates LOADK's index against the chunk's
        // constant pool before emitting the runtime load callback.
        BytecodeChunk chunk =
            make_chunk({make_abx(lua50::OP_LOADK, 2, 3)},
                       {LuaConstant{0.0}, LuaConstant{0.0}, LuaConstant{0.0}, LuaConstant{19.5}});
        RuntimeShim shim = make_test_shim();
        TestFrame   frame{};
        frame.constants[3] = make_number(19.5);

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.registers[2].kind == TestValueKind::Number);
        REQUIRE(frame.registers[2].number == 19.5);
    }

    SECTION("LOADBOOL writes true and false")
    {
        BytecodeChunk true_chunk = make_chunk({make_abc(lua50::OP_LOADBOOL, 0, 1, 0)});
        RuntimeShim   shim       = make_test_shim();
        TestFrame     true_frame{};

        execute_and_release(translator, true_chunk, shim, true_frame);
        REQUIRE(true_frame.registers[0].kind == TestValueKind::Boolean);
        REQUIRE(true_frame.registers[0].boolean);

        BytecodeChunk false_chunk = make_chunk({make_abc(lua50::OP_LOADBOOL, 0, 0, 0)});
        TestFrame     false_frame{};

        execute_and_release(translator, false_chunk, shim, false_frame);
        REQUIRE(false_frame.registers[0].kind == TestValueKind::Boolean);
        REQUIRE_FALSE(false_frame.registers[0].boolean);
    }

    SECTION("LOADBOOL C skips the next bytecode instruction")
    {
        BytecodeChunk chunk =
            make_chunk({make_abc(lua50::OP_LOADBOOL, 0, 1, 1), make_abc(lua50::OP_CLOSE, 4, 0, 0)});
        RuntimeShim shim = make_test_shim();
        TestFrame   frame{};

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.registers[0].kind == TestValueKind::Boolean);
        REQUIRE(frame.registers[0].boolean);
        REQUIRE(frame.close_count == 0);
    }

    SECTION("LOADNIL clears the inclusive register range")
    {
        BytecodeChunk chunk = make_chunk({make_abc(lua50::OP_LOADNIL, 1, 3, 0)});
        RuntimeShim   shim  = make_test_shim();
        TestFrame     frame{};
        frame.registers[1] = make_number(1.0);
        frame.registers[2] = make_number(2.0);
        frame.registers[3] = make_number(3.0);

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.registers[0].kind == TestValueKind::Nil);
        REQUIRE(frame.registers[1].kind == TestValueKind::Nil);
        REQUIRE(frame.registers[2].kind == TestValueKind::Nil);
        REQUIRE(frame.registers[3].kind == TestValueKind::Nil);
    }
}

TEST_CASE("Lua50 JIT executes upvalue operations", "[translator][lua50][upvalue]")
{
    TranslatorFixture    fixture;
    IBytecodeTranslator& translator = *fixture.translator;
    REQUIRE(fixture.translator != nullptr);

    SECTION("GETUPVAL copies an upvalue into a register")
    {
        BytecodeChunk chunk = make_chunk({make_abc(lua50::OP_GETUPVAL, 2, 1, 0)});
        RuntimeShim   shim  = make_test_shim();
        TestFrame     frame{};
        frame.upvalues[1] = make_number(77.0);

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.registers[2].kind == TestValueKind::Number);
        REQUIRE(frame.registers[2].number == 77.0);
    }

    SECTION("SETUPVAL copies a register into an upvalue")
    {
        BytecodeChunk chunk = make_chunk({make_abc(lua50::OP_SETUPVAL, 2, 1, 0)});
        RuntimeShim   shim  = make_test_shim();
        TestFrame     frame{};
        frame.registers[2] = make_number(88.0);

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.upvalues[1].kind == TestValueKind::Number);
        REQUIRE(frame.upvalues[1].number == 88.0);
    }

    SECTION("CLOSE invokes the close-upvalues callback")
    {
        BytecodeChunk chunk = make_chunk({make_abc(lua50::OP_CLOSE, 5, 0, 0)});
        RuntimeShim   shim  = make_test_shim();
        TestFrame     frame{};

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.close_count == 1);
        REQUIRE(frame.last_closed_from == 5);
    }
}

TEST_CASE("Lua50 JIT executes numeric operations", "[translator][lua50][arithmetic]")
{
    TranslatorFixture    fixture;
    IBytecodeTranslator& translator = *fixture.translator;
    REQUIRE(fixture.translator != nullptr);

    struct ArithmeticCase
    {
        lua50::OpCode opcode;
        double        expected;
        const char*   name;
    };

    const std::array<ArithmeticCase, 5> cases{{{lua50::OP_ADD, 15.0, "ADD"},
                                               {lua50::OP_SUB, 9.0, "SUB"},
                                               {lua50::OP_MUL, 36.0, "MUL"},
                                               {lua50::OP_DIV, 4.0, "DIV"},
                                               {lua50::OP_POW, 1728.0, "POW"}}};

    for (const ArithmeticCase& test_case : cases) {
        DYNAMIC_SECTION(test_case.name)
        {
            BytecodeChunk chunk = make_chunk({make_abc(test_case.opcode, 0, 1, 2)});
            RuntimeShim   shim  = make_test_shim();
            TestFrame     frame{};
            frame.registers[1] = make_number(12.0);
            frame.registers[2] = make_number(3.0);

            execute_and_release(translator, chunk, shim, frame);

            REQUIRE(frame.registers[0].kind == TestValueKind::Number);
            REQUIRE(frame.registers[0].number == test_case.expected);
        }
    }

    SECTION("UNM negates a numeric register")
    {
        BytecodeChunk chunk = make_chunk({make_abc(lua50::OP_UNM, 0, 1, 0)});
        RuntimeShim   shim  = make_test_shim();
        TestFrame     frame{};
        frame.registers[1] = make_number(12.5);

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.registers[0].kind == TestValueKind::Number);
        REQUIRE(frame.registers[0].number == -12.5);
    }
}

TEST_CASE("Lua50 JIT executes NOT with Lua truthiness", "[translator][lua50][not]")
{
    TranslatorFixture    fixture;
    IBytecodeTranslator& translator = *fixture.translator;
    REQUIRE(fixture.translator != nullptr);

    BytecodeChunk chunk = make_chunk({make_abc(lua50::OP_NOT, 0, 1, 0)});
    RuntimeShim   shim  = make_test_shim();

    SECTION("not nil is true")
    {
        TestFrame frame{};
        frame.registers[1] = make_nil();

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.registers[0].kind == TestValueKind::Boolean);
        REQUIRE(frame.registers[0].boolean);
    }

    SECTION("not false is true")
    {
        TestFrame frame{};
        frame.registers[1] = make_boolean(false);

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.registers[0].kind == TestValueKind::Boolean);
        REQUIRE(frame.registers[0].boolean);
    }

    SECTION("not zero is false because zero is truthy in Lua")
    {
        TestFrame frame{};
        frame.registers[1] = make_number(0.0);

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.registers[0].kind == TestValueKind::Boolean);
        REQUIRE_FALSE(frame.registers[0].boolean);
    }
}

TEST_CASE("Lua50 JIT forwards function-call instructions to the shim", "[translator][lua50][calls]")
{
    TranslatorFixture    fixture;
    IBytecodeTranslator& translator = *fixture.translator;
    REQUIRE(fixture.translator != nullptr);

    SECTION("CALL forwards A, B, C and the next PC")
    {
        BytecodeChunk chunk = make_chunk({make_abc(lua50::OP_CALL, 2, 3, 2)});
        RuntimeShim   shim  = make_test_shim();
        TestFrame     frame{};

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.call_count == 1);
        REQUIRE(frame.last_call_base == 2);
        REQUIRE(frame.last_call_b == 3);
        REQUIRE(frame.last_call_c == 2);
        REQUIRE(frame.last_call_next_pc == 1);
        REQUIRE(frame.registers[2].kind == TestValueKind::Number);
        REQUIRE(frame.registers[2].number == 123.0);
    }

    SECTION("TAILCALL returns the pointer supplied by the shim")
    {
        BytecodeChunk chunk = make_chunk({make_abc(lua50::OP_TAILCALL, 3, 2, 1)});
        RuntimeShim   shim  = make_test_shim();
        TestFrame     frame{};
        CompiledLuaFn function = compile_or_require(translator, chunk);

        void* result = function(nullptr, &shim, &frame);
        translator.release_jit(function);

        REQUIRE(frame.tail_call_count == 1);
        REQUIRE(frame.last_tail_call_base == 3);
        REQUIRE(frame.last_tail_call_b == 2);
        REQUIRE(frame.last_tail_call_c == 1);
        REQUIRE(frame.last_tail_call_next_pc == 1);
        REQUIRE(result == static_cast<void*>(&frame.registers[3]));
        REQUIRE(frame.registers[3].number == 456.0);
    }

    SECTION("RETURN forwards the first register, result count and next PC")
    {
        BytecodeChunk chunk = make_chunk({make_abc(lua50::OP_RETURN, 4, 3, 0)});
        RuntimeShim   shim  = make_test_shim();
        TestFrame     frame{};
        CompiledLuaFn function = compile_or_require(translator, chunk);

        void* result = function(nullptr, &shim, &frame);
        translator.release_jit(function);

        REQUIRE(frame.return_count == 1);
        REQUIRE(frame.last_return_first == 4);
        REQUIRE(frame.last_return_count == 2); // B - 1
        REQUIRE(frame.last_return_next_pc == 1);
        REQUIRE(result == static_cast<void*>(&frame.registers[4]));
    }
}

TEST_CASE("Lua50 JIT emits loop-control callbacks and branches", "[translator][lua50][loops]")
{
    TranslatorFixture    fixture;
    IBytecodeTranslator& translator = *fixture.translator;
    REQUIRE(fixture.translator != nullptr);

    SECTION("FORLOOP branches to its sBx target when callback returns true")
    {
        BytecodeChunk chunk =
            make_chunk({make_asbx(lua50::OP_FORLOOP, 2, 1), make_abc(lua50::OP_CLOSE, 3, 0, 0),
                        make_abc(lua50::OP_CLOSE, 4, 0, 0)});
        RuntimeShim shim = make_test_shim();
        TestFrame   frame{};
        frame.for_loop_result = true;

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.for_loop_count == 1);
        REQUIRE(frame.last_for_loop_base == 2);
        REQUIRE(frame.close_count == 1);
        REQUIRE(frame.last_closed_from == 4);
    }

    SECTION("TFORPREP invokes its callback and jumps to its sBx target")
    {
        BytecodeChunk chunk =
            make_chunk({make_asbx(lua50::OP_TFORPREP, 1, 1), make_abc(lua50::OP_CLOSE, 3, 0, 0),
                        make_abc(lua50::OP_CLOSE, 4, 0, 0)});
        RuntimeShim shim = make_test_shim();
        TestFrame   frame{};

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.tfor_prep_count == 1);
        REQUIRE(frame.last_tfor_prep_base == 1);
        REQUIRE(frame.close_count == 1);
        REQUIRE(frame.last_closed_from == 4);
    }

    SECTION("TFORLOOP jumps when the iterator returns a non-nil first result")
    {
        BytecodeChunk chunk =
            make_chunk({make_abc(lua50::OP_TFORLOOP, 1, 0, 2), make_asbx(lua50::OP_JMP, 0, 1),
                        make_abc(lua50::OP_CLOSE, 3, 0, 0), make_abc(lua50::OP_CLOSE, 4, 0, 0)});
        RuntimeShim shim = make_test_shim();
        TestFrame   frame{};
        frame.tfor_loop_result = true;

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.tfor_loop_count == 1);
        REQUIRE(frame.last_tfor_loop_base == 1);
        REQUIRE(frame.last_tfor_loop_c == 2);
        REQUIRE(frame.close_count == 1);
        REQUIRE(frame.last_closed_from == 4);
    }

    SECTION("TFORLOOP skips the paired jump when the iterator returns nil")
    {
        BytecodeChunk chunk =
            make_chunk({make_abc(lua50::OP_TFORLOOP, 1, 0, 2), make_asbx(lua50::OP_JMP, 0, 1),
                        make_abc(lua50::OP_CLOSE, 3, 0, 0), make_abc(lua50::OP_CLOSE, 4, 0, 0)});
        RuntimeShim shim = make_test_shim();
        TestFrame   frame{};
        frame.tfor_loop_result = false;

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.tfor_loop_count == 1);
        REQUIRE(frame.close_count == 2);
        REQUIRE(frame.last_closed_from == 4);
    }
}

TEST_CASE("Lua50 JIT forwards SETLIST instructions to the shim", "[translator][lua50][tables]")
{
    TranslatorFixture    fixture;
    IBytecodeTranslator& translator = *fixture.translator;
    REQUIRE(fixture.translator != nullptr);

    SECTION("SETLIST passes open = 0")
    {
        BytecodeChunk chunk = make_chunk({make_abx(lua50::OP_SETLIST, 2, 37)});
        RuntimeShim   shim  = make_test_shim();
        TestFrame     frame{};

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.set_list_count == 1);
        REQUIRE(frame.last_set_list_table == 2);
        REQUIRE(frame.last_set_list_bx == 37);
        REQUIRE(frame.last_set_list_open == 0);
    }

    SECTION("SETLISTO passes open = 1")
    {
        BytecodeChunk chunk = make_chunk({make_abx(lua50::OP_SETLISTO, 3, 65)});
        RuntimeShim   shim  = make_test_shim();
        TestFrame     frame{};

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.set_list_count == 1);
        REQUIRE(frame.last_set_list_table == 3);
        REQUIRE(frame.last_set_list_bx == 65);
        REQUIRE(frame.last_set_list_open == 1);
    }
}

TEST_CASE("Lua50 JIT executes global operations", "[translator][lua50][globals]")
{
    TranslatorFixture    fixture;
    IBytecodeTranslator& translator = *fixture.translator;

    SECTION("GETGLOBAL forwards the destination and string constant index")
    {
        BytecodeChunk chunk =
            make_chunk({make_abx(lua50::OP_GETGLOBAL, 2, 0)}, {LuaConstant{std::string("answer")}});
        RuntimeShim shim = make_test_shim();
        TestFrame   frame{};

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.get_global_count == 1);
        REQUIRE(frame.last_get_global_dst == 2);
        REQUIRE(frame.last_get_global_constant == 0);
        REQUIRE(frame.registers[2].number == 100.0);
    }

    SECTION("SETGLOBAL forwards the source register and string constant index")
    {
        BytecodeChunk chunk =
            make_chunk({make_abx(lua50::OP_SETGLOBAL, 3, 0)}, {LuaConstant{std::string("answer")}});
        RuntimeShim shim = make_test_shim();
        TestFrame   frame{};
        frame.registers[3] = make_number(42.0);

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.set_global_count == 1);
        REQUIRE(frame.last_set_global_src == 3);
        REQUIRE(frame.last_set_global_constant == 0);
    }
}

TEST_CASE("Lua50 JIT executes table operations", "[translator][lua50][tables]")
{
    TranslatorFixture    fixture;
    IBytecodeTranslator& translator = *fixture.translator;

    SECTION("GETTABLE supports a constant RK key")
    {
        const uint32_t key_constant = static_cast<std::uint32_t>(MAXSTACK);
        BytecodeChunk  chunk        = make_chunk({make_abc(lua50::OP_GETTABLE, 0, 1, key_constant)},
                                                 {LuaConstant{std::string("name")}});
        RuntimeShim    shim         = make_test_shim();
        TestFrame      frame{};

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.get_table_count == 1);
        REQUIRE(frame.last_get_table_dst == 0);
        REQUIRE(frame.last_get_table_reg == 1);
        REQUIRE(frame.last_get_table_key_kind == RuntimeOperandKind::Constant);
        REQUIRE(frame.last_get_table_key_index == 0);
        REQUIRE(frame.registers[0].number == 200.0);
    }

    SECTION("SETTABLE supports constant RK key and value")
    {
        const uint32_t key_constant   = static_cast<std::uint32_t>(MAXSTACK);
        const uint32_t value_constant = static_cast<std::uint32_t>(MAXSTACK + 1);
        BytecodeChunk  chunk =
            make_chunk({make_abc(lua50::OP_SETTABLE, 2, key_constant, value_constant)},
                       {LuaConstant{std::string("name")}, LuaConstant{42.0}});
        RuntimeShim shim = make_test_shim();
        TestFrame   frame{};

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.set_table_count == 1);
        REQUIRE(frame.last_set_table_reg == 2);
        REQUIRE(frame.last_set_table_key_kind == RuntimeOperandKind::Constant);
        REQUIRE(frame.last_set_table_key_index == 0);
        REQUIRE(frame.last_set_table_value_kind == RuntimeOperandKind::Constant);
        REQUIRE(frame.last_set_table_value_index == 1);
    }

    SECTION("NEWTABLE decodes Lua's floating-byte array hint")
    {
        BytecodeChunk chunk = make_chunk({make_abc(lua50::OP_NEWTABLE, 3, 9, 4)});
        RuntimeShim   shim  = make_test_shim();
        TestFrame     frame{};

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.new_table_count == 1);
        REQUIRE(frame.last_new_table_dst == 3);
        // The current translator reports the translated array-size hint (2),
        // rather than the old test's raw encoded operand (9).
        REQUIRE(frame.last_new_table_array_hint == 2);
        REQUIRE(frame.last_new_table_hash_hint == 4);
    }

    SECTION("SELF stores the receiver and performs method lookup")
    {
        const uint32_t method_constant = static_cast<std::uint32_t>(MAXSTACK);
        BytecodeChunk  chunk = make_chunk({make_abc(lua50::OP_SELF, 1, 4, method_constant)},
                                          {LuaConstant{std::string("run")}});
        RuntimeShim    shim  = make_test_shim();
        TestFrame      frame{};
        frame.registers[4] = make_number(44.0);

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.self_count == 1);
        REQUIRE(frame.last_self_dst == 1);
        REQUIRE(frame.last_self_object_reg == 4);
        REQUIRE(frame.last_self_key_kind == RuntimeOperandKind::Constant);
        REQUIRE(frame.last_self_key_index == 0);
        REQUIRE(frame.registers[2].number == 44.0);
        REQUIRE(frame.registers[1].number == 400.0);
    }
}

TEST_CASE("Lua50 JIT executes CONCAT", "[translator][lua50][concat]")
{
    TranslatorFixture    fixture;
    IBytecodeTranslator& translator = *fixture.translator;

    BytecodeChunk chunk = make_chunk({make_abc(lua50::OP_CONCAT, 0, 1, 3)});
    RuntimeShim   shim  = make_test_shim();
    TestFrame     frame{};

    execute_and_release(translator, chunk, shim, frame);

    REQUIRE(frame.concat_count == 1);
    REQUIRE(frame.last_concat_dst == 0);
    REQUIRE(frame.last_concat_first == 1);
    REQUIRE(frame.last_concat_last == 3);
    REQUIRE(frame.registers[0].number == 500.0);
}

TEST_CASE("Lua50 JIT executes JMP", "[translator][lua50][control-flow]")
{
    TranslatorFixture    fixture;
    IBytecodeTranslator& translator = *fixture.translator;

    BytecodeChunk chunk =
        make_chunk({make_asbx(lua50::OP_JMP, 0, 1), make_abc(lua50::OP_CLOSE, 3, 0, 0),
                    make_abc(lua50::OP_CLOSE, 4, 0, 0)});
    RuntimeShim shim = make_test_shim();
    TestFrame   frame{};

    execute_and_release(translator, chunk, shim, frame);

    REQUIRE(frame.close_count == 1);
    REQUIRE(frame.last_closed_from == 4);
}

TEST_CASE("Lua50 JIT executes comparison opcodes and their paired JMP",
          "[translator][lua50][compare]")
{
    TranslatorFixture    fixture;
    IBytecodeTranslator& translator = *fixture.translator;

    struct CompareCase
    {
        lua50::OpCode    opcode;
        RuntimeCompareOp expected_op;
        const char*      name;
    };

    const std::array<CompareCase, 3> cases{{{lua50::OP_EQ, RuntimeCompareOp::Equal, "EQ"},
                                            {lua50::OP_LT, RuntimeCompareOp::Less, "LT"},
                                            {lua50::OP_LE, RuntimeCompareOp::LessEqual, "LE"}}};

    for (const CompareCase& test_case : cases) {
        DYNAMIC_SECTION(test_case.name)
        {
            BytecodeChunk chunk = make_chunk(
                {make_abc(test_case.opcode, 1, 2, 3), make_asbx(lua50::OP_JMP, 0, 1),
                 make_abc(lua50::OP_CLOSE, 3, 0, 0), make_abc(lua50::OP_CLOSE, 4, 0, 0)});
            RuntimeShim shim = make_test_shim();
            TestFrame   frame{};
            frame.compare_result = 1;

            execute_and_release(translator, chunk, shim, frame);

            REQUIRE(frame.compare_count == 1);
            REQUIRE(frame.last_compare_op == test_case.expected_op);
            REQUIRE(frame.last_compare_lhs_kind == RuntimeOperandKind::Register);
            REQUIRE(frame.last_compare_lhs == 2);
            REQUIRE(frame.last_compare_rhs_kind == RuntimeOperandKind::Register);
            REQUIRE(frame.last_compare_rhs == 3);
            REQUIRE(frame.close_count == 1);
            REQUIRE(frame.last_closed_from == 4);
        }
    }
}

TEST_CASE("Lua50 JIT executes TEST and its paired JMP", "[translator][lua50][test]")
{
    TranslatorFixture    fixture;
    IBytecodeTranslator& translator = *fixture.translator;

    SECTION("matching truth value copies B to A and executes the jump")
    {
        BytecodeChunk chunk =
            make_chunk({make_abc(lua50::OP_TEST, 0, 1, 1), make_asbx(lua50::OP_JMP, 0, 1),
                        make_abc(lua50::OP_CLOSE, 3, 0, 0), make_abc(lua50::OP_CLOSE, 4, 0, 0)});
        RuntimeShim shim = make_test_shim();
        TestFrame   frame{};
        frame.registers[1] = make_boolean(true);

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.registers[0].kind == TestValueKind::Boolean);
        REQUIRE(frame.registers[0].boolean);
        REQUIRE(frame.close_count == 1);
        REQUIRE(frame.last_closed_from == 4);
    }

    SECTION("non-matching truth value skips the paired jump")
    {
        BytecodeChunk chunk =
            make_chunk({make_abc(lua50::OP_TEST, 0, 1, 1), make_asbx(lua50::OP_JMP, 0, 1),
                        make_abc(lua50::OP_CLOSE, 3, 0, 0), make_abc(lua50::OP_CLOSE, 4, 0, 0)});
        RuntimeShim shim = make_test_shim();
        TestFrame   frame{};
        frame.registers[1] = make_nil();

        execute_and_release(translator, chunk, shim, frame);

        REQUIRE(frame.registers[0].kind == TestValueKind::Nil);
        REQUIRE(frame.close_count == 2);
    }
}

TEST_CASE("Lua50 JIT executes CLOSURE and consumes capture descriptors",
          "[translator][lua50][closure]")
{
    TranslatorFixture    fixture;
    IBytecodeTranslator& translator = *fixture.translator;

    BytecodeChunk chunk =
        make_chunk({make_abx(lua50::OP_CLOSURE, 0, 0),
                    make_abc(lua50::OP_MOVE, 0, 1, 0), // Capture descriptor, not a standalone MOVE.
                    make_abc(lua50::OP_CLOSE, 5, 0, 0)});
    chunk.prototype_upvalue_counts = {1};

    RuntimeShim shim = make_test_shim();
    TestFrame   frame{};

    execute_and_release(translator, chunk, shim, frame);

    REQUIRE(frame.create_closure_count == 1);
    REQUIRE(frame.last_create_closure_dst == 0);
    REQUIRE(frame.last_create_closure_prototype == 0);
    REQUIRE(frame.last_create_closure_pc == 0);
    REQUIRE(frame.registers[0].number == 600.0);
    REQUIRE(frame.close_count == 1);
    REQUIRE(frame.last_closed_from == 5);
}

} // namespace polylua
