#include <catch2/catch_test_macros.hpp>
#include <core/polylua.hpp>

using namespace polylua;

TEST_CASE("Factory selects Lua50 X64 translator and compiles empty chunk", "[translator][lua50]")
{
    auto translator = create_translator(LuaVersion::Lua50, TargetArch::X64);
    REQUIRE(translator != nullptr);
    REQUIRE(translator->source_version() == LuaVersion::Lua50);
    REQUIRE(translator->target_arch() == TargetArch::X64);

    SECTION("Empty bytecode chunk compiles and executes as a no-op")
    {
        BytecodeChunk empty_chunk{.version = LuaVersion::Lua50, .max_stack = 2};

        std::string   err;
        CompiledLuaFn fn = translator->compile_jit(empty_chunk, &err);
        INFO("JIT error: " << err);
        REQUIRE(fn != nullptr);

        // Execute the generated no-op native function
        fn(nullptr, nullptr, nullptr);

        translator->release_jit(fn);
    }

    SECTION("Unimplemented opcode returns nullptr with error message")
    {
        BytecodeChunk chunk{
            .version = LuaVersion::Lua50, .code = {0x00000000} // OP_MOVE (0)
        };

        std::string   err;
        CompiledLuaFn fn = translator->compile_jit(chunk, &err);
        REQUIRE(fn == nullptr);
        REQUIRE_FALSE(err.empty());
    }
}
