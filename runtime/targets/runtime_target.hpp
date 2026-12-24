#pragma once

#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <string_view>

namespace polylua::runtime::targets
{
struct RuntimeTargetMetadata final
{
    // Stable CLI name for a concrete adapter + translator combination.
    std::string_view id;
    std::string_view adapter_id;
    std::string_view translator_id;

    // Directory component used by LuaRocks trees, e.g. "5.0" or "5.4".
    // This is metadata supplied by the adapter, not inferred from the target ID.
    std::string_view lua_rocks_version;

    // Environment variable names understood by this adapter's package loader.
    std::string_view lua_path_variable = "LUA_PATH";
    std::string_view c_path_variable = "LUA_CPATH";

    // Relative to each LuaRocks tree root. These can be overridden by an
    // adapter if its package layout differs from the conventional locations.
    std::string_view lua_module_directory = "share/lua";
    std::string_view native_module_directory = "lib/lua";

    // Optional native-module ABI directory token. Empty means the LuaRocks
    // version above. Targets with incompatible C ABIs can isolate binary rocks.
    std::string_view native_module_version = {};
};

class IRuntimeTarget
{
public:
    virtual ~IRuntimeTarget() = default;

    [[nodiscard]] virtual const RuntimeTargetMetadata& metadata() const noexcept = 0;

    [[nodiscard]] virtual int run_file(
        const std::filesystem::path& script_path,
        std::uint32_t jit_threshold,
        std::ostream& output,
        std::ostream& error) const = 0;
};
} // namespace polylua::runtime::targets
