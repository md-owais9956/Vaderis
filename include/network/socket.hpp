#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace vaderis::net {

// Native handle type without pulling <winsock2.h> into every translation unit.
// On Windows SOCKET is UINT_PTR and INVALID_SOCKET is ~0.
#ifdef _WIN32
using NativeSocket = std::uintptr_t;
inline constexpr NativeSocket kInvalidSocket = ~static_cast<NativeSocket>(0);
#else
using NativeSocket = int;
inline constexpr NativeSocket kInvalidSocket = -1;
#endif

class NetworkError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Text for the most recent socket error on this thread.
std::string lastSocketErrorMessage();

// RAII guard for process-wide socket initialisation (WSAStartup/WSACleanup on
// Windows, no-op on POSIX). Create one before using any other networking type.
class NetworkRuntime {
public:
    NetworkRuntime();
    ~NetworkRuntime();
    NetworkRuntime(const NetworkRuntime&) = delete;
    NetworkRuntime& operator=(const NetworkRuntime&) = delete;
};

struct IoResult {
    enum class Status { Ok, Closed, TimedOut, Error };
    Status status = Status::Error;
    std::size_t bytes = 0;
};

// Move-only owner of a socket handle. Closes the handle on destruction.
class Socket {
public:
    Socket() noexcept = default;
    explicit Socket(NativeSocket handle) noexcept : handle_(handle) {}
    ~Socket();

    Socket(Socket&& other) noexcept;
    Socket& operator=(Socket&& other) noexcept;
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;

    bool valid() const noexcept { return handle_ != kInvalidSocket; }
    NativeSocket native() const noexcept { return handle_; }

    void close() noexcept;

    // Disables further sends and receives. Safe to call from another thread
    // while this socket is blocked in receive(): it makes receive() return.
    void shutdownBoth() noexcept;

    enum class WaitResult { Readable, TimedOut, Error };
    // Waits until data (or EOF) can be read, up to `timeout`.
    WaitResult waitReadable(std::chrono::milliseconds timeout) noexcept;

    IoResult receive(char* buffer, std::size_t capacity) noexcept;
    bool sendAll(std::string_view data) noexcept;

    void setNoDelay(bool enabled) noexcept;
    void setReceiveTimeout(std::chrono::milliseconds timeout) noexcept;

    // Blocking client connect (used by the CLI, benchmark and tests).
    static Socket connectTo(const std::string& host, std::uint16_t port);

private:
    NativeSocket handle_ = kInvalidSocket;
};

struct AcceptedConnection {
    Socket socket;
    std::string peerAddress;  // "ip:port"
    bool peerIsLoopback = false;
};

// Listening TCP socket.
class TcpListener {
public:
    // Resolves host (IPv4 or IPv6 literal, or hostname) and binds. Throws NetworkError.
    static TcpListener bindTo(const std::string& host, std::uint16_t port, int backlog = 511);

    // Waits up to `timeout` for a connection. Returns nullopt on timeout.
    // Throws NetworkError only for unrecoverable listener failures.
    std::optional<AcceptedConnection> accept(std::chrono::milliseconds timeout);

    std::uint16_t localPort() const;
    void close() noexcept { socket_.close(); }

private:
    explicit TcpListener(Socket socket) : socket_(std::move(socket)) {}
    Socket socket_;
};

} // namespace vaderis::net
