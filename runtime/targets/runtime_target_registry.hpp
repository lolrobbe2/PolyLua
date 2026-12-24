#pragma once

#include "runtime_target.hpp"

#include <memory>
#include <string_view>
#include <vector>

namespace polylua::runtime::targets
{
class RuntimeTargetRegistry final
{
public:
    RuntimeTargetRegistry() = default;
    RuntimeTargetRegistry(const RuntimeTargetRegistry&) = delete;
    RuntimeTargetRegistry& operator=(const RuntimeTargetRegistry&) = delete;
    RuntimeTargetRegistry(RuntimeTargetRegistry&&) noexcept = default;
    RuntimeTargetRegistry& operator=(RuntimeTargetRegistry&&) noexcept = default;

    void register_target(std::unique_ptr<IRuntimeTarget> target);

    [[nodiscard]] const IRuntimeTarget* find(std::string_view id) const noexcept;
    [[nodiscard]] const std::vector<std::unique_ptr<IRuntimeTarget>>& all() const noexcept;

private:
    std::vector<std::unique_ptr<IRuntimeTarget>> targets_;
};

// Adapter/translator projects add their registration function here and call it
// from register_builtin_targets(). No static-initializer registration is used.
void register_builtin_targets(RuntimeTargetRegistry& registry);
} // namespace polylua::runtime::targets
