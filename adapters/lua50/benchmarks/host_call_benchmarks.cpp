#include "host_benchmark_programs.hpp"
#include "host_benchmark_support.hpp"

#include <catch2/benchmark/catch_benchmark.hpp>

namespace polylua::bench50 {

TEST_CASE("Lua 5.0 Lua function call execution benchmarks", "[benchmark][host50][calls][execution]")
{
    Lua50BenchmarkHost interpreter(InterpreterThreshold, programs::FunctionCalls);
    Lua50BenchmarkHost jit(JitThreshold, programs::FunctionCalls);

    prepare_host(interpreter, false);
    prepare_host(jit, true, 2);

    BENCHMARK("500 Lua arithmetic calls / interpreter / hot")
    {
        execute_or_abort(interpreter);
    };

    BENCHMARK("500 Lua arithmetic calls / JIT / hot")
    {
        execute_or_abort(jit);
    };
}

TEST_CASE("Lua 5.0 OP_CALL and OP_RETURN execution benchmarks", "[benchmark][host50][calls][execution]")
{
    SECTION("C function")
    {
        Lua50BenchmarkHost interpreter(InterpreterThreshold, programs::CallCFunction);
        Lua50BenchmarkHost jit(JitThreshold, programs::CallCFunction);

        prepare_host(interpreter, false);
        prepare_host(jit, true);

        BENCHMARK("1,000 C calls / interpreter / hot")
        {
            execute_or_abort(interpreter);
        };

        BENCHMARK("1,000 C calls / JIT / hot")
        {
            execute_or_abort(jit);
        };
    }

    SECTION("Lua function")
    {
        Lua50BenchmarkHost interpreter(InterpreterThreshold, programs::CallLuaFunction);
        Lua50BenchmarkHost jit(JitThreshold, programs::CallLuaFunction);

        prepare_host(interpreter, false);
        prepare_host(jit, true, 2);

        BENCHMARK("1,000 Lua noop calls / interpreter / hot")
        {
            execute_or_abort(interpreter);
        };

        BENCHMARK("1,000 Lua noop calls / JIT / hot")
        {
            execute_or_abort(jit);
        };
    }

    SECTION("Top-level return")
    {
        Lua50BenchmarkHost interpreter(InterpreterThreshold, programs::ReturnOnly);
        Lua50BenchmarkHost jit(JitThreshold, programs::ReturnOnly);

        prepare_host(interpreter, false);
        prepare_host(jit, true);

        BENCHMARK("OP_RETURN / interpreter / hot")
        {
            execute_or_abort(interpreter);
        };

        BENCHMARK("OP_RETURN / JIT / hot")
        {
            execute_or_abort(jit);
        };
    }
}

} // namespace polylua::bench50
