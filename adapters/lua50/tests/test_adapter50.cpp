#include <catch2/catch_test_macros.hpp>
#include <core/lua50.hpp>
#include <core/polylua.hpp>

#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <variant>
#include <adapters/lua50/adapter_50.hpp>

namespace {
template <typename T>
bool contains_constant(const polylua::BytecodeChunk& chunk, const T& expected)
{
    for (const polylua::LuaConstant& constant : chunk.constants) {
        const T* value = std::get_if<T>(&constant);

        if (value != nullptr && *value == expected) {
            return true;
        }
    }

    return false;
}

// Test helper only. Execution still goes through the embedded Lua API
// and the host's actual lua_State.
int load_and_pcall(polylua::lua50::lua_State* L, const char* source)
{
    int status = polylua::lua50::luaL_loadbuffer(L, source, std::char_traits<char>::length(source),
                                                 "=polylua-test");

    if (status != 0) {
        return status;
    }

    return polylua::lua50::lua_pcall(L, 0, LUA_MULTRET, 0);
}
} // namespace

TEST_CASE("PolyLua Lua 5.0 host", "[host50]")
{
    using namespace polylua;

    // These tests only inspect bytecode. Do not trigger JIT profiling here.
    std::unique_ptr<ILuaHost> host =
        create_host(LuaVersion::Lua50, std::numeric_limits<uint32_t>::max());

    REQUIRE(host != nullptr);

    SECTION("Reports the correct Lua version")
    {
        CHECK(host->version() == LuaVersion::Lua50);
    }

    SECTION("Extracts bytecode from a valid Lua chunk")
    {
        const BytecodeChunk chunk = host->get_bytecode("local a = 1 + 2; return a");

        REQUIRE_FALSE(chunk.code.empty());

        CHECK(chunk.version == LuaVersion::Lua50);
        CHECK(chunk.max_stack > 0);
        CHECK(chunk.num_params == 0);
    }

    SECTION("Compiles an empty source chunk")
    {
        const BytecodeChunk chunk = host->get_bytecode("");

        REQUIRE_FALSE(chunk.code.empty());
        CHECK(chunk.version == LuaVersion::Lua50);
    }

    SECTION("Returns an empty chunk for a syntax error")
    {
        const BytecodeChunk chunk = host->get_bytecode("local a = 1 +");

        CHECK(chunk.code.empty());
    }

    SECTION("Can compile valid source after a syntax error")
    {
        const BytecodeChunk invalid = host->get_bytecode("local a = 1 +");

        CHECK(invalid.code.empty());

        const BytecodeChunk valid = host->get_bytecode("local a = 42; return a");

        REQUIRE_FALSE(valid.code.empty());
        CHECK(contains_constant(valid, 42.0));
    }

    SECTION("Extracts numeric constants")
    {
        const BytecodeChunk chunk = host->get_bytecode("local a = 123.5;"
                                                       "local b = 456.25;"
                                                       "return a, b");

        REQUIRE_FALSE(chunk.code.empty());

        CHECK(contains_constant(chunk, 123.5));
        CHECK(contains_constant(chunk, 456.25));
    }

    SECTION("Extracts string constants")
    {
        const BytecodeChunk chunk = host->get_bytecode("local message = 'Hello PolyLua';"
                                                       "return message");

        REQUIRE_FALSE(chunk.code.empty());

        CHECK(contains_constant(chunk, std::string("Hello PolyLua")));
    }

    SECTION("Extracts global names as string constants")
    {
        const BytecodeChunk chunk = host->get_bytecode("return math.abs(-10)");

        REQUIRE_FALSE(chunk.code.empty());

        CHECK(contains_constant(chunk, std::string("math")));
        CHECK(contains_constant(chunk, std::string("abs")));
        CHECK(contains_constant(chunk, 10.0));
    }

    SECTION("Compiles boolean and nil expressions")
    {
        const BytecodeChunk chunk = host->get_bytecode("local a = true;"
                                                       "local b = false;"
                                                       "local c = nil;"
                                                       "return a, b, c");

        REQUIRE_FALSE(chunk.code.empty());
        CHECK(chunk.max_stack >= 3);
    }

    SECTION("Extracts table-related constants")
    {
        const BytecodeChunk chunk = host->get_bytecode("local t = {};"
                                                       "t.name = 'poly';"
                                                       "return t.name");

        REQUIRE_FALSE(chunk.code.empty());

        CHECK(contains_constant(chunk, std::string("name")));
        CHECK(contains_constant(chunk, std::string("poly")));
    }

    SECTION("Extracts nested prototype upvalue metadata")
    {
        const BytecodeChunk chunk = host->get_bytecode(R"lua(
        local value = 42

        return function()
            return value
        end
    )lua");

        REQUIRE_FALSE(chunk.code.empty());

        REQUIRE(chunk.prototype_upvalue_counts.size() == 1);
        CHECK(chunk.prototype_upvalue_counts[0] == 1);
    }

    SECTION("Records a nested prototype with no upvalues")
    {
        constexpr char source[] = R"lua(
        return function(value)
            return value
        end
    )lua";

        Lua50Host* host50 = dynamic_cast<Lua50Host*>(host.get());
        REQUIRE(host50 != nullptr);

        std::string         error;
        const BytecodeChunk chunk = host50->get_bytecode(source, &error);

        INFO("Extraction error: " << error);
        INFO("Instruction count: " << chunk.code.size());
        INFO("Constant count: " << chunk.constants.size());
        INFO("Child prototype count: " << chunk.prototype_upvalue_counts.size());

        REQUIRE_FALSE(chunk.code.empty());
        REQUIRE(chunk.prototype_upvalue_counts.size() == 1);

        CHECK(chunk.prototype_upvalue_counts[0] == 0);
    }

    SECTION("Repeated extraction produces independent chunks")
    {
        const BytecodeChunk first = host->get_bytecode("local a = 10; return a");

        const BytecodeChunk second = host->get_bytecode("local b = 20; return b");

        REQUIRE_FALSE(first.code.empty());
        REQUIRE_FALSE(second.code.empty());

        CHECK(contains_constant(first, 10.0));
        CHECK_FALSE(contains_constant(first, 20.0));

        CHECK(contains_constant(second, 20.0));
        CHECK_FALSE(contains_constant(second, 10.0));
    }

    SECTION("Repeated extraction of the same source is stable")
    {
        const std::string source = "local message = 'stable';"
                                   "local value = 123.5;"
                                   "return message, value";

        const BytecodeChunk first  = host->get_bytecode(source);
        const BytecodeChunk second = host->get_bytecode(source);

        REQUIRE_FALSE(first.code.empty());
        REQUIRE_FALSE(second.code.empty());

        CHECK(first.version == second.version);
        CHECK(first.max_stack == second.max_stack);
        CHECK(first.num_params == second.num_params);
        CHECK(first.code == second.code);
        CHECK(first.constants == second.constants);

        CHECK(first.prototype_upvalue_counts == second.prototype_upvalue_counts);
    }
}

