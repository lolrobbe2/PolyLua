#pragma once

#include <string_view>

namespace polylua::bench50::programs {

inline constexpr std::string_view Arithmetic = R"lua(
local a = 1.25
local b = 2.5
local c = 3.75
local result = a + b * c - a / b
benchmark_result = result
)lua";

inline constexpr std::string_view NumericLoop = R"lua(
local sum = 0
for i = 1, 1000 do
    sum = sum + i
end
benchmark_result = sum
)lua";

inline constexpr std::string_view FunctionCalls = R"lua(
local add

add = function(a, b)
    return a + b
end

local sum = 0
for i = 1, 500 do
    sum = add(sum, i)
end
benchmark_result = sum
)lua";

inline constexpr std::string_view TableMixed = R"lua(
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

inline constexpr std::string_view TableWrite = R"lua(
local values = {}
for pass = 1, 20 do
    for i = 1, 1000 do
        values[i] = pass
    end
end
return
)lua";

inline constexpr std::string_view TableRead = R"lua(
local values = {}
for i = 1, 1000 do
    values[i] = i
end

local sum = 0
for pass = 1, 20 do
    for i = 1, 1000 do
        sum = sum + values[i]
    end
end
return sum
)lua";

inline constexpr std::string_view CallCFunction = R"lua(
local fn = __polylua_bench_noop
for i = 1, 1000 do
    fn(i)
end
return
)lua";

inline constexpr std::string_view CallLuaFunction = R"lua(
local noop

noop = function()
    return
end

for i = 1, 1000 do
    noop()
end
return
)lua";

inline constexpr std::string_view ReturnOnly = R"lua(
return
)lua";

inline constexpr std::string_view OpenUpvalueRead = R"lua(
local captured = 3
local sum

sum = function(n)
    local total = 0
    for i = 1, n do
        total = total + captured
    end
    return total
end

return sum(10000)
)lua";

inline constexpr std::string_view ClosedUpvalueRead = R"lua(
local make_sum

make_sum = function(value)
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

inline constexpr std::string_view OpenUpvalueWrite = R"lua(
local captured = 0
local writer

writer = function()
    for i = 1, 10000 do
        captured = i
    end
    return captured
end

return writer()
)lua";

inline constexpr std::string_view ClosedUpvalueWrite = R"lua(
local make_writer

make_writer = function()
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

inline constexpr std::string_view Test = R"lua(
local exercise

exercise = function(flag, n)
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

inline constexpr std::string_view NumericCompareRegisters = R"lua(
local compare

compare = function(a, b, n)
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

inline constexpr std::string_view NumericCompareConstant = R"lua(
local compare

compare = function(value, n)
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

inline constexpr std::string_view StringCompare = R"lua(
local compare

compare = function(a, b, n)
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

} // namespace polylua::bench50::programs