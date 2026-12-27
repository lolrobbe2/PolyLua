
#include "host_benchmark_programs.hpp"
#include "host_benchmark_support.hpp"

#include <chrono>
#include <cstddef>
#include <iostream>
#include <utility>

namespace polylua::bench50 {

namespace {

template <typename Work>
void measure_cold_once(const char* name, Work&& work)
{
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

    std::forward<Work>(work)();

    const std::chrono::steady_clock::time_point finish = std::chrono::steady_clock::now();

    const std::chrono::duration<double, std::milli> elapsed = finish - start;

    std::cout << name << ": " << elapsed.count() << " ms\n";
}

} // namespace

TEST_CASE("Lua 5.0 execution amortization benchmarks", "[benchmark][host50][amortization]")
{
    constexpr std::size_t OneExecution       = 1;
    constexpr std::size_t HundredExecutions  = 100;
    constexpr std::size_t ThousandExecutions = 1000;

    SECTION("Arithmetic")
    {
        measure_cold_once("Arithmetic / cold interpreter host + load + 1 execution", [] {
            execute_cold_batch_or_abort(InterpreterThreshold, programs::Arithmetic, OneExecution,
                                        false);
        });

        measure_cold_once("Arithmetic / cold JIT host + load + compile + 1 execution", [] {
            execute_cold_batch_or_abort(JitThreshold, programs::Arithmetic, OneExecution, true);
        });

        measure_cold_once("Arithmetic / cold JIT host + load + compile + 100 executions", [] {
            execute_cold_batch_or_abort(JitThreshold, programs::Arithmetic, HundredExecutions,
                                        true);
        });

        measure_cold_once("Arithmetic / cold JIT host + load + compile + 1,000 executions", [] {
            execute_cold_batch_or_abort(JitThreshold, programs::Arithmetic, ThousandExecutions,
                                        true);
        });
    }

    SECTION("Numeric loop")
    {
        measure_cold_once("Numeric loop / cold interpreter host + load + 100 executions", [] {
            execute_cold_batch_or_abort(InterpreterThreshold, programs::NumericLoop,
                                        HundredExecutions, false);
        });

        measure_cold_once("Numeric loop / cold JIT host + load + compile + 1 execution", [] {
            execute_cold_batch_or_abort(JitThreshold, programs::NumericLoop, OneExecution, true);
        });

        measure_cold_once("Numeric loop / cold JIT host + load + compile + 100 executions", [] {
            execute_cold_batch_or_abort(JitThreshold, programs::NumericLoop, HundredExecutions,
                                        true);
        });

        measure_cold_once("Numeric loop / cold JIT host + load + compile + 1,000 executions", [] {
            execute_cold_batch_or_abort(JitThreshold, programs::NumericLoop, ThousandExecutions,
                                        true);
        });
    }

    SECTION("Function calls")
    {
        measure_cold_once("Function calls / cold interpreter host + load + 100 executions", [] {
            execute_cold_batch_or_abort(InterpreterThreshold, programs::FunctionCalls,
                                        HundredExecutions, false);
        });

        measure_cold_once("Function calls / cold JIT host + load + compile + 1 execution", [] {
            execute_cold_batch_or_abort(JitThreshold, programs::FunctionCalls, OneExecution, true);
        });

        measure_cold_once("Function calls / cold JIT host + load + compile + 100 executions", [] {
            execute_cold_batch_or_abort(JitThreshold, programs::FunctionCalls, HundredExecutions,
                                        true);
        });

        measure_cold_once("Function calls / cold JIT host + load + compile + 1,000 executions", [] {
            execute_cold_batch_or_abort(JitThreshold, programs::FunctionCalls, ThousandExecutions,
                                        true);
        });
    }

    SECTION("Tables")
    {
        measure_cold_once("Tables / cold interpreter host + load + 100 executions", [] {
            execute_cold_batch_or_abort(InterpreterThreshold, programs::TableMixed,
                                        HundredExecutions, false);
        });

        measure_cold_once("Tables / cold interpreter host + load + 1,000 executions", [] {
            execute_cold_batch_or_abort(InterpreterThreshold, programs::TableMixed,
                                        ThousandExecutions, false);
        });

        measure_cold_once("Tables / cold JIT host + load + compile + 1 execution", [] {
            execute_cold_batch_or_abort(JitThreshold, programs::TableMixed, OneExecution, true);
        });

        measure_cold_once("Tables / cold JIT host + load + compile + 100 executions", [] {
            execute_cold_batch_or_abort(JitThreshold, programs::TableMixed, HundredExecutions,
                                        true);
        });

        measure_cold_once("Tables / cold JIT host + load + compile + 1,000 executions", [] {
            execute_cold_batch_or_abort(JitThreshold, programs::TableMixed, ThousandExecutions,
                                        true);
        });
    }
}

} // namespace polylua::bench50
