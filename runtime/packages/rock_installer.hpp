#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

namespace polylua::runtime::packages
{
struct RockInstallResult final
{
    std::string package;
    std::string version;
    std::size_t files_installed = 0;
    std::filesystem::path tree;
};

// Installs a standard LuaRocks pure-Lua .all.rock archive into a conventional
// LuaRocks tree. This intentionally does not evaluate rockspec Lua or run build
// hooks: source rocks, platform-specific binary rocks, dependency resolution,
// and native-module installation are not supported.
class RockInstaller final
{
public:
    [[nodiscard]] static RockInstallResult install_all_rock(
        const std::filesystem::path& archive,
        const std::filesystem::path& tree,
        std::string_view lua_rocks_version,
        std::string_view lua_module_directory = "share/lua");
};
} // namespace polylua::runtime::packages
