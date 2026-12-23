#include <adapters/lua50/adapter_50.hpp>
#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/catch_test_macros.hpp>
#include <core/polylua.hpp>

#include <cstdint>
#include <limits>
#include <memory>
#include <string_view>
#include <cstddef>
#include <cstdlib>
namespace {
int benchmark_noop(polylua::lua50::lua_State*)
{
    return 0;
}

class Lua50BenchmarkHost
{
public:
    Lua50BenchmarkHost(std::uint32_t threshold, std::string_view source)
        : host_(polylua::create_host(polylua::LuaVersion::Lua50, threshold))
    {
        if (host_ == nullptr)
            return;

        L_ = static_cast<polylua::lua50::lua_State*>(host_->native_state());

        if (L_ == nullptr)
            return;
        polylua::lua50::lua_pushcclosure(L_, &benchmark_noop, 0);
        lua_setglobal(L_, "__polylua_bench_noop");

        base_top_ = polylua::lua50::lua_gettop(L_);

        const int status =
            polylua::lua50::luaL_loadbuffer(L_, source.data(), source.size(), "=polylua-benchmark");

        if (status != 0) {
            polylua::lua50::lua_settop(L_, base_top_);
            return;
        }

        closure_index_ = polylua::lua50::lua_gettop(L_);
        valid_         = closure_index_ > base_top_;
    }

    bool valid() const noexcept
    {
        return valid_;
    }

    bool execute(std::size_t repetitions = 1)
    {
        if (!valid_)
            return false;

        for (std::size_t i = 0; i < repetitions; ++i) {
            polylua::lua50::lua_pushvalue(L_, closure_index_);

            const int status = polylua::lua50::lua_pcall(L_, 0, 0, 0);

            if (status != 0) {
                polylua::lua50::lua_settop(L_, closure_index_);
                return false;
            }
        }

        return true;
    }

    std::size_t jit_compilation_count() const noexcept
    {
        const polylua::Lua50Host* host50 = dynamic_cast<const polylua::Lua50Host*>(host_.get());

        return host50 != nullptr ? host50->jit_compilation_count() : 0;
    }

   
private:
    std::unique_ptr<polylua::ILuaHost> host_;
    polylua::lua50::lua_State*         L_ = nullptr;

    int base_top_      = 0;
    int closure_index_ = 0;

    bool valid_ = false;
};
bool execute_cold_batch(std::uint32_t threshold, std::string_view source, std::size_t repetitions,
                        bool expect_jit)
{
    Lua50BenchmarkHost host(threshold, source);

    if (!host.valid())
        return false;

    if (!host.execute())
        return false;

    // Make sure this is actually measuring JIT execution.
    if (expect_jit && host.jit_compilation_count() == 0)
        return false;

    return repetitions <= 1 || host.execute(repetitions - 1);
}

constexpr std::uint32_t InterpreterThreshold = std::numeric_limits<std::uint32_t>::max();

constexpr std::uint32_t JitThreshold = 1;

constexpr std::string_view ArithmeticSource = R"lua(
    local a = 1.25
    local b = 2.5
    local c = 3.75

    local result = a + b * c - a / b

    benchmark_result = result
)lua";

constexpr std::string_view LoopSource = R"lua(
    local sum = 0

    for i = 1, 1000 do
        sum = sum + i
    end

    benchmark_result = sum
)lua";

constexpr std::string_view FunctionCallSource = R"lua(
    local function add(a, b)
        return a + b
    end

    local sum = 0

    for i = 1, 500 do
        sum = add(sum, i)
    end

    benchmark_result = sum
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

    benchmark_result = sum
)lua";

static constexpr std::string_view CallCFunctionSource = R"lua(
local fn = __polylua_bench_noop

for i = 1, 1000 do
    fn(i)
end

return
)lua";

static constexpr std::string_view CallLuaFunctionSource = R"lua(
local function noop()
    return
end

for i = 1, 1000 do
    noop()
end

return
)lua";

static constexpr std::string_view ReturnOnlySource = R"lua(
return
)lua";

} // namespace

