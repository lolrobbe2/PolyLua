#include "lua50_runtime_target.hpp"

#include "../lua/lua_script_runner.hpp"

namespace polylua::runtime::targets
{
namespace
{
const RuntimeTargetMetadata lua50_metadata{
    "lua50-x64",
    "lua50",
    "lua50-x64-asmjit",
    "5.0",
    "LUA_PATH",
    "LUA_CPATH"
};
}

const RuntimeTargetMetadata& Lua50RuntimeTarget::metadata() const noexcept
{
    return lua50_metadata;
}

int Lua50RuntimeTarget::run_file(
    const std::filesystem::path& script_path,
    std::uint32_t jit_threshold,
    std::ostream& output,
    std::ostream& error) const
{
    lua::LuaScriptRunner runner;
    lua::ScriptRunOptions options;
    options.jit_threshold = jit_threshold;
    return runner.run_file(script_path, options, output, error);
}
} // namespace polylua::runtime::targets
