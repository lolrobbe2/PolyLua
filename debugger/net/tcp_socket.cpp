#include "tcp_socket.hpp"

#include <algorithm>
#include <array>
#include <climits>
#include <cstring>
#include <limits>
#include <mutex>
#include <sstream>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace polylua::debugger::net
{
namespace
{
#ifdef _WIN32
using NativeSocket = SOCKET;
constexpr NativeSocket invalid_socket = INVALID_SOCKET;
[[nodiscard]] int last_socket_error() noexcept { return WSAGetLastError(); }
[[nodiscard]] std::string socket_error_text(int error)
{
    std::ostringstream stream;
    stream << "Winsock error " << error;
    return stream.str();
}
void close_native_socket(NativeSocket socket) noexcept
{
    if (socket != invalid_socket)
        ::closesocket(socket);
}
void shutdown_native_socket(NativeSocket socket) noexcept
{
    if (socket != invalid_socket)
        ::shutdown(socket, SD_BOTH);
}
#else
using NativeSocket = int;
constexpr NativeSocket invalid_socket = -1;
[[nodiscard]] int last_socket_error() noexcept { return errno; }
[[nodiscard]] std::string socket_error_text(int error)
{
    return std::string(std::strerror(error));
}
void close_native_socket(NativeSocket socket) noexcept
{
    if (socket != invalid_socket)
        ::close(socket);
}
void shutdown_native_socket(NativeSocket socket) noexcept
{
    if (socket != invalid_socket)
        ::shutdown(socket, SHUT_RDWR);
}
#endif

class SocketRuntime final
{
public:
    SocketRuntime()
    {
#ifdef _WIN32
        WSADATA data{};
        const int result = ::WSAStartup(MAKEWORD(2, 2), &data);
        if (result != 0)
            throw SocketError("WSAStartup", result);
#endif
    }

    ~SocketRuntime()
    {
#ifdef _WIN32
        ::WSACleanup();
#endif
    }
};

void ensure_socket_runtime()
{
    static SocketRuntime runtime;
    (void)runtime;
}

[[nodiscard]] NativeSocket to_native(std::uintptr_t handle) noexcept
{
    return static_cast<NativeSocket>(handle);
}

[[nodiscard]] std::uintptr_t from_native(NativeSocket socket) noexcept
{
    return static_cast<std::uintptr_t>(socket);
}

[[nodiscard]] std::string address_for_error(std::string_view host, std::uint16_t port)
{
    std::ostringstream stream;
    stream << host << ':' << port;
    return stream.str();
}

[[nodiscard]] std::uint16_t query_local_port(NativeSocket socket)
{
    sockaddr_storage address{};
#ifdef _WIN32
    int length = sizeof(address);
#else
    socklen_t length = sizeof(address);
#endif
    if (::getsockname(socket, reinterpret_cast<sockaddr*>(&address), &length) != 0)
        throw SocketError("getsockname", last_socket_error());

    if (address.ss_family == AF_INET)
    {
        const auto* ipv4 = reinterpret_cast<const sockaddr_in*>(&address);
        return ntohs(ipv4->sin_port);
    }
    if (address.ss_family == AF_INET6)
    {
        const auto* ipv6 = reinterpret_cast<const sockaddr_in6*>(&address);
        return ntohs(ipv6->sin6_port);
    }
    return 0;
}
} // namespace

SocketError::SocketError(std::string operation, int error_code)
    : std::runtime_error(std::move(operation) + " failed: " + socket_error_text(error_code)),
      error_code_(error_code)
{
}

int SocketError::error_code() const noexcept { return error_code_; }

TcpSocket::TcpSocket(std::uintptr_t handle) noexcept : handle_(handle) {}
TcpSocket::~TcpSocket() { close(); }

TcpSocket::TcpSocket(TcpSocket&& other) noexcept
    : handle_(other.handle_.exchange(invalid_handle))
{
}

TcpSocket& TcpSocket::operator=(TcpSocket&& other) noexcept
{
    if (this != &other)
    {
        close();
        handle_.store(other.handle_.exchange(invalid_handle));
    }
    return *this;
}

TcpSocket TcpSocket::connect(std::string_view host, std::uint16_t port)
{
    ensure_socket_runtime();
    const std::string host_string(host);
    const std::string service = std::to_string(port);

    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    addrinfo* addresses = nullptr;
    const int lookup_result = ::getaddrinfo(host_string.c_str(), service.c_str(), &hints, &addresses);
    if (lookup_result != 0)
    {
#ifdef _WIN32
        throw std::runtime_error("getaddrinfo failed for " + address_for_error(host, port) +
                                 " (error " + std::to_string(lookup_result) + ")");
#else
        throw std::runtime_error("getaddrinfo failed for " + address_for_error(host, port) +
                                 ": " + ::gai_strerror(lookup_result));
#endif
    }

    NativeSocket connected = invalid_socket;
    int last_error = 0;
    for (addrinfo* address = addresses; address != nullptr; address = address->ai_next)
    {
        connected = ::socket(address->ai_family, address->ai_socktype, address->ai_protocol);
        if (connected == invalid_socket)
        {
            last_error = last_socket_error();
            continue;
        }
        if (::connect(connected, address->ai_addr,
                      static_cast<int>(address->ai_addrlen)) == 0)
            break;
        last_error = last_socket_error();
        close_native_socket(connected);
        connected = invalid_socket;
    }
    ::freeaddrinfo(addresses);

    if (connected == invalid_socket)
        throw SocketError("connect to " + address_for_error(host, port), last_error);

#ifndef _WIN32
#ifdef SO_NOSIGPIPE
    const int enabled = 1;
    (void)::setsockopt(connected, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled));
#endif
#endif
    return TcpSocket(from_native(connected));
}

