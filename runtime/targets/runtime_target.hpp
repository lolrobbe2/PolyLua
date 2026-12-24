#pragma once

#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <stdexcept>
#include <string>
#include <string_view>

namespace polylua::runtime::targets
{
struct RuntimeTargetMetadata final
{
    std::string_view id;
    std::string_view adapter_id;
    std::string_view translator_id;
    std::string_view lua_rocks_version;
    std::string_view lua_path_variable = "LUA_PATH";
    std::string_view c_path_variable = "LUA_CPATH";
    std::string_view lua_module_directory = "share/lua";
    std::string_view native_module_directory = "lib/lua";
    std::string_view native_module_version = {};
};

enum class EntryPointMode
{
    Chunk,
    CallGlobalFunction
};

struct RuntimeEntryPoint final
{
    EntryPointMode mode = EntryPointMode::Chunk;
    std::string function_name = "main";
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

    // Targets that support a callable project entry point override this method.
    // The default keeps existing adapter/translator targets source-compatible
    // for ordinary chunk execution and fails explicitly for call-main projects.
    [[nodiscard]] virtual int run_entrypoint(
        const std::filesystem::path& script_path,
        std::uint32_t jit_threshold,
        const RuntimeEntryPoint& entry_point,
        std::ostream& output,
        std::ostream& error) const
    {
        if (entry_point.mode != EntryPointMode::Chunk)
            throw std::runtime_error("The selected runtime target does not support callable entry points");
        return run_file(script_path, jit_threshold, output, error);
    }
};
} // namespace polylua::runtime::targets
