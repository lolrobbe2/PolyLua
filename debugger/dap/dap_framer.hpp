#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace polylua::debugger::net
{
class TcpSocket;
}

namespace polylua::debugger::dap
{
class DapFramer final
{
public:
    explicit DapFramer(std::size_t maximum_message_bytes = 16U * 1024U * 1024U,
                       std::size_t maximum_header_bytes = 8U * 1024U);

    // nullopt means the peer disconnected cleanly before another frame began.
    [[nodiscard]] std::optional<std::string> read_message(net::TcpSocket& socket);
    void write_message(net::TcpSocket& socket, std::string_view json_payload) const;

private:
    [[nodiscard]] std::size_t parse_content_length(std::string_view header) const;

    std::string receive_buffer_;
    std::size_t maximum_message_bytes_;
    std::size_t maximum_header_bytes_;
};
} // namespace polylua::debugger::dap
