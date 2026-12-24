#include "runtime_target_registry.hpp"
#include "lua50_runtime_target.hpp"

#include <memory>

namespace polylua::runtime::targets
{
void register_builtin_targets(RuntimeTargetRegistry& registry)
{
    registry.register_target(std::make_unique<Lua50RuntimeTarget>());

    // Future adapter/translator combinations register here. Each target owns
    // its adapter-specific execution bridge and package ABI metadata.
}
} // namespace polylua::runtime::targets