TEST_CASE("Lua 5.0 host arithmetic benchmarks", "[benchmark][host50]")
{
    Lua50BenchmarkHost interpreter(InterpreterThreshold, ArithmeticSource);

    Lua50BenchmarkHost jit(JitThreshold, ArithmeticSource);

    REQUIRE(interpreter.valid());
    REQUIRE(jit.valid());

    // Warm up both execution paths.
    REQUIRE(interpreter.execute());
    REQUIRE(jit.execute());

    BENCHMARK("Arithmetic - interpreter")
    {
        interpreter.execute();
    };

    BENCHMARK("Arithmetic - JIT")
    {
        jit.execute();
    };
}

TEST_CASE("Lua 5.0 host loop benchmarks", "[benchmark][host50]")
{
    Lua50BenchmarkHost interpreter(InterpreterThreshold, LoopSource);

    Lua50BenchmarkHost jit(JitThreshold, LoopSource);

    REQUIRE(interpreter.valid());
    REQUIRE(jit.valid());

    REQUIRE(interpreter.execute());
    REQUIRE(jit.execute());

    BENCHMARK("Numeric loop - interpreter")
    {
        interpreter.execute();
    };

    BENCHMARK("Numeric loop - JIT")
    {
        jit.execute();
    };
}

TEST_CASE("Lua 5.0 host function call benchmarks", "[benchmark][host50]")
{
    Lua50BenchmarkHost interpreter(InterpreterThreshold, FunctionCallSource);

    Lua50BenchmarkHost jit(JitThreshold, FunctionCallSource);

    REQUIRE(interpreter.valid());
    REQUIRE(jit.valid());

    REQUIRE(interpreter.execute());
    REQUIRE(jit.execute());

    BENCHMARK("Function calls - interpreter")
    {
        interpreter.execute();
    };

    BENCHMARK("Function calls - JIT")
    {
        jit.execute();
    };
}

TEST_CASE("Lua 5.0 host table benchmarks", "[benchmark][host50]")
{
    Lua50BenchmarkHost interpreter(InterpreterThreshold, TableSource);

    Lua50BenchmarkHost jit(JitThreshold, TableSource);

    REQUIRE(interpreter.valid());
    REQUIRE(jit.valid());

    REQUIRE(interpreter.execute());
    REQUIRE(jit.execute());

    BENCHMARK("Table operations - interpreter")
    {
        interpreter.execute();
    };

    BENCHMARK("Table operations - JIT")
    {
        jit.execute();
    };
}
TEST_CASE("Lua 5.0 host JIT compilation amortization", "[benchmark][host50][cold]")
{
    constexpr std::size_t SmallBatch  = 1;
    constexpr std::size_t MediumBatch = 100;
    constexpr std::size_t LargeBatch  = 1000;

    // --------------------------------------------------------
    // Arithmetic
    // --------------------------------------------------------

    BENCHMARK("Arithmetic - interpreter - 1 execution")
    {
        if (!execute_cold_batch(InterpreterThreshold, ArithmeticSource, SmallBatch, false))
            std::abort();
    };

    BENCHMARK("Arithmetic - JIT - 1 execution incl. compile")
    {
        if (!execute_cold_batch(JitThreshold, ArithmeticSource, SmallBatch, true))
            std::abort();
    };

    BENCHMARK("Arithmetic - JIT - 100 executions incl. compile")
    {
        if (!execute_cold_batch(JitThreshold, ArithmeticSource, MediumBatch, true))
            std::abort();
    };

    BENCHMARK("Arithmetic - JIT - 1000 executions incl. compile")
    {
        if (!execute_cold_batch(JitThreshold, ArithmeticSource, LargeBatch, true))
            std::abort();
    };

    // --------------------------------------------------------
    // Numeric loops
    // --------------------------------------------------------

    BENCHMARK("Loop - interpreter - 100 executions")
    {
        if (!execute_cold_batch(InterpreterThreshold, LoopSource, MediumBatch, false))
            std::abort();
    };

    BENCHMARK("Loop - JIT - 1 execution incl. compile")
    {
        if (!execute_cold_batch(JitThreshold, LoopSource, SmallBatch, true))
            std::abort();
    };

    BENCHMARK("Loop - JIT - 100 executions incl. compile")
    {
        if (!execute_cold_batch(JitThreshold, LoopSource, MediumBatch, true))
            std::abort();
    };

    BENCHMARK("Loop - JIT - 1000 executions incl. compile")
    {
        if (!execute_cold_batch(JitThreshold, LoopSource, LargeBatch, true))
            std::abort();
    };

    // --------------------------------------------------------
    // Function calls
    // --------------------------------------------------------

    BENCHMARK("Function calls - interpreter - 100 executions")
    {
        if (!execute_cold_batch(InterpreterThreshold, FunctionCallSource, MediumBatch, false))
            std::abort();
    };

    BENCHMARK("Function calls - JIT - 1 execution incl. compile")
    {
        if (!execute_cold_batch(JitThreshold, FunctionCallSource, SmallBatch, true))
            std::abort();
    };

    BENCHMARK("Function calls - JIT - 100 executions incl. compile")
    {
        if (!execute_cold_batch(JitThreshold, FunctionCallSource, MediumBatch, true))
            std::abort();
    };

    BENCHMARK("Function calls - JIT - 1000 executions incl. compile")
    {
        if (!execute_cold_batch(JitThreshold, FunctionCallSource, LargeBatch, true))
            std::abort();
    };

    // --------------------------------------------------------
    // Tables
    // --------------------------------------------------------

    BENCHMARK("Tables - interpreter - 100 executions")
    {
        if (!execute_cold_batch(InterpreterThreshold, TableSource, MediumBatch, false))
            std::abort();
    };

    BENCHMARK("Tables - JIT - 1 execution incl. compile")
    {
        if (!execute_cold_batch(JitThreshold, TableSource, SmallBatch, true))
            std::abort();
    };

    BENCHMARK("Tables - JIT - 100 executions incl. compile")
    {
        if (!execute_cold_batch(JitThreshold, TableSource, MediumBatch, true))
            std::abort();
    };

    BENCHMARK("Tables - JIT - 1000 executions incl. compile")
    {
        if (!execute_cold_batch(JitThreshold, TableSource, LargeBatch, true))
            std::abort();
    };
}

