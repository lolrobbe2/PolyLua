#pragma once

#include "managed_service.hpp"
#include "../debugger/dap_runtime_endpoint.hpp"

#include <cstdint>
#include <string>

namespace polylua::runtime::services
{
class DapRuntimeService final : public IManagedService
{
public:
    DapRuntimeService(std::string bind_address, std::uint16_t port);

    [[nodiscard]] std::string_view name() const noexcept override;
    void start() override;
    void stop() noexcept override;
    [[nodiscard]] bool is_running() const noexcept override;

    [[nodiscard]] std::uint16_t port() const noexcept;

private:
    std::string bind_address_;
    std::uint16_t requested_port_ = 0;
    debugger::DapRuntimeEndpoint endpoint_;
};
} // namespace polylua::runtime::services
