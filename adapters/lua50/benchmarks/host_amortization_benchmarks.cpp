#include "host_benchmark_programs.hpp"
#include "host_benchmark_support.hpp"

#include <catch2/benchmark/catch_benchmark.hpp>

namespace polylua::bench50 {

TEST_CASE("Lua 5.0 execution amortization benchmarks", "[benchmark][host50][amortization]")
{
    constexpr std::size_t OneExecution = 1;
    constexpr std::size_t HundredExecutions = 100;
    constexpr std::size_t ThousandExecutions = 1000;

    SECTION("Arithmetic")
    {
        BENCHMARK("Arithmetic / cold interpreter host + load + 1 execution")
        {
            execute_cold_batch_or_abort(
                InterpreterThreshold, programs::Arithmetic, OneExecution, false);
        };

        BENCHMARK("Arithmetic / cold JIT host + load + compile + 1 execution")
        {
            execute_cold_batch_or_abort(
                JitThreshold, programs::Arithmetic, OneExecution, true);
        };

        BENCHMARK("Arithmetic / cold JIT host + load + compile + 100 executions")
        {
            execute_cold_batch_or_abort(
                JitThreshold, programs::Arithmetic, HundredExecutions, true);
        };

        BENCHMARK("Arithmetic / cold JIT host + load + compile + 1,000 executions")
        {
            execute_cold_batch_or_abort(
                JitThreshold, programs::Arithmetic, ThousandExecutions, true);
        };
    }

    SECTION("Numeric loop")
    {
        BENCHMARK("Numeric loop / cold interpreter host + load + 100 executions")
        {
            execute_cold_batch_or_abort(
                InterpreterThreshold, programs::NumericLoop, HundredExecutions, false);
        };

        BENCHMARK("Numeric loop / cold JIT host + load + compile + 1 execution")
        {
            execute_cold_batch_or_abort(
                JitThreshold, programs::NumericLoop, OneExecution, true);
        };

        BENCHMARK("Numeric loop / cold JIT host + load + compile + 100 executions")
        {
            execute_cold_batch_or_abort(
                JitThreshold, programs::NumericLoop, HundredExecutions, true);
        };

        BENCHMARK("Numeric loop / cold JIT host + load + compile + 1,000 executions")
        {
            execute_cold_batch_or_abort(
                JitThreshold, programs::NumericLoop, ThousandExecutions, true);
        };
    }

    SECTION("Function calls")
    {
        BENCHMARK("Function calls / cold interpreter host + load + 100 executions")
        {
            execute_cold_batch_or_abort(
                InterpreterThreshold, programs::FunctionCalls, HundredExecutions, false);
        };

        BENCHMARK("Function calls / cold JIT host + load + compile + 1 execution")
        {
            execute_cold_batch_or_abort(
                JitThreshold, programs::FunctionCalls, OneExecution, true);
        };

        BENCHMARK("Function calls / cold JIT host + load + compile + 100 executions")
        {
            execute_cold_batch_or_abort(
                JitThreshold, programs::FunctionCalls, HundredExecutions, true);
        };

        BENCHMARK("Function calls / cold JIT host + load + compile + 1,000 executions")
        {
            execute_cold_batch_or_abort(
                JitThreshold, programs::FunctionCalls, ThousandExecutions, true);
        };
    }

    SECTION("Tables")
    {
        BENCHMARK("Tables / cold interpreter host + load + 100 executions")
        {
            execute_cold_batch_or_abort(
                InterpreterThreshold, programs::TableMixed, HundredExecutions, false);
        };

        BENCHMARK("Tables / cold interpreter host + load + 1,000 executions")
        {
            execute_cold_batch_or_abort(
                InterpreterThreshold, programs::TableMixed, ThousandExecutions, false);
        };

        BENCHMARK("Tables / cold JIT host + load + compile + 1 execution")
        {
            execute_cold_batch_or_abort(
                JitThreshold, programs::TableMixed, OneExecution, true);
        };

        BENCHMARK("Tables / cold JIT host + load + compile + 100 executions")
        {
            execute_cold_batch_or_abort(
                JitThreshold, programs::TableMixed, HundredExecutions, true);
        };

        BENCHMARK("Tables / cold JIT host + load + compile + 1,000 executions")
        {
            execute_cold_batch_or_abort(
                JitThreshold, programs::TableMixed, ThousandExecutions, true);
        };
    }
}

} // namespace polylua::bench50
