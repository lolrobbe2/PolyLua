#include "host_benchmark_programs.hpp"
#include "host_benchmark_support.hpp"

#include <catch2/benchmark/catch_benchmark.hpp>

namespace polylua::bench50 {

TEST_CASE("Lua 5.0 compute execution benchmarks", "[benchmark][host50][execution]")
{
    Lua50BenchmarkHost interpreter(InterpreterThreshold, programs::Arithmetic);
    Lua50BenchmarkHost jit(JitThreshold, programs::Arithmetic);

    prepare_host(interpreter, false);
    prepare_host(jit, true);

    BENCHMARK("Arithmetic / interpreter / hot")
    {
        execute_or_abort(interpreter);
    };

    BENCHMARK("Arithmetic / JIT / hot")
    {
        execute_or_abort(jit);
    };
}

TEST_CASE("Lua 5.0 numeric loop execution benchmarks", "[benchmark][host50][execution]")
{
    Lua50BenchmarkHost interpreter(InterpreterThreshold, programs::NumericLoop);
    Lua50BenchmarkHost jit(JitThreshold, programs::NumericLoop);

    prepare_host(interpreter, false);
    prepare_host(jit, true);

    BENCHMARK("Numeric loop (1,000 iterations) / interpreter / hot")
    {
        execute_or_abort(interpreter);
    };

    BENCHMARK("Numeric loop (1,000 iterations) / JIT / hot")
    {
        execute_or_abort(jit);
    };
}

TEST_CASE("Lua 5.0 OP_TEST execution benchmarks", "[benchmark][host50][execution]")
{
    Lua50BenchmarkHost interpreter(InterpreterThreshold, programs::Test);
    Lua50BenchmarkHost jit(JitThreshold, programs::Test);

    prepare_host(interpreter, false);
    prepare_host(jit, true, 2);

    BENCHMARK("OP_TEST / interpreter / hot")
    {
        execute_or_abort(interpreter);
    };

    BENCHMARK("OP_TEST / JIT / hot")
    {
        execute_or_abort(jit);
    };
}

} // namespace polylua::bench50
