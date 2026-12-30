#pragma once

#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <string>
#include <functional>

namespace polylua::runtime::lua
{
enum class ScriptEntryMode
{
    Chunk,
    CallGlobalFunction
};

struct ScriptRunOptions final
{
    std::uint32_t jit_threshold = 1;
    ScriptEntryMode entry_mode = ScriptEntryMode::Chunk;
    std::string entry_function = "main";

    std::function<void(void*, int)> debug_instruction_callback;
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
