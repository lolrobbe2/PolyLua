#include "host_benchmark_programs.hpp"
#include "host_benchmark_support.hpp"

#include <catch2/benchmark/catch_benchmark.hpp>

namespace polylua::bench50 {

TEST_CASE("Lua 5.0 GETUPVAL execution benchmarks", "[benchmark][host50][upvalues][execution]")
{
    SECTION("Open upvalue")
    {
        Lua50BenchmarkHost interpreter(InterpreterThreshold, programs::OpenUpvalueRead);
        Lua50BenchmarkHost jit(JitThreshold, programs::OpenUpvalueRead);

        prepare_host(interpreter, false);
        prepare_host(jit, true, 2);

        BENCHMARK("GETUPVAL / open / interpreter / hot")
        {
            execute_or_abort(interpreter);
        };

        BENCHMARK("GETUPVAL / open / JIT / hot")
        {
            execute_or_abort(jit);
        };
    }

    SECTION("Closed upvalue")
    {
        Lua50BenchmarkHost interpreter(InterpreterThreshold, programs::ClosedUpvalueRead);
        Lua50BenchmarkHost jit(JitThreshold, programs::ClosedUpvalueRead);

        prepare_host(interpreter, false);
        prepare_host(jit, true, 3);

        BENCHMARK("GETUPVAL / closed / interpreter / hot")
        {
            execute_or_abort(interpreter);
        };

        BENCHMARK("GETUPVAL / closed / JIT / hot")
        {
            execute_or_abort(jit);
        };
    }
}

TEST_CASE("Lua 5.0 SETUPVAL execution benchmarks", "[benchmark][host50][upvalues][execution]")
{
    SECTION("Open upvalue")
    {
        Lua50BenchmarkHost interpreter(InterpreterThreshold, programs::OpenUpvalueWrite);
        Lua50BenchmarkHost jit(JitThreshold, programs::OpenUpvalueWrite);

        prepare_host(interpreter, false);
        prepare_host(jit, true, 2);

        BENCHMARK("SETUPVAL / open / interpreter / hot")
        {
            execute_or_abort(interpreter);
        };

        BENCHMARK("SETUPVAL / open / JIT / hot")
        {
            execute_or_abort(jit);
        };
    }

    SECTION("Closed upvalue")
    {
        Lua50BenchmarkHost interpreter(InterpreterThreshold, programs::ClosedUpvalueWrite);
        Lua50BenchmarkHost jit(JitThreshold, programs::ClosedUpvalueWrite);

        prepare_host(interpreter, false);
        prepare_host(jit, true, 3);

        BENCHMARK("SETUPVAL / closed / interpreter / hot")
        {
            execute_or_abort(interpreter);
        };

        BENCHMARK("SETUPVAL / closed / JIT / hot")
        {
            execute_or_abort(jit);
        };
    }
}

} // namespace polylua::bench50
