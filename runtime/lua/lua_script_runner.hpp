#pragma once

#include <cstdint>
#include <filesystem>
#include <iosfwd>

namespace polylua::runtime::lua
{
struct ScriptRunOptions final
{
    std::uint32_t jit_threshold = 1;
};

class LuaScriptRunner final
{
public:
    [[nodiscard]] int run_file(
        const std::filesystem::path& script_path,
        const ScriptRunOptions& options,
        std::ostream& output,
        std::ostream& error) const;
};
} // namespace polylua::runtime::lua
