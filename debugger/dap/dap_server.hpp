#pragma once

#include "dap_connection.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace polylua::debugger::dap
{
struct DapServerOptions final
{
    // Loopback is the safe default. Use "0.0.0.0" to accept remote connections.
    std::string bind_address = "127.0.0.1";
    std::uint16_t port = 0;
    int backlog = 16;
    std::size_t maximum_message_bytes = 16U * 1024U * 1024U;
};

class DapServer final
{
public:
    using Connection = std::shared_ptr<DapConnection>;
    using RequestHandler = std::function<void(const Connection&, const DapRequest&)>;
    using ErrorHandler = std::function<void(std::string_view)>;

    DapServer() = default;
    ~DapServer();

    DapServer(const DapServer&) = delete;
    DapServer& operator=(const DapServer&) = delete;

    void start(DapServerOptions options, RequestHandler request_handler,
               ErrorHandler error_handler = {});
    void stop() noexcept;

    [[nodiscard]] bool is_running() const noexcept;
    [[nodiscard]] std::uint16_t port() const noexcept;

private:
    struct ClientWorker final
    {
        Connection connection;
        std::thread thread;
        std::atomic<bool> completed{false};
    };

    void accept_loop() noexcept;
    void client_loop(const std::shared_ptr<ClientWorker>& worker) noexcept;
    void report_error(std::string_view message) noexcept;
    void reap_completed_clients() noexcept;

    mutable std::mutex lifecycle_mutex_;
    std::mutex clients_mutex_;
    net::TcpListener listener_;
    std::thread accept_thread_;
    std::vector<std::shared_ptr<ClientWorker>> clients_;
    RequestHandler request_handler_;
    ErrorHandler error_handler_;
    DapServerOptions options_;
    std::atomic<bool> running_{false};
    std::atomic<std::uint16_t> bound_port_{0};
};
} // namespace polylua::debugger::dap