TEST_CASE("PolyLua Lua 5.0 VM execution", "[host50][vm50]")
{
    using namespace polylua;

    // Keep this test interpreter-only.
    std::unique_ptr<ILuaHost> host =
        create_host(LuaVersion::Lua50, std::numeric_limits<uint32_t>::max());

    REQUIRE(host != nullptr);

    lua50::lua_State* L = static_cast<lua50::lua_State*>(host->native_state());

    REQUIRE(L != nullptr);

    SECTION("Exposes the host-owned Lua state")
    {
        CHECK(host->native_state() == L);
    }

    SECTION("Executes arithmetic")
    {
        const int initial_top = lua50::lua_gettop(L);

        const int status = load_and_pcall(L, "return 1 + 2 * 3");

        REQUIRE(status == 0);

        REQUIRE(lua50::lua_gettop(L) - initial_top == 1);

        CHECK(lua50::lua_type(L, -1) == LUA_TNUMBER);
        CHECK(lua50::lua_tonumber(L, -1) == 7.0);

        lua50::lua_settop(L, initial_top);
    }

    SECTION("Executes a loop")
    {
        const int initial_top = lua50::lua_gettop(L);

        const int status = load_and_pcall(L,
                                          R"(
                local total = 0

                for i = 1, 5 do
                    total = total + i
                end

                return total
            )");

        REQUIRE(status == 0);
        REQUIRE(lua50::lua_gettop(L) - initial_top == 1);

        CHECK(lua50::lua_tonumber(L, -1) == 15.0);

        lua50::lua_settop(L, initial_top);
    }

    SECTION("Executes closures with upvalues")
    {
        const int initial_top = lua50::lua_gettop(L);

        const int status = load_and_pcall(L,
                                          R"(
                local captured = 40

                local function add(value)
                    return captured + value
                end

                return add(2)
            )");

        REQUIRE(status == 0);
        REQUIRE(lua50::lua_gettop(L) - initial_top == 1);

        CHECK(lua50::lua_tonumber(L, -1) == 42.0);

        lua50::lua_settop(L, initial_top);
    }

    SECTION("Executes table operations")
    {
        const int initial_top = lua50::lua_gettop(L);

        const int status = load_and_pcall(L,
                                          R"(
                local t = {}
                t.answer = 42
                return t.answer
            )");

        REQUIRE(status == 0);
        REQUIRE(lua50::lua_gettop(L) - initial_top == 1);

        CHECK(lua50::lua_tonumber(L, -1) == 42.0);

        lua50::lua_settop(L, initial_top);
    }

    SECTION("Reports Lua runtime errors")
    {
        const int initial_top = lua50::lua_gettop(L);

        const int status = load_and_pcall(L,
                                          R"(
                local value = nil
                return value()
            )");

        CHECK(status != 0);

        CHECK(lua50::lua_type(L, -1) == LUA_TSTRING);

        lua50::lua_settop(L, initial_top);
    }

    SECTION("Can execute again after a runtime error")
    {
        const int initial_top = lua50::lua_gettop(L);

        const int failed_status = load_and_pcall(L,
                                                 R"(
                local value = nil
                return value()
            )");

        CHECK(failed_status != 0);

        lua50::lua_settop(L, initial_top);

        const int successful_status = load_and_pcall(L, "return 42");

        REQUIRE(successful_status == 0);
        REQUIRE(lua50::lua_gettop(L) - initial_top == 1);

        CHECK(lua50::lua_tonumber(L, -1) == 42.0);

        lua50::lua_settop(L, initial_top);
    }

    SECTION("Executes multiple chunks on the same state")
    {
        const int initial_top = lua50::lua_gettop(L);

        int status = load_and_pcall(L, "return 10");

        REQUIRE(status == 0);
        REQUIRE(lua50::lua_gettop(L) - initial_top == 1);
        CHECK(lua50::lua_tonumber(L, -1) == 10.0);

        lua50::lua_settop(L, initial_top);

        status = load_and_pcall(L, "return 20");

        REQUIRE(status == 0);
        REQUIRE(lua50::lua_gettop(L) - initial_top == 1);
        CHECK(lua50::lua_tonumber(L, -1) == 20.0);

        lua50::lua_settop(L, initial_top);
    }
}

