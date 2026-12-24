#pragma once

#include <debugger/dap/dap_server.hpp>

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>

namespace polylua::runtime::debugger
{
class DapRuntimeEndpoint final
{
public:
    DapRuntimeEndpoint() = default;
    ~DapRuntimeEndpoint();

    DapRuntimeEndpoint(const DapRuntimeEndpoint&) = delete;
    DapRuntimeEndpoint& operator=(const DapRuntimeEndpoint&) = delete;

    void start(std::string bind_address, std::uint16_t port);
    void stop() noexcept;

    [[nodiscard]] bool is_running() const noexcept;
    [[nodiscard]] std::uint16_t port() const noexcept;

private:
    void handle_request(
        const polylua::debugger::dap::DapServer::Connection& connection,
        const polylua::debugger::dap::DapRequest& request);
    void report_error(std::string_view message) noexcept;

    polylua::debugger::dap::DapServer server_;
    std::atomic<bool> running_{false};
};
} // namespace polylua::runtime::debugger