bool TcpSocket::is_open() const noexcept
{
    return handle_.load() != invalid_handle;
}

std::uintptr_t TcpSocket::native_handle() const noexcept { return handle_.load(); }

std::ptrdiff_t TcpSocket::receive_some(char* destination, std::size_t capacity)
{
    if (destination == nullptr && capacity != 0)
        throw std::invalid_argument("receive destination cannot be null");
    if (capacity == 0)
        return 0;

    const NativeSocket socket = to_native(handle_.load());
    if (socket == invalid_socket)
        return 0;
#ifdef _WIN32
    const int requested = static_cast<int>(std::min<std::size_t>(capacity, INT_MAX));
    const int received = ::recv(socket, destination, requested, 0);
    if (received == SOCKET_ERROR)
        throw SocketError("recv", last_socket_error());
    return received;
#else
    const std::size_t requested = std::min<std::size_t>(capacity,
        static_cast<std::size_t>(std::numeric_limits<ssize_t>::max()));
    while (true)
    {
        const ssize_t received = ::recv(socket, destination, requested, 0);
        if (received < 0)
        {
            if (errno == EINTR)
                continue;
            throw SocketError("recv", last_socket_error());
        }
        return static_cast<std::ptrdiff_t>(received);
    }
#endif
}

void TcpSocket::send_all(std::string_view data)
{
    const NativeSocket socket = to_native(handle_.load());
    if (socket == invalid_socket)
        throw std::runtime_error("send on a closed TCP socket");

    std::size_t sent_total = 0;
    while (sent_total < data.size())
    {
#ifdef _WIN32
        const int requested = static_cast<int>(std::min<std::size_t>(
            data.size() - sent_total, static_cast<std::size_t>(INT_MAX)));
        const int sent = ::send(socket, data.data() + sent_total, requested, 0);
        if (sent == SOCKET_ERROR)
            throw SocketError("send", last_socket_error());
        if (sent == 0)
            throw std::runtime_error("TCP socket closed while sending");
        sent_total += static_cast<std::size_t>(sent);
#else
        const std::size_t requested = std::min<std::size_t>(
            data.size() - sent_total, static_cast<std::size_t>(INT_MAX));
#ifdef MSG_NOSIGNAL
        const ssize_t sent = ::send(socket, data.data() + sent_total, requested, MSG_NOSIGNAL);
#else
        const ssize_t sent = ::send(socket, data.data() + sent_total, requested, 0);
#endif
        if (sent < 0)
        {
            if (errno == EINTR)
                continue;
            throw SocketError("send", last_socket_error());
        }
        if (sent == 0)
            throw std::runtime_error("TCP socket closed while sending");
        sent_total += static_cast<std::size_t>(sent);
#endif
    }
}

void TcpSocket::shutdown() noexcept
{
    const NativeSocket socket = to_native(handle_.load());
    shutdown_native_socket(socket);
}

