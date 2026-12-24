#include "dap_framer.hpp"

#include "../net/tcp_socket.hpp"

#include <charconv>
#include <cctype>
#include <limits>
#include <stdexcept>
#include <string>
#include <system_error>

namespace polylua::debugger::dap
{
namespace
{
[[nodiscard]] std::string_view trim(std::string_view value) noexcept
{
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t'))
        value.remove_prefix(1);
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t'))
        value.remove_suffix(1);
    return value;
}

[[nodiscard]] bool equals_case_insensitive(std::string_view left,
                                           std::string_view right) noexcept
{
    if (left.size() != right.size())
        return false;
    for (std::size_t index = 0; index < left.size(); ++index)
    {
        const unsigned char a = static_cast<unsigned char>(left[index]);
        const unsigned char b = static_cast<unsigned char>(right[index]);
        if (std::tolower(a) != std::tolower(b))
            return false;
    }
    return true;
}
} // namespace

DapFramer::DapFramer(std::size_t maximum_message_bytes,
                     std::size_t maximum_header_bytes)
    : maximum_message_bytes_(maximum_message_bytes),
      maximum_header_bytes_(maximum_header_bytes)
{
    if (maximum_message_bytes_ == 0)
        throw std::invalid_argument("DAP maximum message size must be positive");
    if (maximum_header_bytes_ < 32)
        throw std::invalid_argument("DAP maximum header size is too small");
}

std::optional<std::string> DapFramer::read_message(net::TcpSocket& socket)
{
    constexpr std::string_view header_terminator = "\r\n\r\n";
    std::size_t header_end = std::string::npos;

    while ((header_end = receive_buffer_.find(header_terminator)) == std::string::npos)
    {
        if (receive_buffer_.size() > maximum_header_bytes_)
            throw std::runtime_error("DAP header exceeds configured size limit");

        char bytes[4096];
        const std::ptrdiff_t received = socket.receive_some(bytes, sizeof(bytes));
        if (received == 0)
        {
            if (receive_buffer_.empty())
                return std::nullopt;
            throw std::runtime_error("connection closed in the middle of a DAP header");
        }
        receive_buffer_.append(bytes, static_cast<std::size_t>(received));
    }

    const std::size_t header_bytes = header_end + header_terminator.size();
    if (header_bytes > maximum_header_bytes_)
        throw std::runtime_error("DAP header exceeds configured size limit");

    const std::size_t content_length = parse_content_length(
        std::string_view(receive_buffer_.data(), header_end));
    if (content_length > maximum_message_bytes_)
        throw std::runtime_error("DAP message exceeds configured size limit");

    const std::size_t total_bytes = header_bytes + content_length;
    while (receive_buffer_.size() < total_bytes)
    {
        char bytes[4096];
        const std::ptrdiff_t received = socket.receive_some(bytes, sizeof(bytes));
        if (received == 0)
            throw std::runtime_error("connection closed in the middle of a DAP message");
        receive_buffer_.append(bytes, static_cast<std::size_t>(received));
    }

    std::string payload(receive_buffer_.data() + header_bytes, content_length);
    receive_buffer_.erase(0, total_bytes);
    return payload;
}

void DapFramer::write_message(net::TcpSocket& socket, std::string_view json_payload) const
{
    if (json_payload.size() > maximum_message_bytes_)
        throw std::runtime_error("outgoing DAP message exceeds configured size limit");

    const std::string header = "Content-Length: " + std::to_string(json_payload.size()) +
                               "\r\n\r\n";
    socket.send_all(header);
    socket.send_all(json_payload);
}

std::size_t DapFramer::parse_content_length(std::string_view header) const
{
    bool found = false;
    std::size_t content_length = 0;
    std::size_t line_start = 0;

    while (line_start <= header.size())
    {
        const std::size_t line_end = header.find("\r\n", line_start);
        const std::size_t end = line_end == std::string_view::npos ? header.size() : line_end;
        const std::string_view line = trim(header.substr(line_start, end - line_start));
        if (!line.empty())
        {
            const std::size_t separator = line.find(':');
            if (separator == std::string_view::npos)
                throw std::runtime_error("malformed DAP header field");

            const std::string_view name = trim(line.substr(0, separator));
            const std::string_view value = trim(line.substr(separator + 1));
            if (equals_case_insensitive(name, "Content-Length"))
            {
                if (found)
                    throw std::runtime_error("duplicate Content-Length in DAP header");
                if (value.empty())
                    throw std::runtime_error("empty Content-Length in DAP header");

                std::size_t parsed = 0;
                const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
                if (result.ec != std::errc{} || result.ptr != value.data() + value.size())
                    throw std::runtime_error("invalid Content-Length in DAP header");
                content_length = parsed;
                found = true;
            }
        }

        if (line_end == std::string_view::npos)
            break;
        line_start = line_end + 2;
    }

    if (!found)
        throw std::runtime_error("DAP header is missing Content-Length");
    return content_length;
}
} // namespace polylua::debugger::dap
