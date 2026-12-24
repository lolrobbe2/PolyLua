#include "dap_runtime_endpoint.hpp"

#include <debugger/json.hpp>

#include <iostream>
#include <stdexcept>
#include <utility>

namespace polylua::runtime::debugger
{
namespace
{
using polylua::debugger::Json;
using polylua::debugger::dap::DapRequest;
using polylua::debugger::dap::DapServer;
} // namespace

DapRuntimeEndpoint::~DapRuntimeEndpoint()
{
    stop();
}

void DapRuntimeEndpoint::start(std::string bind_address, std::uint16_t port_value)
{
    if (running_.load())
        throw std::logic_error("DAP runtime endpoint is already running");

    polylua::debugger::dap::DapServerOptions options;
    options.bind_address = std::move(bind_address);
    options.port = port_value;

    server_.start(
        std::move(options),
        [this](const DapServer::Connection& connection, const DapRequest& request)
        {
            handle_request(connection, request);
        },
        [this](std::string_view message)
        {
            report_error(message);
        });

    running_.store(true);
}

void DapRuntimeEndpoint::stop() noexcept
{
    if (running_.exchange(false))
        server_.stop();
}

bool DapRuntimeEndpoint::is_running() const noexcept
{
    return running_.load() && server_.is_running();
}

std::uint16_t DapRuntimeEndpoint::port() const noexcept
{
    return server_.port();
}

void DapRuntimeEndpoint::handle_request(
    const DapServer::Connection& connection,
    const DapRequest& request)
{
    if (request.command == "initialize")
    {
        Json capabilities = Json::object({
            {"supportsConfigurationDoneRequest", true}
        });
        (void)connection->send_response(
            request.sequence, request.command, true, std::move(capabilities));
        (void)connection->send_event("initialized");
        return;
    }

    if (request.command == "configurationDone")
    {
        (void)connection->send_response(
            request.sequence, request.command, true, Json::object());
        return;
    }

    if (request.command == "disconnect")
    {
        (void)connection->send_response(
            request.sequence, request.command, true, Json::object());
        return;
    }

    if (request.command == "cancel")
    {
        (void)connection->send_response(
            request.sequence, request.command, false, Json::object(),
            "Request cancellation is not implemented by the runtime yet");
        return;
    }

    (void)connection->send_response(
        request.sequence, request.command, false, Json::object(),
        "The PolyLua execution/debug session adapter has not been connected yet");
}

void DapRuntimeEndpoint::report_error(std::string_view message) noexcept
{
    try
    {
        std::cerr << "[DAP] " << message << '\n';
    }
    catch (...)
    {
    }
}
} // namespace polylua::runtime::debugger
