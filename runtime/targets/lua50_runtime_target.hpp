#pragma once

#include "runtime_target.hpp"

namespace polylua::runtime::targets
{
class Lua50RuntimeTarget final : public IRuntimeTarget
{
public:
    [[nodiscard]] const RuntimeTargetMetadata& metadata() const noexcept override;

    [[nodiscard]] int run_file(
        const std::filesystem::path& script_path,
        std::uint32_t jit_threshold,
        std::ostream& output,
        std::ostream& error) const override;

    [[nodiscard]] int run_entrypoint(
        const std::filesystem::path& script_path,
        std::uint32_t jit_threshold,
        const RuntimeEntryPoint& entry_point,
        std::ostream& output,
        std::ostream& error) const override;
};
} // namespace polylua::runtime::targets
