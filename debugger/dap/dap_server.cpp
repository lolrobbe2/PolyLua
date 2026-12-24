#include "dap_server.hpp"

#include <exception>
#include <stdexcept>
#include <utility>

namespace polylua::debugger::dap
{
DapServer::~DapServer() { stop(); }

void DapServer::start(DapServerOptions options, RequestHandler request_handler,
                      ErrorHandler error_handler)
{
    std::lock_guard lifecycle_lock(lifecycle_mutex_);
    if (running_.load())
        throw std::logic_error("DAP server is already running");
    if (!request_handler)
        throw std::invalid_argument("DAP server requires a request handler");
    if (options.maximum_message_bytes == 0)
        throw std::invalid_argument("DAP maximum message size must be positive");

    options_ = std::move(options);
    request_handler_ = std::move(request_handler);
    error_handler_ = std::move(error_handler);
    listener_.listen(options_.bind_address, options_.port, options_.backlog);
    bound_port_.store(listener_.local_port());
    running_.store(true);

    try
    {
        accept_thread_ = std::thread([this] { accept_loop(); });
    }
    catch (...)
    {
        running_.store(false);
        listener_.close();
        bound_port_.store(0);
        throw;
    }
}

void DapServer::stop() noexcept
{
    std::lock_guard lifecycle_lock(lifecycle_mutex_);
    if (!running_.exchange(false))
    {
        if (accept_thread_.joinable())
        {
            listener_.close();
            if (accept_thread_.get_id() != std::this_thread::get_id())
                accept_thread_.join();
            else
                accept_thread_.detach();
        }
        return;
    }

    listener_.close();
    bound_port_.store(0);
    if (accept_thread_.joinable())
    {
        if (accept_thread_.get_id() != std::this_thread::get_id())
            accept_thread_.join();
        else
            accept_thread_.detach();
    }

    std::vector<std::shared_ptr<ClientWorker>> clients;
    {
        std::lock_guard clients_lock(clients_mutex_);
        clients = clients_;
    }

    for (const auto& client : clients)
        client->connection->close();

    for (const auto& client : clients)
    {
        if (client->thread.joinable())
        {
            if (client->thread.get_id() != std::this_thread::get_id())
                client->thread.join();
            else
                client->thread.detach();
        }
    }

    {
        std::lock_guard clients_lock(clients_mutex_);
        clients_.clear();
    }
    request_handler_ = {};
    error_handler_ = {};
}

bool DapServer::is_running() const noexcept { return running_.load(); }
std::uint16_t DapServer::port() const noexcept { return bound_port_.load(); }

void DapServer::accept_loop() noexcept
{
    while (running_.load())
    {
        try
        {
            net::TcpSocket socket = listener_.accept();
            if (!running_.load())
            {
                socket.close();
                break;
            }

            reap_completed_clients();
            auto worker = std::make_shared<ClientWorker>();
            worker->connection = std::make_shared<DapConnection>(
                std::move(socket), options_.maximum_message_bytes);
            worker->thread = std::thread([this, worker] { client_loop(worker); });
            {
                std::lock_guard clients_lock(clients_mutex_);
                clients_.push_back(std::move(worker));
            }
        }
        catch (const std::exception& exception)
        {
            if (running_.load())
                report_error(exception.what());
            else
                break;
        }
        catch (...)
        {
            if (running_.load())
                report_error("unknown exception in DAP accept loop");
            else
                break;
        }
    }
}

void DapServer::client_loop(const std::shared_ptr<ClientWorker>& worker) noexcept
{
    // Keep a local copy so a callback can request server shutdown without
    // destroying the std::function target while it is executing.
    const RequestHandler handler = request_handler_;
    try
    {
        DapRequest request;
        while (running_.load() && worker->connection->read_request(request))
        {
            try
            {
                handler(worker->connection, request);
            }
            catch (const std::exception& exception)
            {
                try
                {
                    (void)worker->connection->send_response(
                        request.sequence, request.command, false, Json::object(), exception.what());
                }
                catch (...)
                {
                }
                report_error(exception.what());
            }
            catch (...)
            {
                try
                {
                    (void)worker->connection->send_response(
                        request.sequence, request.command, false, Json::object(),
                        "Unhandled exception while handling DAP request");
                }
                catch (...)
                {
                }
                report_error("unknown exception in DAP request handler");
            }
        }
    }
    catch (const std::exception& exception)
    {
        if (running_.load())
            report_error(exception.what());
    }
    catch (...)
    {
        if (running_.load())
            report_error("unknown exception in DAP client loop");
    }

    worker->connection->close();
    worker->completed.store(true);
}

void DapServer::report_error(std::string_view message) noexcept
{
    const ErrorHandler handler = error_handler_;
    if (!handler)
        return;
    try
    {
        handler(message);
    }
    catch (...)
    {
    }
}

void DapServer::reap_completed_clients() noexcept
{
    std::vector<std::shared_ptr<ClientWorker>> completed;
    {
        std::lock_guard clients_lock(clients_mutex_);
        auto iterator = clients_.begin();
        while (iterator != clients_.end())
        {
            if ((*iterator)->completed.load())
            {
                completed.push_back(std::move(*iterator));
                iterator = clients_.erase(iterator);
            }
            else
            {
                ++iterator;
            }
        }
    }

    for (const auto& client : completed)
    {
        if (client->thread.joinable())
            client->thread.join();
    }
}
} // namespace polylua::debugger::dap
