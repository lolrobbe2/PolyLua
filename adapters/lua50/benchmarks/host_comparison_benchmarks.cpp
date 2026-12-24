#include "host_benchmark_programs.hpp"
#include "host_benchmark_support.hpp"

#include <catch2/benchmark/catch_benchmark.hpp>

namespace polylua::bench50 {

TEST_CASE("Lua 5.0 numeric comparison execution benchmarks", "[benchmark][host50][comparisons][execution]")
{
    SECTION("Register/register")
    {
        Lua50BenchmarkHost interpreter(InterpreterThreshold, programs::NumericCompareRegisters);
        Lua50BenchmarkHost jit(JitThreshold, programs::NumericCompareRegisters);

        prepare_host(interpreter, false);
        prepare_host(jit, true, 2);

        BENCHMARK("Numeric comparisons / register-register / interpreter / hot")
        {
            execute_or_abort(interpreter);
        };

        BENCHMARK("Numeric comparisons / register-register / JIT / hot")
        {
            execute_or_abort(jit);
        };
    }

    SECTION("Register/constant")
    {
        Lua50BenchmarkHost interpreter(InterpreterThreshold, programs::NumericCompareConstant);
        Lua50BenchmarkHost jit(JitThreshold, programs::NumericCompareConstant);

        prepare_host(interpreter, false);
        prepare_host(jit, true, 2);

        BENCHMARK("Numeric comparisons / register-constant / interpreter / hot")
        {
            execute_or_abort(interpreter);
        };

        BENCHMARK("Numeric comparisons / register-constant / JIT / hot")
        {
            execute_or_abort(jit);
        };
    }
}

TEST_CASE("Lua 5.0 string comparison execution benchmarks", "[benchmark][host50][comparisons][execution]")
{
    Lua50BenchmarkHost interpreter(InterpreterThreshold, programs::StringCompare);
    Lua50BenchmarkHost jit(JitThreshold, programs::StringCompare);

    prepare_host(interpreter, false);
    prepare_host(jit, true, 2);

    BENCHMARK("String comparisons / interpreter / hot")
    {
        execute_or_abort(interpreter);
    };

    BENCHMARK("String comparisons / JIT / hot")
    {
        execute_or_abort(jit);
    };
}

} // namespace polylua::bench50