TEST_CASE("PolyLua Lua 5.0 JIT execution", "[host50][jit50]")
{
    using namespace polylua;

    SECTION("Compiles and executes a top-level chunk")
    {
        std::unique_ptr<ILuaHost> host = create_host(LuaVersion::Lua50, 1U);

        REQUIRE(host != nullptr);

        Lua50Host* host50 = dynamic_cast<Lua50Host*>(host.get());
        REQUIRE(host50 != nullptr);

        lua50::lua_State* L = static_cast<lua50::lua_State*>(host->native_state());

        REQUIRE(L != nullptr);

        const int initial_top = lua50::lua_gettop(L);

        const int status = load_and_pcall(L,
                                          R"lua(
                local a = 1
                local b = 2
                local c = 3

                return a + b * c
            )lua");

        REQUIRE(status == 0);
        REQUIRE(lua50::lua_gettop(L) - initial_top == 1);

        CHECK(lua50::lua_type(L, -1) == LUA_TNUMBER);
        CHECK(lua50::lua_tonumber(L, -1) == 7.0);

        // A threshold of 1 should compile the top-level chunk.
        CHECK(host50->successful_jit_compilations() == 1U);

        lua50::lua_settop(L, initial_top);
    }

    SECTION("Does not compile a function before its threshold")
    {
        std::unique_ptr<ILuaHost> host = create_host(LuaVersion::Lua50, 2U);

        REQUIRE(host != nullptr);

        Lua50Host* host50 = dynamic_cast<Lua50Host*>(host.get());
        REQUIRE(host50 != nullptr);

        lua50::lua_State* L = static_cast<lua50::lua_State*>(host->native_state());

        REQUIRE(L != nullptr);

        const int initial_top = lua50::lua_gettop(L);

        const int status = load_and_pcall(L,
                                          R"lua(
                local function add(a, b)
                    return a + b
                end

                return add(10, 20)
            )lua");

        REQUIRE(status == 0);
        REQUIRE(lua50::lua_gettop(L) - initial_top == 1);

        CHECK(lua50::lua_tonumber(L, -1) == 30.0);

        // The top-level chunk and add() are each invoked only once.
        CHECK(host50->successful_jit_compilations() == 0U);

        lua50::lua_settop(L, initial_top);
    }

    SECTION("Compiles a hot function after its threshold is reached")
    {
        std::unique_ptr<ILuaHost> host = create_host(LuaVersion::Lua50, 2U);

        REQUIRE(host != nullptr);

        Lua50Host* host50 = dynamic_cast<Lua50Host*>(host.get());
        REQUIRE(host50 != nullptr);

        lua50::lua_State* L = static_cast<lua50::lua_State*>(host->native_state());

        REQUIRE(L != nullptr);

        const int initial_top = lua50::lua_gettop(L);

        const int status = load_and_pcall(L,
                                          R"lua(
                local function add(a, b)
                    return a + b
                end

                local first = add(10, 20)
                local second = add(30, 40)

                return first, second
            )lua");

        REQUIRE(status == 0);
        REQUIRE(lua50::lua_gettop(L) - initial_top == 2);

        CHECK(lua50::lua_type(L, initial_top + 1) == LUA_TNUMBER);
        CHECK(lua50::lua_type(L, initial_top + 2) == LUA_TNUMBER);

        CHECK(lua50::lua_tonumber(L, initial_top + 1) == 30.0);
        CHECK(lua50::lua_tonumber(L, initial_top + 2) == 70.0);

        // The top-level chunk is only invoked once. The second invocation
        // of add() reaches the threshold and should compile it.
        CHECK(host50->successful_jit_compilations() == 1U);

        lua50::lua_settop(L, initial_top);
    }

    SECTION("Compiled code can call another Lua function")
    {
        std::unique_ptr<ILuaHost> host = create_host(LuaVersion::Lua50, 1U);

        REQUIRE(host != nullptr);

        Lua50Host* host50 = dynamic_cast<Lua50Host*>(host.get());
        REQUIRE(host50 != nullptr);

        lua50::lua_State* L = static_cast<lua50::lua_State*>(host->native_state());

        REQUIRE(L != nullptr);

        const int initial_top = lua50::lua_gettop(L);

        const int status = load_and_pcall(L,
                                          R"lua(
                local function add_one(value)
                    return value + 1
                end

                local function call_add(value)
                    return add_one(value)
                end

                return call_add(41)
            )lua");

        REQUIRE(status == 0);
        REQUIRE(lua50::lua_gettop(L) - initial_top == 1);

        CHECK(lua50::lua_type(L, -1) == LUA_TNUMBER);
        CHECK(lua50::lua_tonumber(L, -1) == 42.0);

        // The top-level chunk, call_add(), and add_one() should each
        // have been compiled on their first entry.
        CHECK(host50->successful_jit_compilations() == 3U);

        lua50::lua_settop(L, initial_top);
    }
}