#include "host_benchmark_programs.hpp"
#include "host_benchmark_support.hpp"

#include <catch2/benchmark/catch_benchmark.hpp>

#include <cinttypes>
#include <cstdio>

namespace polylua::bench50 {
namespace {

void print_cold_sample(const char* label, const ColdHostSample& sample)
{
    std::printf("\n[%s]\n", label);
    std::printf("host create + Lua load: %" PRIu64 " ns\n",
                sample.host_prepare_nanoseconds);
    std::printf("first execute wall time: %" PRIu64 " ns\n",
                sample.first_execute_nanoseconds);
    std::printf("JIT compilations: %zu\n", sample.jit_compilations);

#if __has_include(<translator/lua50/lua50_x86_translator_metrics.hpp>)
    std::printf("translator bytecode instructions: %zu\n",
                sample.compile_metrics.bytecode_instruction_count);
    std::printf("code emission: %" PRIu64 " ns\n",
                sample.compile_metrics.emission_nanoseconds);
    std::printf("finalization: %" PRIu64 " ns\n",
                sample.compile_metrics.finalize_nanoseconds);
    std::printf("JIT installation: %" PRIu64 " ns\n",
                sample.compile_metrics.install_nanoseconds);
    std::printf("translator compile total: %" PRIu64 " ns\n",
                sample.compile_metrics.total_nanoseconds);
    std::printf("text bytes: %zu\n",
                sample.compile_metrics.text_section_bytes);
    std::printf("address table bytes: %zu\n",
                sample.compile_metrics.address_table_bytes);
    std::printf("total code bytes: %zu\n",
                sample.compile_metrics.total_code_bytes);
#else
    std::printf("translator stage metrics: unavailable (metrics header not found)\n");
#endif
}

void run_cold_or_abort(
    std::uint32_t threshold,
    std::string_view source,
    bool expect_jit)
{
    const ColdHostSample sample =
        run_cold_host(threshold, source, expect_jit);

    if (!sample.valid)
        std::abort();
}

} // namespace

TEST_CASE("Lua 5.0 cold host startup and first execution", "[benchmark][host50][cold]")
{
    const ColdHostSample interpreter_sample =
        run_cold_host(InterpreterThreshold, programs::Arithmetic, false);
    const ColdHostSample jit_sample =
        run_cold_host(JitThreshold, programs::Arithmetic, true);

    REQUIRE(interpreter_sample.valid);
    REQUIRE(jit_sample.valid);

    // This diagnostic is deliberately outside Catch2's timed region.
    print_cold_sample("Interpreter / arithmetic", interpreter_sample);
    print_cold_sample("JIT / arithmetic", jit_sample);

    BENCHMARK("Arithmetic / cold interpreter host + load + first execution")
    {
        run_cold_or_abort(InterpreterThreshold, programs::Arithmetic, false);
    };

    BENCHMARK("Arithmetic / cold JIT host + load + compile + first execution")
    {
        run_cold_or_abort(JitThreshold, programs::Arithmetic, true);
    };
}

TEST_CASE("Lua 5.0 cold JIT compilation by workload", "[benchmark][host50][cold][compile]")
{
    const ColdHostSample arithmetic_sample =
        run_cold_host(JitThreshold, programs::Arithmetic, true);
    const ColdHostSample loop_sample =
        run_cold_host(JitThreshold, programs::NumericLoop, true);

    REQUIRE(arithmetic_sample.valid);
    REQUIRE(loop_sample.valid);

    print_cold_sample("Arithmetic / one top-level chunk", arithmetic_sample);
    print_cold_sample("Numeric loop / one top-level chunk", loop_sample);

    BENCHMARK("JIT cold compile + first execution / arithmetic")
    {
        run_cold_or_abort(JitThreshold, programs::Arithmetic, true);
    };

    BENCHMARK("JIT cold compile + first execution / numeric loop")
    {
        run_cold_or_abort(JitThreshold, programs::NumericLoop, true);
    };
}

} // namespace polylua::bench50