TEST_CASE("Lua 5.0 CALL and RETURN benchmarks", "[benchmark][host50]")
{
    SECTION("OP_CALL - C function")
    {
        Lua50BenchmarkHost interpreter(InterpreterThreshold, CallCFunctionSource);
        Lua50BenchmarkHost jit(JitThreshold, CallCFunctionSource);

        REQUIRE(interpreter.valid());
        REQUIRE(jit.valid());

        REQUIRE(interpreter.execute());
        REQUIRE(jit.execute());
        REQUIRE(jit.jit_compilation_count() >= 1);

        BENCHMARK("OP_CALL C function - Interpreter")
        {
            interpreter.execute();
        };

        BENCHMARK("OP_CALL C function - JIT")
        {
            jit.execute();
        };
    }

    SECTION("OP_CALL + OP_RETURN - Lua function")
    {
        Lua50BenchmarkHost interpreter(InterpreterThreshold, CallLuaFunctionSource);
        Lua50BenchmarkHost jit(JitThreshold, CallLuaFunctionSource);

        REQUIRE(interpreter.valid());
        REQUIRE(jit.valid());

        REQUIRE(interpreter.execute());
        REQUIRE(jit.execute());
        REQUIRE(jit.jit_compilation_count() >= 2);

        BENCHMARK("Lua function calls - Interpreter")
        {
            interpreter.execute();
        };

        BENCHMARK("Lua function calls - JIT")
        {
            jit.execute();
        };
    }

    SECTION("OP_RETURN - top-level return")
    {
        Lua50BenchmarkHost interpreter(InterpreterThreshold, ReturnOnlySource);
        Lua50BenchmarkHost jit(JitThreshold, ReturnOnlySource);

        REQUIRE(interpreter.valid());
        REQUIRE(jit.valid());

        REQUIRE(interpreter.execute());
        REQUIRE(jit.execute());
        REQUIRE(jit.jit_compilation_count() >= 1);

        BENCHMARK("OP_RETURN - Interpreter")
        {
            interpreter.execute();
        };

        BENCHMARK("OP_RETURN - JIT")
        {
            jit.execute();
        };
    }
}