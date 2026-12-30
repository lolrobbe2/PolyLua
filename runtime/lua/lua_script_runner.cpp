#include "lua_script_runner.hpp"

#include <adapters/lua50/adapter_50.hpp>
#include <core/polylua.hpp>

#include <fstream>
#include <iterator>
#include <memory>
#include <string>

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

    const std::string source{std::istreambuf_iterator<char>(input),
                             std::istreambuf_iterator<char>()};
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

    const std::string chunk_name = "@" + script_path.generic_string();
    const int load_status = polylua::lua50::luaL_loadbuffer(
        state, source.data(), source.size(), chunk_name.c_str());
    if (load_status != 0)
    {
        error << "Lua failed to load '" << script_path.string()
              << "' (status " << load_status << ").\n";
        return 4;
    }


    if (options.debug_instruction_callback) {
        polylua::Lua50Host* const debug_host = dynamic_cast<polylua::Lua50Host*>(host.get());

        if (debug_host == nullptr) {
            error << "Debug callbacks are only supported by the Lua 5.0 host.\n";
            return 3;
        }

        debug_host->set_debug_instruction_callback([callback = options.debug_instruction_callback](
                                                       polylua::lua50::lua_State* state, int pc) {
            callback(static_cast<void*>(state), pc);
        });
    }

    const int chunk_status = polylua::lua50::lua_pcall(state, 0, 0, 0);
    if (chunk_status != 0)
    {
        error << "Lua script execution failed for '" << script_path.string()
              << "' (status " << chunk_status << ").\n";
        return 5;
    }

    if (options.entry_mode == ScriptEntryMode::CallGlobalFunction)
    {
        if (options.entry_function.empty())
        {
            error << "The configured Lua entry function cannot be empty.\n";
            return 6;
        }

        lua_getglobal(state, options.entry_function.c_str());
        if (polylua::lua50::lua_type(state, -1) != LUA_TFUNCTION)
        {
            error << "Lua project entry function '" << options.entry_function
                  << "' was not found or is not a function.\n";
            return 6;
        }

        const int entry_status = polylua::lua50::lua_pcall(state, 0, 0, 0);
        if (entry_status != 0)
        {
            error << "Lua project entry function '" << options.entry_function
                  << "' failed (status " << entry_status << ").\n";
            return 7;
        }
    }

    output.flush();
    return 0;
}
} // namespace polylua::runtime::lua
