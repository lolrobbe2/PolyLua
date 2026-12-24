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

constexpr std::string_view TableWriteSource = R"lua(
    local values = {}

    for pass = 1, 20 do
        for i = 1, 1000 do
            values[i] = pass
        end
    end

    return
)lua";

constexpr std::string_view TableReadSource = R"lua(
    local values = {}

    -- Initial population.
    for i = 1, 1000 do
        values[i] = i
    end

    local sum = 0

    -- 20,000 GETTABLE operations.
    for pass = 1, 20 do
        for i = 1, 1000 do
            sum = sum + values[i]
        end
    end

    return sum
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

constexpr std::string_view        UpvalueSource    = R"lua(
local function make_reader(value)
    return function(n)
        local total = 0

        for i = 1, n do
            total = total + value
        end

        return total
    end
end

local reader = make_reader(3)
local sum = 0

for pass = 1, 100 do
    sum = sum + reader(1000)
end

return sum
)lua";
constexpr std::string_view OpenUpvalueSource = R"lua(
local captured = 3

local function sum(n)
    local total = 0

    for i = 1, n do
        total = total + captured
    end

    return total
end

return sum(10000)
)lua";

constexpr std::string_view ClosedUpvalueSource = R"lua(
local function make_sum(value)
    return function(n)
        local total = 0

        for i = 1, n do
            total = total + value
        end

        return total
    end
end

local sum = make_sum(3)

return sum(10000)
)lua";

constexpr std::string_view OpenSetUpvalueSource = R"lua(
local captured = 0

local function writer()
    for i = 1, 10000 do
        captured = i
    end

    return captured
end

return writer()
)lua";

constexpr std::string_view ClosedSetUpvalueSource = R"lua(
local function make_writer()
    local captured = 0

    return function()
        for i = 1, 10000 do
            captured = i
        end

        return captured
    end
end

local writer = make_writer()

return writer()
)lua";

constexpr std::string_view TestSource = R"lua(
local function exercise(flag, n)
    local total = 0

    for i = 1, n do
        if flag then
            total = total + 1
        else
            total = total - 1
        end
    end

    return total
end

return exercise(true, 10000) + exercise(false, 10000)
)lua";

constexpr std::string_view NumericCompareRegisterSource = R"lua(
local function compare(a, b, n)
    local total = 0

    for i = 1, n do
        if a == b then
            total = total + 1
        end

        if a < b then
            total = total + 1
        end

        if a <= b then
            total = total + 1
        end
    end

    return total
end

return compare(10, 20, 10000)
)lua";

constexpr std::string_view NumericCompareConstantSource = R"lua(
local function compare(value, n)
    local total = 0

    for i = 1, n do
        if value == 10 then
            total = total + 1
        end

        if value < 20 then
            total = total + 1
        end

        if value <= 10 then
            total = total + 1
        end
    end

    return total
end

return compare(10, 10000)
)lua";

constexpr std::string_view StringCompareSource = R"lua(
local function compare(a, b, n)
    local total = 0

    for i = 1, n do
        if a == b then
            total = total + 1
        end

        if a < b then
            total = total + 1
        end

        if a <= b then
            total = total + 1
        end
    end

    return total
end

