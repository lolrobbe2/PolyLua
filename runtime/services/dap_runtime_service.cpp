#include "dap_runtime_service.hpp"

#include <utility>

namespace polylua::runtime::services
{
DapRuntimeService::DapRuntimeService(std::string bind_address, std::uint16_t port_value)
    : bind_address_(std::move(bind_address)), requested_port_(port_value)
{
}

std::string_view DapRuntimeService::name() const noexcept
{
    return "dap";
}

void DapRuntimeService::start()
{
    endpoint_.start(bind_address_, requested_port_);
}

void DapRuntimeService::stop() noexcept
{
    endpoint_.stop();
}

bool DapRuntimeService::is_running() const noexcept
{
    return endpoint_.is_running();
}

std::uint16_t DapRuntimeService::port() const noexcept
{
    return endpoint_.port();
}
} // namespace polylua::runtime::services
