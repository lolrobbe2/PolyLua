#include <asmjit/asmjit.h>
#include <catch2/catch_all.hpp>
#include <core/polylua.hpp>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <string>
#include <string_view>

namespace {

class TranslatorBenchmarkFixture
{
public:
    TranslatorBenchmarkFixture()
        : bytecode_host_(polylua::create_host(polylua::LuaVersion::Lua50,
                                              std::numeric_limits<std::uint32_t>::max()))
        , translator_(polylua::create_translator(polylua::LuaVersion::Lua50, runtime_,
                                                 polylua::TargetArch::Host))
    {
    }

    bool valid() const noexcept
    {
        return bytecode_host_ != nullptr && translator_ != nullptr;
    }

    polylua::BytecodeChunk make_chunk(std::string_view source)
    {
        return bytecode_host_->get_bytecode(source);
    }

    void compile_and_release(const polylua::BytecodeChunk& chunk)
    {
        std::string error;

        polylua::CompiledLuaFn function = translator_->compile_jit(chunk, &error);

        if (function == nullptr) {
            std::fprintf(stderr, "JIT compilation failed: %s\n", error.c_str());

            std::abort();
        }

        runtime_.release(function);
    }

private:
    // Keep the runtime alive longer than the translator.
    std::unique_ptr<polylua::ILuaHost>            bytecode_host_;
    asmjit::JitRuntime                            runtime_;
    std::unique_ptr<polylua::IBytecodeTranslator> translator_;
};

constexpr std::string_view ArithmeticSource = R"lua(
    local a = 1.25
    local b = 2.5
    local c = 3.75

    local result = a + b * c - a / b

    return result
)lua";

constexpr std::string_view LoopSource = R"lua(
    local sum = 0

    for i = 1, 1000 do
        sum = sum + i
    end

    return sum
)lua";

constexpr std::string_view TableSource = R"lua(
    local values = {}

    for i = 1, 500 do
        values[i] = i
    end

    local sum = 0

    for i = 1, 500 do
        sum = sum + values[i]
    end

    return sum
)lua";

} // namespace

TEST_CASE("Lua 5.0 translator compilation benchmarks", "[benchmark][translator]")
{
    TranslatorBenchmarkFixture fixture;

    REQUIRE(fixture.valid());

    const polylua::BytecodeChunk arithmetic = fixture.make_chunk(ArithmeticSource);

    const polylua::BytecodeChunk loops = fixture.make_chunk(LoopSource);

    const polylua::BytecodeChunk tables = fixture.make_chunk(TableSource);

    REQUIRE_FALSE(arithmetic.code.empty());
    REQUIRE_FALSE(loops.code.empty());
    REQUIRE_FALSE(tables.code.empty());

    // Validate compilation before entering the benchmark measurements.
    fixture.compile_and_release(arithmetic);
    fixture.compile_and_release(loops);
    fixture.compile_and_release(tables);

    BENCHMARK("Compile arithmetic bytecode")
    {
        fixture.compile_and_release(arithmetic);
    };

    BENCHMARK("Compile loop bytecode")
    {
        fixture.compile_and_release(loops);
    };

    BENCHMARK("Compile table bytecode")
    {
        fixture.compile_and_release(tables);
    };
}