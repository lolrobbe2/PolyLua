#include "host_benchmark_programs.hpp"
#include "host_benchmark_support.hpp"

#include <catch2/benchmark/catch_benchmark.hpp>

namespace polylua::bench50 {

TEST_CASE("Lua 5.0 table mixed execution benchmarks", "[benchmark][host50][tables][execution]")
{
    Lua50BenchmarkHost interpreter(InterpreterThreshold, programs::TableMixed);
    Lua50BenchmarkHost jit(JitThreshold, programs::TableMixed);

    prepare_host(interpreter, false);
    prepare_host(jit, true);

    BENCHMARK("Table build + 500 reads / interpreter / hot")
    {
        execute_or_abort(interpreter);
    };

    BENCHMARK("Table build + 500 reads / JIT / hot")
    {
        execute_or_abort(jit);
    };
}

TEST_CASE("Lua 5.0 table read/write execution benchmarks", "[benchmark][host50][tables][execution]")
{
    SECTION("SETTABLE")
    {
        Lua50BenchmarkHost interpreter(InterpreterThreshold, programs::TableWrite);
        Lua50BenchmarkHost jit(JitThreshold, programs::TableWrite);

        prepare_host(interpreter, false);
        prepare_host(jit, true);

        BENCHMARK("SETTABLE / 20,000 writes / interpreter / hot")
        {
            execute_or_abort(interpreter);
        };

        BENCHMARK("SETTABLE / 20,000 writes / JIT / hot")
        {
            execute_or_abort(jit);
        };
    }

    SECTION("GETTABLE")
    {
        Lua50BenchmarkHost interpreter(InterpreterThreshold, programs::TableRead);
        Lua50BenchmarkHost jit(JitThreshold, programs::TableRead);

        prepare_host(interpreter, false);
        prepare_host(jit, true);

        BENCHMARK("GETTABLE / 20,000 reads / interpreter / hot")
        {
            execute_or_abort(interpreter);
        };

        BENCHMARK("GETTABLE / 20,000 reads / JIT / hot")
        {
            execute_or_abort(jit);
        };
    }
}

} // namespace polylua::bench50