return compare("alpha", "beta", 10000)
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

    // --------------------------------------------------------
    // Tables
    // --------------------------------------------------------

    BENCHMARK("Tables - interpreter - 100 executions")
    {
        if (!execute_cold_batch(InterpreterThreshold, TableSource, MediumBatch, false))
            std::abort();
    };

    BENCHMARK("Tables - interpreter - 1000 executions")
    {
        if (!execute_cold_batch(InterpreterThreshold, TableSource, LargeBatch, false))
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
TEST_CASE("Lua 5.0 host table read/write benchmarks", "[benchmark][host50]")
{
    SECTION("SETTABLE - 20,000 writes")
    {
        Lua50BenchmarkHost interpreter(InterpreterThreshold, TableWriteSource);

        Lua50BenchmarkHost jit(JitThreshold, TableWriteSource);

        REQUIRE(interpreter.valid());
        REQUIRE(jit.valid());

        REQUIRE(interpreter.execute());
        REQUIRE(jit.execute());

        REQUIRE(jit.jit_compilation_count() >= 1);

        BENCHMARK("SETTABLE - Interpreter")
        {
            interpreter.execute();
        };

        BENCHMARK("SETTABLE - JIT")
        {
            jit.execute();
        };
    }

    SECTION("GETTABLE - 20,000 reads")
    {
        Lua50BenchmarkHost interpreter(InterpreterThreshold, TableReadSource);

        Lua50BenchmarkHost jit(JitThreshold, TableReadSource);

        REQUIRE(interpreter.valid());
        REQUIRE(jit.valid());

        REQUIRE(interpreter.execute());
        REQUIRE(jit.execute());

        REQUIRE(jit.jit_compilation_count() >= 1);

        BENCHMARK("GETTABLE - Interpreter")
        {
            interpreter.execute();
        };

        BENCHMARK("GETTABLE - JIT")
        {
            jit.execute();
        };
    }
}
TEST_CASE("Lua 5.0 host upvalue benchmarks", "[benchmark][host50]")
{
    SECTION("GETUPVAL - open upvalue")
    {
        Lua50BenchmarkHost interpreter(InterpreterThreshold, OpenUpvalueSource);

        Lua50BenchmarkHost jit(JitThreshold, OpenUpvalueSource);

        REQUIRE(interpreter.valid());
        REQUIRE(jit.valid());

        REQUIRE(interpreter.execute());
        REQUIRE(jit.execute());

        // Main chunk + nested function.
        REQUIRE(jit.jit_compilation_count() >= 2);

        BENCHMARK("GETUPVAL - open - Interpreter")
        {
            interpreter.execute();
        };

        BENCHMARK("GETUPVAL - open - JIT")
        {
            jit.execute();
        };
    }

    SECTION("GETUPVAL - closed upvalue")
    {
        Lua50BenchmarkHost interpreter(InterpreterThreshold, ClosedUpvalueSource);

        Lua50BenchmarkHost jit(JitThreshold, ClosedUpvalueSource);

        REQUIRE(interpreter.valid());
        REQUIRE(jit.valid());

        REQUIRE(interpreter.execute());
        REQUIRE(jit.execute());

        // Ensure the nested function was compiled too.
        REQUIRE(jit.jit_compilation_count() >= 3);

        BENCHMARK("GETUPVAL - closed - Interpreter")
        {
            interpreter.execute();
        };

        BENCHMARK("GETUPVAL - closed - JIT")
        {
            jit.execute();
        };
    }
}

TEST_CASE("Lua 5.0 host SETUPVAL benchmarks", "[benchmark][host50]")
{
    SECTION("SETUPVAL - open upvalue")
    {
        Lua50BenchmarkHost interpreter(InterpreterThreshold, OpenSetUpvalueSource);

        Lua50BenchmarkHost jit(JitThreshold, OpenSetUpvalueSource);

        REQUIRE(interpreter.valid());
        REQUIRE(jit.valid());

        REQUIRE(interpreter.execute());
        REQUIRE(jit.execute());

        // Main chunk + writer function.
        REQUIRE(jit.jit_compilation_count() >= 2);

        BENCHMARK("SETUPVAL - open - Interpreter")
        {
            interpreter.execute();
        };

        BENCHMARK("SETUPVAL - open - JIT")
        {
            jit.execute();
        };
    }

    SECTION("SETUPVAL - closed upvalue")
    {
        Lua50BenchmarkHost interpreter(InterpreterThreshold, ClosedSetUpvalueSource);

        Lua50BenchmarkHost jit(JitThreshold, ClosedSetUpvalueSource);

        REQUIRE(interpreter.valid());
        REQUIRE(jit.valid());

        REQUIRE(interpreter.execute());
        REQUIRE(jit.execute());

        // Main chunk + make_writer + returned writer.
        REQUIRE(jit.jit_compilation_count() >= 3);

        BENCHMARK("SETUPVAL - closed - Interpreter")
        {
            interpreter.execute();
        };

        BENCHMARK("SETUPVAL - closed - JIT")
        {
            jit.execute();
        };
    }
}
TEST_CASE("Lua 5.0 host OP_TEST benchmarks", "[benchmark][host50]")
{
    Lua50BenchmarkHost interpreter(InterpreterThreshold, TestSource);
    Lua50BenchmarkHost jit(JitThreshold, TestSource);

    REQUIRE(interpreter.valid());
    REQUIRE(jit.valid());

    REQUIRE(interpreter.execute());
    REQUIRE(jit.execute());

    // Main chunk + exercise function.
    REQUIRE(jit.jit_compilation_count() >= 2);

    BENCHMARK("OP_TEST - Interpreter")
    {
        interpreter.execute();
    };

    BENCHMARK("OP_TEST - JIT")
    {
        jit.execute();
    };
}
TEST_CASE("Lua 5.0 host comparison benchmarks", "[benchmark][host50]")
{
    SECTION("Numeric comparisons - register/register")
    {
        Lua50BenchmarkHost interpreter(InterpreterThreshold, NumericCompareRegisterSource);

        Lua50BenchmarkHost jit(JitThreshold, NumericCompareRegisterSource);

        REQUIRE(interpreter.valid());
        REQUIRE(jit.valid());

        REQUIRE(interpreter.execute());
        REQUIRE(jit.execute());

        REQUIRE(jit.jit_compilation_count() >= 2);

        BENCHMARK("Numeric comparisons - registers - Interpreter")
        {
            interpreter.execute();
        };

        BENCHMARK("Numeric comparisons - registers - JIT")
        {
            jit.execute();
        };
    }

    SECTION("Numeric comparisons - register/constant")
    {
        Lua50BenchmarkHost interpreter(InterpreterThreshold, NumericCompareConstantSource);

        Lua50BenchmarkHost jit(JitThreshold, NumericCompareConstantSource);

        REQUIRE(interpreter.valid());
        REQUIRE(jit.valid());

        REQUIRE(interpreter.execute());
        REQUIRE(jit.execute());

        REQUIRE(jit.jit_compilation_count() >= 2);

        BENCHMARK("Numeric comparisons - constants - Interpreter")
        {
            interpreter.execute();
        };

        BENCHMARK("Numeric comparisons - constants - JIT")
        {
            jit.execute();
        };
    }

    SECTION("String comparisons - fallback")
    {
        Lua50BenchmarkHost interpreter(InterpreterThreshold, StringCompareSource);

        Lua50BenchmarkHost jit(JitThreshold, StringCompareSource);

        REQUIRE(interpreter.valid());
        REQUIRE(jit.valid());

        REQUIRE(interpreter.execute());
        REQUIRE(jit.execute());

        REQUIRE(jit.jit_compilation_count() >= 2);

        BENCHMARK("String comparisons - Interpreter")
        {
            interpreter.execute();
        };

        BENCHMARK("String comparisons - JIT")
        {
            jit.execute();
        };
    }
}