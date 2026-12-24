#pragma once

#include "managed_service.hpp"

#include <cstddef>
#include <memory>
#include <vector>

namespace polylua::runtime::services
{
class ServiceManager final
{
public:
    ServiceManager() = default;
    ~ServiceManager();

    ServiceManager(const ServiceManager&) = delete;
    ServiceManager& operator=(const ServiceManager&) = delete;

    void add(std::unique_ptr<IManagedService> service);
    void start_all();
    void stop_all() noexcept;

    [[nodiscard]] bool any_running() const noexcept;
    [[nodiscard]] std::size_t size() const noexcept;

private:
    std::vector<std::unique_ptr<IManagedService>> services_;
};
} // namespace polylua::runtime::services
