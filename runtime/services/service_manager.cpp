#include "service_manager.hpp"

#include <stdexcept>
#include <string>
#include <utility>

namespace polylua::runtime::services
{
ServiceManager::~ServiceManager()
{
    stop_all();
}

void ServiceManager::add(std::unique_ptr<IManagedService> service)
{
    if (!service)
        throw std::invalid_argument("Cannot add a null runtime service");
    for (const std::unique_ptr<IManagedService>& existing : services_)
    {
        if (existing->name() == service->name())
            throw std::invalid_argument(
                "A runtime service named '" + std::string(service->name()) + "' already exists");
    }
    services_.push_back(std::move(service));
}

void ServiceManager::start_all()
{
    std::size_t started = 0;
    try
    {
        for (; started < services_.size(); ++started)
            services_[started]->start();
    }
    catch (...)
    {
        if (started < services_.size())
            services_[started]->stop();
        while (started > 0)
        {
            --started;
            services_[started]->stop();
        }
        throw;
    }
}

void ServiceManager::stop_all() noexcept
{
    for (auto iterator = services_.rbegin(); iterator != services_.rend(); ++iterator)
        (*iterator)->stop();
}

bool ServiceManager::any_running() const noexcept
{
    for (const std::unique_ptr<IManagedService>& service : services_)
    {
        if (service->is_running())
            return true;
    }
    return false;
}

std::size_t ServiceManager::size() const noexcept
{
    return services_.size();
}
} // namespace polylua::runtime::services
