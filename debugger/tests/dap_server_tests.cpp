#include <debugger/dap/dap_framer.hpp>
#include <debugger/dap/dap_server.hpp>
#include <debugger/net/tcp_socket.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>

using polylua::debugger::Json;
using polylua::debugger::dap::DapFramer;
using polylua::debugger::dap::DapServer;
using polylua::debugger::dap::DapServerOptions;
using polylua::debugger::net::TcpSocket;

TEST_CASE("DAP server accepts requests and returns framed responses", "[debugger][dap]")
{
    DapServer server;
    DapServerOptions options;
    options.bind_address = "127.0.0.1";
    options.port = 0;

    server.start(options, [](const DapServer::Connection& connection,
                             const polylua::debugger::dap::DapRequest& request)
    {
        if (request.command == "initialize")
        {
            (void)connection->send_response(request.sequence, request.command, true,
                Json::object({{"supportsConfigurationDoneRequest", Json(true)}}));
            (void)connection->send_event("initialized");
            return;
        }
        throw std::runtime_error("unsupported request");
    });

    REQUIRE(server.is_running());
    REQUIRE(server.port() != 0);

    TcpSocket client = TcpSocket::connect("127.0.0.1", server.port());
    DapFramer framer;
    const Json initialize_request = Json::object({
        {"seq", Json(1)},
        {"type", Json("request")},
        {"command", Json("initialize")},
        {"arguments", Json::object()}
    });
    framer.write_message(client, initialize_request.dump());

    const auto response_payload = framer.read_message(client);
    REQUIRE(response_payload.has_value());
    const Json response = Json::parse(*response_payload);
    REQUIRE(response.at("type").as_string() == "response");
    REQUIRE(response.at("request_seq").as_uint64() == 1);
    REQUIRE(response.at("success").as_bool());
    REQUIRE(response.at("body").at("supportsConfigurationDoneRequest").as_bool());

    const auto event_payload = framer.read_message(client);
    REQUIRE(event_payload.has_value());
    const Json event = Json::parse(*event_payload);
    REQUIRE(event.at("type").as_string() == "event");
    REQUIRE(event.at("event").as_string() == "initialized");

    const Json unsupported_request = Json::object({
        {"seq", Json(2)},
        {"type", Json("request")},
        {"command", Json("notImplemented")}
    });
    framer.write_message(client, unsupported_request.dump());
    const auto failure_payload = framer.read_message(client);
    REQUIRE(failure_payload.has_value());
    const Json failure = Json::parse(*failure_payload);
    REQUIRE_FALSE(failure.at("success").as_bool());
    REQUIRE(failure.at("request_seq").as_uint64() == 2);
    REQUIRE(failure.at("message").as_string() == "unsupported request");

    client.close();
    server.stop();
    REQUIRE_FALSE(server.is_running());
}

TEST_CASE("DAP framing handles multiple messages in one TCP stream", "[debugger][dap]")
{
    DapServer server;
    DapServerOptions options;
    options.bind_address = "127.0.0.1";
    options.port = 0;

    server.start(options, [](const DapServer::Connection& connection,
                             const polylua::debugger::dap::DapRequest& request)
    {
        (void)connection->send_response(request.sequence, request.command, true);
    });

    TcpSocket client = TcpSocket::connect("127.0.0.1", server.port());
    DapFramer framer;
    for (std::uint64_t sequence = 1; sequence <= 2; ++sequence)
    {
        const Json request = Json::object({
            {"seq", Json(sequence)},
            {"type", Json("request")},
            {"command", Json("threads")}
        });
        framer.write_message(client, request.dump());
    }

    for (std::uint64_t expected_sequence = 1; expected_sequence <= 2; ++expected_sequence)
    {
        const auto payload = framer.read_message(client);
        REQUIRE(payload.has_value());
        const Json response = Json::parse(*payload);
        REQUIRE(response.at("request_seq").as_uint64() == expected_sequence);
        REQUIRE(response.at("success").as_bool());
    }

    client.close();
    server.stop();
}

TEST_CASE("DAP server can be stopped without an attached client", "[debugger][dap]")
{
    DapServer server;
    DapServerOptions options;
    options.bind_address = "127.0.0.1";
    options.port = 0;
    server.start(options, [](const DapServer::Connection&,
                             const polylua::debugger::dap::DapRequest&) {});
    REQUIRE(server.is_running());
    server.stop();
    REQUIRE_FALSE(server.is_running());
    REQUIRE(server.port() == 0);
}