void TcpSocket::close() noexcept
{
    const std::uintptr_t previous = handle_.exchange(invalid_handle);
    const NativeSocket socket = to_native(previous);
    if (socket != invalid_socket)
    {
        shutdown_native_socket(socket);
        close_native_socket(socket);
    }
}

TcpListener::~TcpListener() { close(); }

TcpListener::TcpListener(TcpListener&& other) noexcept
    : handle_(other.handle_.exchange(static_cast<std::uintptr_t>(-1))),
      local_port_(other.local_port_.exchange(0))
{
}

TcpListener& TcpListener::operator=(TcpListener&& other) noexcept
{
    if (this != &other)
    {
        close();
        handle_.store(other.handle_.exchange(static_cast<std::uintptr_t>(-1)));
        local_port_.store(other.local_port_.exchange(0));
    }
    return *this;
}

void TcpListener::listen(std::string_view address, std::uint16_t port, int backlog)
{
    ensure_socket_runtime();
    close();
    if (backlog <= 0)
        throw std::invalid_argument("TCP listen backlog must be positive");

    const std::string address_string(address);
    const bool any_address = address_string.empty() || address_string == "*";
    const char* host = any_address ? nullptr : address_string.c_str();
    const std::string service = std::to_string(port);

    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags = AI_PASSIVE;

    addrinfo* addresses = nullptr;
    const int lookup_result = ::getaddrinfo(host, service.c_str(), &hints, &addresses);
    if (lookup_result != 0)
    {
#ifdef _WIN32
        throw std::runtime_error("getaddrinfo failed for listen address (error " +
                                 std::to_string(lookup_result) + ")");
#else
        throw std::runtime_error("getaddrinfo failed for listen address: " +
                                 std::string(::gai_strerror(lookup_result)));
#endif
    }

    NativeSocket listening = invalid_socket;
    int last_error = 0;
    for (addrinfo* address_info = addresses; address_info != nullptr;
         address_info = address_info->ai_next)
    {
        listening = ::socket(address_info->ai_family, address_info->ai_socktype,
                             address_info->ai_protocol);
        if (listening == invalid_socket)
        {
            last_error = last_socket_error();
            continue;
        }

        const int reuse = 1;
        (void)::setsockopt(listening, SOL_SOCKET, SO_REUSEADDR,
#ifdef _WIN32
                           reinterpret_cast<const char*>(&reuse),
#else
                           &reuse,
#endif
                           sizeof(reuse));

        if (::bind(listening, address_info->ai_addr,
                   static_cast<int>(address_info->ai_addrlen)) == 0 &&
            ::listen(listening, backlog) == 0)
            break;

        last_error = last_socket_error();
        close_native_socket(listening);
        listening = invalid_socket;
    }
    ::freeaddrinfo(addresses);

    if (listening == invalid_socket)
        throw SocketError("bind/listen", last_error);

    try
    {
        const std::uint16_t bound_port = query_local_port(listening);
        handle_.store(from_native(listening));
        local_port_.store(bound_port);
    }
    catch (...)
    {
        close_native_socket(listening);
        throw;
    }
}

TcpSocket TcpListener::accept()
{
    const NativeSocket listener = to_native(handle_.load());
    if (listener == invalid_socket)
        throw std::runtime_error("accept on a closed TCP listener");

    while (true)
    {
        NativeSocket client = ::accept(listener, nullptr, nullptr);
        if (client != invalid_socket)
        {
#ifndef _WIN32
#ifdef SO_NOSIGPIPE
            const int enabled = 1;
            (void)::setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled));
#endif
#endif
            return TcpSocket(from_native(client));
        }

        const int error = last_socket_error();
#ifdef _WIN32
        if (error == WSAEINTR)
            continue;
#else
        if (error == EINTR)
            continue;
#endif
        throw SocketError("accept", error);
    }
}

bool TcpListener::is_open() const noexcept
{
    return handle_.load() != static_cast<std::uintptr_t>(-1);
}

std::uint16_t TcpListener::local_port() const noexcept { return local_port_.load(); }

void TcpListener::close() noexcept
{
    const std::uintptr_t previous = handle_.exchange(static_cast<std::uintptr_t>(-1));
    const NativeSocket socket = to_native(previous);
    if (socket != invalid_socket)
    {
        shutdown_native_socket(socket);
        close_native_socket(socket);
    }
    local_port_.store(0);
}
} // namespace polylua::debugger::net
