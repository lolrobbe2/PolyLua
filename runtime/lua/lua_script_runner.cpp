#include "lua_script_runner.hpp"

#include <adapters/lua50/adapter_50.hpp>
#include <core/polylua.hpp>

#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace polylua::runtime::lua
{
int LuaScriptRunner::run_file(
    const std::filesystem::path& script_path,
    const ScriptRunOptions& options,
    std::ostream& output,
    std::ostream& error) const
{
    std::ifstream input(script_path, std::ios::binary);
    if (!input)
    {
        error << "Unable to open Lua script: " << script_path.string() << '\n';
        return 2;
    }

    const std::string source = std::string(
        std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    if (input.bad())
    {
        error << "Failed while reading Lua script: " << script_path.string() << '\n';
        return 2;
    }

    std::unique_ptr<polylua::ILuaHost> host =
        polylua::create_host(polylua::LuaVersion::Lua50, options.jit_threshold);
    if (!host)
    {
        error << "Failed to create the PolyLua Lua 5.0 host.\n";
        return 3;
    }

    auto* const state =
        static_cast<polylua::lua50::lua_State*>(host->native_state());
    if (state == nullptr)
    {
        error << "The PolyLua Lua 5.0 host returned a null state.\n";
        return 3;
    }

    std::string chunk_name = "@" + script_path.generic_string();
    const int load_status = polylua::lua50::luaL_loadbuffer(
        state, source.data(), source.size(), chunk_name.c_str());
    if (load_status != 0)
    {
        error << "Lua failed to load '" << script_path.string()
              << "' (status " << load_status << ").\n";
        return 4;
    }

    const int execution_status = polylua::lua50::lua_pcall(state, 0, 0, 0);
    if (execution_status != 0)
    {
        error << "Lua script execution failed for '" << script_path.string()
              << "' (status " << execution_status << ").\n";
        return 5;
    }

    output.flush();
    return 0;
}
} // namespace polylua::runtime::lua
