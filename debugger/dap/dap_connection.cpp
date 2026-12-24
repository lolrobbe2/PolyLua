#include "dap_connection.hpp"

#include <stdexcept>
#include <utility>

namespace polylua::debugger::dap
{
namespace
{
[[nodiscard]] const Json& require_field(const Json& object, std::string_view key)
{
    const Json* value = object.find(key);
    if (value == nullptr)
        throw std::runtime_error("DAP message is missing required field '" + std::string(key) + "'");
    return *value;
}
} // namespace

DapConnection::DapConnection(net::TcpSocket socket, std::size_t maximum_message_bytes)
    : socket_(std::move(socket)), framer_(maximum_message_bytes)
{
}

DapConnection::~DapConnection() { close(); }

bool DapConnection::send_response(std::uint64_t request_sequence,
                                  std::string_view command,
                                  bool success,
                                  Json body,
                                  std::string_view message)
{
    Json response = Json::object({
        {"seq", Json(next_sequence_.fetch_add(1))},
        {"type", Json("response")},
        {"request_seq", Json(request_sequence)},
        {"success", Json(success)},
        {"command", Json(command)}
    });
    if (!body.is_null())
        response["body"] = std::move(body);
    if (!message.empty())
        response["message"] = Json(message);
    return send_message(response);
}

bool DapConnection::send_event(std::string_view event, Json body)
{
    Json message = Json::object({
        {"seq", Json(next_sequence_.fetch_add(1))},
        {"type", Json("event")},
        {"event", Json(event)}
    });
    if (!body.is_null())
        message["body"] = std::move(body);
    return send_message(message);
}

bool DapConnection::send_message(const Json& message)
{
    std::lock_guard lock(send_mutex_);
    if (!is_connected())
        return false;

    try
    {
        framer_.write_message(socket_, message.dump());
        return true;
    }
    catch (...)
    {
        close();
        throw;
    }
}

bool DapConnection::is_connected() const noexcept
{
    return connected_.load() && socket_.is_open();
}

void DapConnection::close() noexcept
{
    if (connected_.exchange(false))
        socket_.close();
}

bool DapConnection::read_request(DapRequest& request)
{
    while (is_connected())
    {
        const std::optional<std::string> payload = framer_.read_message(socket_);
        if (!payload.has_value())
        {
            close();
            return false;
        }

        Json message = Json::parse(*payload);
        if (!message.is_object())
            throw std::runtime_error("DAP message must be a JSON object");

        const Json& type = require_field(message, "type");
        if (!type.is_string())
            throw std::runtime_error("DAP message 'type' must be a string");

        // The adapter is the DAP server. Client events/responses are not requests
        // and are ignored here; only request messages are dispatched.
        if (type.as_string() != "request")
            continue;

        const Json& sequence = require_field(message, "seq");
        if (!sequence.is_integer())
            throw std::runtime_error("DAP request 'seq' must be an integer");
        request.sequence = sequence.as_uint64();

        const Json& command = require_field(message, "command");
        if (!command.is_string())
            throw std::runtime_error("DAP request 'command' must be a string");
        request.command = command.as_string();

        const Json* arguments = message.find("arguments");
        request.arguments = arguments == nullptr ? Json::object() : *arguments;
        request.message = std::move(message);
        return true;
    }
    return false;
}
} // namespace polylua::debugger::dap
