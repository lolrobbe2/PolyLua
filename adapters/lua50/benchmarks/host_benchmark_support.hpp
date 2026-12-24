#pragma once

#include <adapters/lua50/adapter_50.hpp>
#include <catch2/catch_test_macros.hpp>
#include <core/polylua.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <memory>
#include <string_view>

#if __has_include(<translator/lua50/lua50_x86_translator_metrics.hpp>)
    #include <translator/lua50/lua50_x86_translator_metrics.hpp>
    #define POLYLUA_BENCH_HAS_COMPILE_METRICS 1
#else
    #define POLYLUA_BENCH_HAS_COMPILE_METRICS 0
#endif

namespace polylua::bench50 {

inline constexpr std::uint32_t InterpreterThreshold =
    std::numeric_limits<std::uint32_t>::max();

inline constexpr std::uint32_t JitThreshold = 1;

inline int benchmark_noop(lua50::lua_State*)
{
    return 0;
}

class Lua50BenchmarkHost final
{
public:
    Lua50BenchmarkHost(std::uint32_t threshold, std::string_view source)
        : host_(polylua::create_host(LuaVersion::Lua50, threshold))
    {
        if (host_ == nullptr)
            return;

        L_ = static_cast<lua50::lua_State*>(host_->native_state());
        if (L_ == nullptr)
            return;

        lua50::lua_pushcclosure(L_, &benchmark_noop, 0);
        lua_setglobal(L_, "__polylua_bench_noop");

        base_top_ = lua50::lua_gettop(L_);

        const int status = lua50::luaL_loadbuffer(
            L_,
            source.data(),
            source.size(),
            "=polylua-benchmark");

        if (status != 0)
        {
            lua50::lua_settop(L_, base_top_);
            return;
        }

        closure_index_ = lua50::lua_gettop(L_);
        valid_ = closure_index_ == base_top_ + 1;
    }

    Lua50BenchmarkHost(const Lua50BenchmarkHost&) = delete;
    Lua50BenchmarkHost& operator=(const Lua50BenchmarkHost&) = delete;
    Lua50BenchmarkHost(Lua50BenchmarkHost&&) = delete;
    Lua50BenchmarkHost& operator=(Lua50BenchmarkHost&&) = delete;

    [[nodiscard]] bool valid() const noexcept
    {
        return valid_;
    }

    // Reuses the loaded top-level closure. Each pcall gets a fresh call frame,
    // while host creation, parsing and bytecode loading stay outside hot tests.
    [[nodiscard]] bool execute(std::size_t repetitions = 1)
    {
        if (!valid_ || L_ == nullptr)
            return false;

        for (std::size_t i = 0; i < repetitions; ++i)
        {
            lua50::lua_pushvalue(L_, closure_index_);

            const int status = lua50::lua_pcall(L_, 0, 0, 0);
            if (status != 0)
            {
                lua50::lua_settop(L_, closure_index_);
                return false;
            }

            // Keep the fixture stack shape stable across samples.
            if (lua50::lua_gettop(L_) != closure_index_)
            {
                lua50::lua_settop(L_, closure_index_);
                return false;
            }
        }

        return true;
    }

    [[nodiscard]] std::size_t jit_compilation_count() const noexcept
    {
        const Lua50Host* host50 =
            dynamic_cast<const Lua50Host*>(host_.get());

        return host50 != nullptr ? host50->jit_compilation_count() : 0;
    }

private:
    std::unique_ptr<ILuaHost> host_;
    lua50::lua_State* L_ = nullptr;

    int base_top_ = 0;
    int closure_index_ = 0;
    bool valid_ = false;
};

inline void prepare_host(
    Lua50BenchmarkHost& host,
    bool expect_jit,
    std::size_t minimum_compilations = 1)
{
    REQUIRE(host.valid());

    // The first execution triggers compilation when the threshold is one.
    // Additional warmups reduce one-time allocator/cache effects.
    REQUIRE(host.execute(3));

    const std::size_t compilations = host.jit_compilation_count();
    if (expect_jit)
        REQUIRE(compilations >= minimum_compilations);
    else
        REQUIRE(compilations == 0);
}

inline void execute_or_abort(Lua50BenchmarkHost& host) noexcept
{
    if (!host.execute())
        std::abort();
}

// Measures a fresh host plus source loading, the first execution (and JIT
// compilation when enabled), followed by repetitions - 1 executions on the
// same warmed host. This preserves the old amortization scenarios with an
// accurate label; it is not a compile-only measurement.
inline bool execute_cold_batch(
    std::uint32_t threshold,
    std::string_view source,
    std::size_t repetitions,
    bool expect_jit)
{
    if (repetitions == 0)
        return false;

    Lua50BenchmarkHost host(threshold, source);
    if (!host.valid() || !host.execute())
        return false;

    const std::size_t compilations = host.jit_compilation_count();
    if (expect_jit ? compilations == 0 : compilations != 0)
        return false;

    return repetitions == 1 || host.execute(repetitions - 1);
}

inline void execute_cold_batch_or_abort(
    std::uint32_t threshold,
    std::string_view source,
    std::size_t repetitions,
    bool expect_jit) noexcept
{
    if (!execute_cold_batch(threshold, source, repetitions, expect_jit))
        std::abort();
}

struct ColdHostSample
{
    bool valid = false;
    std::size_t jit_compilations = 0;
    std::uint64_t host_prepare_nanoseconds = 0;
    std::uint64_t first_execute_nanoseconds = 0;
#if POLYLUA_BENCH_HAS_COMPILE_METRICS
    Lua50CompileMetrics compile_metrics{};
#endif
};

// This is intentionally an end-to-end cold-host measurement: it includes
// host/state construction, luaL_loadbuffer, first execution, JIT compilation
// (when enabled), and host destruction. The translator's optional metrics
// separate emission/finalization/install time from this wall-clock duration.
inline ColdHostSample run_cold_host(
    std::uint32_t threshold,
    std::string_view source,
    bool expect_jit)
{
    using Clock = std::chrono::steady_clock;

    ColdHostSample sample{};

    const auto prepare_start = Clock::now();
    Lua50BenchmarkHost host(threshold, source);
    const auto execute_start = Clock::now();

    sample.host_prepare_nanoseconds = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            execute_start - prepare_start).count());

    if (!host.valid() || !host.execute())
        return sample;

    const auto execute_end = Clock::now();

    sample.first_execute_nanoseconds = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            execute_end - execute_start).count());

    sample.jit_compilations = host.jit_compilation_count();
    sample.valid = expect_jit
        ? sample.jit_compilations != 0
        : sample.jit_compilations == 0;

#if POLYLUA_BENCH_HAS_COMPILE_METRICS
    if (expect_jit)
        sample.compile_metrics = last_lua50_compile_metrics();
#endif

    return sample;
}

} // namespace polylua::bench50

#undef POLYLUA_BENCH_HAS_COMPILE_METRICS
