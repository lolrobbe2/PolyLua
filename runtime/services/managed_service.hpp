#pragma once

#include <string_view>

namespace polylua::runtime::services
{
class IManagedService
{
public:
    virtual ~IManagedService() = default;
    [[nodiscard]] virtual std::string_view name() const noexcept = 0;
    virtual void start() = 0;
    virtual void stop() noexcept = 0;
    [[nodiscard]] virtual bool is_running() const noexcept = 0;
};
} // namespace polylua::runtime::services
