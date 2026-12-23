
#include <adapters/lua50/adapter_50.hpp>
#include <catch2/catch_test_macros.hpp>
#include <core/lua50.hpp>
#include <core/polylua.hpp>

#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <variant>

namespace {

template <typename T>
bool contains_constant(const polylua::BytecodeChunk& chunk, const T& expected)
{
    for (const polylua::LuaConstant& constant : chunk.constants) {
        const T* value = std::get_if<T>(&constant);

        if (value != nullptr && *value == expected)
            return true;
    }

    return false;
}

} // namespace

TEST_CASE("PolyLua Lua 5.0 host", "[host50]")
{
    using namespace polylua;

    std::unique_ptr<ILuaHost> host =
        create_host(LuaVersion::Lua50, std::numeric_limits<std::uint32_t>::max());

    REQUIRE(host != nullptr);

    SECTION("Reports the correct Lua version")
    {
        CHECK(host->version() == LuaVersion::Lua50);
    }

    SECTION("Extracts bytecode from a valid Lua chunk")
    {
        const BytecodeChunk chunk = host->get_bytecode("local a = 1 + 2; return a");

        REQUIRE_FALSE(chunk.code.empty());

        CHECK(chunk.version == LuaVersion::Lua50);
        CHECK(chunk.max_stack > 0);
        CHECK(chunk.num_params == 0);
    }

    SECTION("Compiles an empty source chunk")
    {
        const BytecodeChunk chunk = host->get_bytecode("");

        REQUIRE_FALSE(chunk.code.empty());
        CHECK(chunk.version == LuaVersion::Lua50);
    }

    SECTION("Returns an empty chunk for a syntax error")
    {
        const BytecodeChunk chunk = host->get_bytecode("local a = 1 +");

        CHECK(chunk.code.empty());
    }

    SECTION("Can compile valid source after a syntax error")
    {
        const BytecodeChunk invalid = host->get_bytecode("local a = 1 +");

        CHECK(invalid.code.empty());

        const BytecodeChunk valid = host->get_bytecode("local a = 42; return a");

        REQUIRE_FALSE(valid.code.empty());
        CHECK(contains_constant(valid, 42.0));
    }

    SECTION("Extracts numeric constants")
    {
        const BytecodeChunk chunk = host->get_bytecode("local a = 123.5;"
                                                       "local b = 456.25;"
                                                       "return a, b");

        REQUIRE_FALSE(chunk.code.empty());

        CHECK(contains_constant(chunk, 123.5));
        CHECK(contains_constant(chunk, 456.25));
    }

    SECTION("Extracts string constants")
    {
        const BytecodeChunk chunk = host->get_bytecode("local message = 'Hello PolyLua';"
                                                       "return message");

        REQUIRE_FALSE(chunk.code.empty());

        CHECK(contains_constant(chunk, std::string("Hello PolyLua")));
    }

    SECTION("Extracts global names as string constants")
    {
        const BytecodeChunk chunk = host->get_bytecode("return math.abs(-10)");

        REQUIRE_FALSE(chunk.code.empty());

        CHECK(contains_constant(chunk, std::string("math")));
        CHECK(contains_constant(chunk, std::string("abs")));
        CHECK(contains_constant(chunk, 10.0));
    }

    SECTION("Compiles boolean and nil expressions")
    {
        const BytecodeChunk chunk = host->get_bytecode("local a = true;"
                                                       "local b = false;"
                                                       "local c = nil;"
                                                       "return a, b, c");

        REQUIRE_FALSE(chunk.code.empty());
        CHECK(chunk.max_stack >= 3);
    }

    SECTION("Extracts table-related constants")
    {
        const BytecodeChunk chunk = host->get_bytecode("local t = {};"
                                                       "t.name = 'poly';"
                                                       "return t.name");

        REQUIRE_FALSE(chunk.code.empty());

        CHECK(contains_constant(chunk, std::string("name")));
        CHECK(contains_constant(chunk, std::string("poly")));
    }

    SECTION("Extracts nested prototype upvalue metadata")
    {
        const BytecodeChunk chunk = host->get_bytecode(R"lua(
                local value = 42

                return function()
                    return value
                end
            )lua");

        REQUIRE_FALSE(chunk.code.empty());

        REQUIRE(chunk.prototype_upvalue_counts.size() == 1);
        CHECK(chunk.prototype_upvalue_counts[0] == 1);
    }

    SECTION("Records a nested prototype with no upvalues")
    {
        constexpr char source[] = R"lua(
            return function(value)
                return value
            end
        )lua";

        Lua50Host* host50 = dynamic_cast<Lua50Host*>(host.get());
        REQUIRE(host50 != nullptr);

        std::string error;

        const BytecodeChunk chunk = host50->get_bytecode(source, &error);

        INFO("Extraction error: " << error);
        INFO("Instruction count: " << chunk.code.size());
        INFO("Constant count: " << chunk.constants.size());
        INFO("Child prototype count: " << chunk.prototype_upvalue_counts.size());

        REQUIRE_FALSE(chunk.code.empty());
        REQUIRE(chunk.prototype_upvalue_counts.size() == 1);

        CHECK(chunk.prototype_upvalue_counts[0] == 0);
    }

    SECTION("Repeated extraction produces independent chunks")
    {
        const BytecodeChunk first = host->get_bytecode("local a = 10; return a");

        const BytecodeChunk second = host->get_bytecode("local b = 20; return b");

        REQUIRE_FALSE(first.code.empty());
        REQUIRE_FALSE(second.code.empty());

        CHECK(contains_constant(first, 10.0));
        CHECK_FALSE(contains_constant(first, 20.0));

        CHECK(contains_constant(second, 20.0));
        CHECK_FALSE(contains_constant(second, 10.0));
    }

    SECTION("Repeated extraction of the same source is stable")
    {
        const std::string source = "local message = 'stable';"
                                   "local value = 123.5;"
                                   "return message, value";

        const BytecodeChunk first  = host->get_bytecode(source);
        const BytecodeChunk second = host->get_bytecode(source);

        REQUIRE_FALSE(first.code.empty());
        REQUIRE_FALSE(second.code.empty());

        CHECK(first.version == second.version);
        CHECK(first.max_stack == second.max_stack);
        CHECK(first.num_params == second.num_params);
        CHECK(first.code == second.code);
        CHECK(first.constants == second.constants);

        CHECK(first.prototype_upvalue_counts == second.prototype_upvalue_counts);
    }
}
