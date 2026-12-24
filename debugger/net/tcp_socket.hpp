#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace polylua::debugger::net
{
class SocketError final : public std::runtime_error
{
public:
    SocketError(std::string operation, int error_code);
    [[nodiscard]] int error_code() const noexcept;

private:
    int error_code_;
};

class TcpSocket final
{
public:
    TcpSocket() noexcept = default;
    ~TcpSocket();

    TcpSocket(const TcpSocket&) = delete;
    TcpSocket& operator=(const TcpSocket&) = delete;
    TcpSocket(TcpSocket&& other) noexcept;
    TcpSocket& operator=(TcpSocket&& other) noexcept;

    [[nodiscard]] static TcpSocket connect(std::string_view host, std::uint16_t port);

    [[nodiscard]] bool is_open() const noexcept;
    [[nodiscard]] std::uintptr_t native_handle() const noexcept;

    // Returns 0 when the peer has performed an orderly shutdown.
    [[nodiscard]] std::ptrdiff_t receive_some(char* destination, std::size_t capacity);
    void send_all(std::string_view data);
    void shutdown() noexcept;
    void close() noexcept;

private:
    explicit TcpSocket(std::uintptr_t handle) noexcept;
    std::atomic<std::uintptr_t> handle_{invalid_handle};

    static constexpr std::uintptr_t invalid_handle = static_cast<std::uintptr_t>(-1);
    friend class TcpListener;
};

class TcpListener final
{
public:
    TcpListener() noexcept = default;
    ~TcpListener();

    TcpListener(const TcpListener&) = delete;
    TcpListener& operator=(const TcpListener&) = delete;
    TcpListener(TcpListener&& other) noexcept;
    TcpListener& operator=(TcpListener&& other) noexcept;

    void listen(std::string_view address, std::uint16_t port, int backlog = 16);
    [[nodiscard]] TcpSocket accept();
    [[nodiscard]] bool is_open() const noexcept;
    [[nodiscard]] std::uint16_t local_port() const noexcept;
    void close() noexcept;

private:
    std::atomic<std::uintptr_t> handle_{static_cast<std::uintptr_t>(-1)};
    std::atomic<std::uint16_t> local_port_{0};
};
} // namespace polylua::debugger::net
