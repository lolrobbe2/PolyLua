#pragma once

#include "../json.hpp"
#include "dap_framer.hpp"
#include "../net/tcp_socket.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

namespace polylua::debugger::dap
{
struct DapRequest final
{
    std::uint64_t sequence = 0;
    std::string command;
    Json arguments = Json::object();
    Json message = Json::object();
};

class DapConnection final
{
public:
    DapConnection(net::TcpSocket socket, std::size_t maximum_message_bytes);
    ~DapConnection();

    DapConnection(const DapConnection&) = delete;
    DapConnection& operator=(const DapConnection&) = delete;

    [[nodiscard]] bool send_response(std::uint64_t request_sequence,
                                     std::string_view command,
                                     bool success,
                                     Json body = Json::object(),
                                     std::string_view message = {});
    [[nodiscard]] bool send_event(std::string_view event,
                                  Json body = Json::object());
    [[nodiscard]] bool send_message(const Json& message);

    [[nodiscard]] bool is_connected() const noexcept;
    void close() noexcept;

private:
    [[nodiscard]] bool read_request(DapRequest& request);

    net::TcpSocket socket_;
    DapFramer framer_;
    std::atomic<bool> connected_{true};
    std::atomic<std::uint64_t> next_sequence_{1};
    std::mutex send_mutex_;

    friend class DapServer;
};
} // namespace polylua::debugger::dap
