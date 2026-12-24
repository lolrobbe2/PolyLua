#include "runtime_target_registry.hpp"

#include <stdexcept>
#include <string>
#include <utility>

namespace polylua::runtime::targets
{
void RuntimeTargetRegistry::register_target(std::unique_ptr<IRuntimeTarget> target)
{
    if (!target)
        throw std::invalid_argument("Cannot register a null runtime target");

    const RuntimeTargetMetadata& metadata = target->metadata();
    if (metadata.id.empty())
        throw std::invalid_argument("Runtime target ID cannot be empty");
    if (metadata.adapter_id.empty())
        throw std::invalid_argument("Runtime target adapter ID cannot be empty");
    if (metadata.translator_id.empty())
        throw std::invalid_argument("Runtime target translator ID cannot be empty");
    if (metadata.lua_rocks_version.empty())
        throw std::invalid_argument("Runtime target LuaRocks version cannot be empty");
    if (metadata.lua_path_variable.empty() || metadata.c_path_variable.empty())
        throw std::invalid_argument("Runtime target package environment names cannot be empty");
    if (metadata.lua_module_directory.empty() || metadata.native_module_directory.empty())
        throw std::invalid_argument("Runtime target package directories cannot be empty");

    if (find(metadata.id) != nullptr)
        throw std::invalid_argument(
            "A runtime target with ID '" + std::string(metadata.id) + "' is already registered");

    targets_.push_back(std::move(target));
}

const IRuntimeTarget* RuntimeTargetRegistry::find(std::string_view id) const noexcept
{
    for (const std::unique_ptr<IRuntimeTarget>& target : targets_)
    {
        if (target->metadata().id == id)
            return target.get();
    }
    return nullptr;
}

const std::vector<std::unique_ptr<IRuntimeTarget>>& RuntimeTargetRegistry::all() const noexcept
{
    return targets_;
}
} // namespace polylua::runtime::targets
