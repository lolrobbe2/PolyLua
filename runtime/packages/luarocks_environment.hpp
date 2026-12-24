#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace polylua::runtime::packages
{
struct LuaPackagePaths final
{
    std::string lua_path;
    std::string c_path;
    std::string lua_path_variable;
    std::string c_path_variable;
    std::string lua_rocks_version;
    std::string lua_module_directory;
    std::string native_module_directory;
    std::string native_module_version;
    std::vector<std::filesystem::path> trees;
};

// Builds conventional LuaRocks module paths for the selected runtime target.
// The version string and environment variable names come from adapter metadata;
// no Lua version is hard-coded into the package subsystem.
class LuaRocksEnvironment final
{
public:
    [[nodiscard]] static LuaRocksEnvironment discover(
        const std::filesystem::path& project_directory,
        std::string_view lua_rocks_version,
        const std::vector<std::filesystem::path>& explicit_trees = {},
        const std::filesystem::path& embedded_tree = {},
        std::string_view lua_path_variable = "LUA_PATH",
        std::string_view c_path_variable = "LUA_CPATH",
        std::string_view lua_module_directory = "share/lua",
        std::string_view native_module_directory = "lib/lua",
        std::string_view native_module_version = {});

    [[nodiscard]] const LuaPackagePaths& paths() const noexcept;
    void apply_to_process() const;

private:
    LuaPackagePaths paths_;
};
} // namespace polylua::runtime::packages
