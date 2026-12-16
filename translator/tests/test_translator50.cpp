
#include <catch2/catch_test_macros.hpp>
#include <core/polylua.hpp>
#include <core/lua50.hpp>

#include <array>
#include <cstdint>
#include <translator/translator_base.hpp>



namespace polylua {

std::uint32_t make_abc(lua50::OpCode op, std::uint32_t a, std::uint32_t b, std::uint32_t c)
{
    return static_cast<std::uint32_t>(op) | (c << 6) | (b << 15) | (a << 24);
}

struct TestFrame
{
    std::array<double, 16> registers{};
};

double test_get_num(void* L, void* frame, int reg)
{
    (void)L;

    TestFrame* test_frame = static_cast<TestFrame*>(frame);

    return test_frame->registers[reg];
}

void test_set_num(void* L, void* frame, int reg, double value)
{
    (void)L;

    TestFrame* test_frame = static_cast<TestFrame*>(frame);

    test_frame->registers[reg] = value;
}

void test_move(void* L, void* frame, int dst, int src)
{
    (void)L;

    if (frame == nullptr)
        std::abort();

    TestFrame* test_frame = static_cast<TestFrame*>(frame);

    if (dst < 0 || dst >= static_cast<int>(test_frame->registers.size()) || src < 0 ||
        src >= static_cast<int>(test_frame->registers.size())) {
        std::fprintf(stderr, "Invalid MOVE: frame=%p dst=%d src=%d\n", frame, dst, src);

        std::abort();
    }

    test_frame->registers[dst] = test_frame->registers[src];
}
TEST_CASE("Factory selects Lua50 X64 translator", "[translator][lua50]")
{
    std::unique_ptr<IBytecodeTranslator> translator =
        create_translator(LuaVersion::Lua50, TargetArch::X64);

    REQUIRE(translator != nullptr);
    REQUIRE(translator->source_version() == LuaVersion::Lua50);
    REQUIRE(translator->target_arch() == TargetArch::X64);

    SECTION("Empty chunk compiles and executes")
    {
        BytecodeChunk chunk{};
        chunk.version   = LuaVersion::Lua50;
        chunk.max_stack = 2;

        std::string error;

        CompiledLuaFn fn = translator->compile_jit(chunk, &error);

        INFO("JIT error: " << error);
        REQUIRE(fn != nullptr);

        // No instructions, so no RuntimeShim callbacks are required.
        fn(nullptr, nullptr, nullptr);

        translator->release_jit(fn);
    }
}
TEST_CASE("Lua50 JIT executes MOVE", "[translator][lua50][move]")
{
    std::unique_ptr<IBytecodeTranslator> translator =
        create_translator(LuaVersion::Lua50, TargetArch::X64);

    REQUIRE(translator != nullptr);

    BytecodeChunk chunk{};
    chunk.version   = LuaVersion::Lua50;
    chunk.max_stack = 3;

    // R(0) = R(1)
    chunk.code.push_back(make_abc(lua50::OP_MOVE, 0, 1, 0));

    std::string error;

    CompiledLuaFn fn = translator->compile_jit(chunk, &error);

    INFO("JIT error: " << error);
    REQUIRE(fn != nullptr);

    RuntimeShim shim{};
    shim.move = &test_move;

    TestFrame frame{};
    frame.registers[1] = 42.0;

    fn(nullptr, &shim, &frame);

    const double result = frame.registers[0];

    translator->release_jit(fn);

    REQUIRE(result == 42.0);
}
} // namespace