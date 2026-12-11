#include "network/socket.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>
#include <thread>
#include <utility>

#ifdef _WIN32
// WSAPoll requires Windows Vista (0x0600) or newer; keep any newer toolchain default.
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace vaderis::net {
namespace {

#ifdef _WIN32
using SockLen = int;
inline SOCKET toNative(NativeSocket s) { return static_cast<SOCKET>(s); }
inline int lastError() { return WSAGetLastError(); }
inline bool isInterrupted(int) { return false; }
inline bool isTimeout(int error) { return error == WSAETIMEDOUT || error == WSAEWOULDBLOCK; }
inline int pollSockets(WSAPOLLFD* fds, ULONG count, int timeoutMs) { return WSAPoll(fds, count, timeoutMs); }
using PollFd = WSAPOLLFD;
#else
using SockLen = socklen_t;
inline int toNative(NativeSocket s) { return s; }
inline int lastError() { return errno; }
inline bool isInterrupted(int error) { return error == EINTR; }
inline bool isTimeout(int error) { return error == EAGAIN || error == EWOULDBLOCK; }
inline int pollSockets(pollfd* fds, nfds_t count, int timeoutMs) { return ::poll(fds, count, timeoutMs); }
using PollFd = pollfd;
#endif

#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

void closeNative(NativeSocket handle) noexcept {
#ifdef _WIN32
    ::closesocket(toNative(handle));
#else
    ::close(handle);
#endif
}

struct AddrInfoDeleter {
    void operator()(addrinfo* info) const noexcept { ::freeaddrinfo(info); }
};
using AddrInfoPtr = std::unique_ptr<addrinfo, AddrInfoDeleter>;

AddrInfoPtr resolve(const std::string& host, std::uint16_t port, bool passive) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    if (passive) {
        hints.ai_flags = AI_PASSIVE;
    }

    addrinfo* result = nullptr;
    const std::string service = std::to_string(port);
    const int status = ::getaddrinfo(host.empty() ? nullptr : host.c_str(), service.c_str(), &hints, &result);
    if (status != 0) {
#ifdef _WIN32
        throw NetworkError("cannot resolve '" + host + "': " + lastSocketErrorMessage());
#else
        throw NetworkError("cannot resolve '" + host + "': " + ::gai_strerror(status));
#endif
    }
    return AddrInfoPtr(result);
}

bool isLoopback(const sockaddr_storage& address) {
    if (address.ss_family == AF_INET) {
        const auto* v4 = reinterpret_cast<const sockaddr_in*>(&address);
        const std::uint32_t ip = ntohl(v4->sin_addr.s_addr);
        return (ip >> 24) == 127;
    }
    if (address.ss_family == AF_INET6) {
        const auto* v6 = reinterpret_cast<const sockaddr_in6*>(&address);
        const unsigned char* bytes = reinterpret_cast<const unsigned char*>(&v6->sin6_addr);
        static const unsigned char loopback[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
        if (std::memcmp(bytes, loopback, 16) == 0) {
            return true;
        }
        // IPv4-mapped address ::ffff:127.x.x.x
        static const unsigned char mappedPrefix[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
        return std::memcmp(bytes, mappedPrefix, 12) == 0 && bytes[12] == 127;
    }
    return false;
}

std::string formatAddress(const sockaddr_storage& address, SockLen length) {
    char host[NI_MAXHOST] = {};
    char service[NI_MAXSERV] = {};
    if (::getnameinfo(reinterpret_cast<const sockaddr*>(&address), length, host, sizeof(host), service,
                      sizeof(service), NI_NUMERICHOST | NI_NUMERICSERV) != 0) {
        return "unknown";
    }
    if (address.ss_family == AF_INET6) {
        return std::string("[") + host + "]:" + service;
    }
    return std::string(host) + ":" + service;
}

} // namespace

std::string lastSocketErrorMessage() {
#ifdef _WIN32
    const int code = WSAGetLastError();
    char* text = nullptr;
    const DWORD length = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
        static_cast<DWORD>(code), 0, reinterpret_cast<LPSTR>(&text), 0, nullptr);
    std::string message = length > 0 && text != nullptr ? std::string(text, length) : "unknown error";
    if (text != nullptr) {
        LocalFree(text);
    }
    while (!message.empty() && (message.back() == '\n' || message.back() == '\r' || message.back() == ' ')) {
        message.pop_back();
    }
    return message + " (code " + std::to_string(code) + ")";
#else
    const int code = errno;
    return std::string(std::strerror(code)) + " (errno " + std::to_string(code) + ")";
#endif
}

// ---------------------------------------------------------------------------
// NetworkRuntime
// ---------------------------------------------------------------------------

NetworkRuntime::NetworkRuntime() {
#ifdef _WIN32
    WSADATA data{};
    const int status = WSAStartup(MAKEWORD(2, 2), &data);
    if (status != 0) {
        throw NetworkError("WSAStartup failed with code " + std::to_string(status));
    }
#endif
}

NetworkRuntime::~NetworkRuntime() {
#ifdef _WIN32
    WSACleanup();
#endif
}

// ---------------------------------------------------------------------------
// Socket
// ---------------------------------------------------------------------------

Socket::~Socket() { close(); }

Socket::Socket(Socket&& other) noexcept : handle_(std::exchange(other.handle_, kInvalidSocket)) {}

Socket& Socket::operator=(Socket&& other) noexcept {
    if (this != &other) {
        close();
        handle_ = std::exchange(other.handle_, kInvalidSocket);
    }
    return *this;
}

void Socket::close() noexcept {
    if (valid()) {
        closeNative(handle_);
        handle_ = kInvalidSocket;
    }
}

void Socket::shutdownBoth() noexcept {
    if (valid()) {
#ifdef _WIN32
        ::shutdown(toNative(handle_), SD_BOTH);
#else
        ::shutdown(handle_, SHUT_RDWR);
#endif
    }
}

Socket::WaitResult Socket::waitReadable(std::chrono::milliseconds timeout) noexcept {
    PollFd descriptor{};
    descriptor.fd = toNative(handle_);
    descriptor.events = POLLIN;
    for (;;) {
        const int ready = pollSockets(&descriptor, 1, static_cast<int>(timeout.count()));
        if (ready > 0) {
            // POLLHUP/POLLERR also mean "recv() will not block": let it report the condition.
            return WaitResult::Readable;
        }
        if (ready == 0) {
            return WaitResult::TimedOut;
        }
        if (!isInterrupted(lastError())) {
            return WaitResult::Error;
        }
    }
}

IoResult Socket::receive(char* buffer, std::size_t capacity) noexcept {
    const int request = static_cast<int>(std::min<std::size_t>(capacity, static_cast<std::size_t>(std::numeric_limits<int>::max())));
    for (;;) {
#ifdef _WIN32
        const int received = ::recv(toNative(handle_), buffer, request, 0);
#else
        const auto received = ::recv(handle_, buffer, static_cast<std::size_t>(request), 0);
#endif
        if (received > 0) {
            return {IoResult::Status::Ok, static_cast<std::size_t>(received)};
        }
        if (received == 0) {
            return {IoResult::Status::Closed, 0};
        }
        const int error = lastError();
        if (isInterrupted(error)) {
            continue;
        }
        if (isTimeout(error)) {
            return {IoResult::Status::TimedOut, 0};
        }
        return {IoResult::Status::Error, 0};
    }
}

bool Socket::sendAll(std::string_view data) noexcept {
    std::size_t sent = 0;
    while (sent < data.size()) {
        const std::size_t chunk = std::min<std::size_t>(data.size() - sent, 1u << 30);
#ifdef _WIN32
        const int result = ::send(toNative(handle_), data.data() + sent, static_cast<int>(chunk), kSendFlags);
#else
        const auto result = ::send(handle_, data.data() + sent, chunk, kSendFlags);
#endif
        if (result < 0) {
            if (isInterrupted(lastError())) {
                continue;
            }
            return false;
        }
        if (result == 0) {
            return false;
        }
        sent += static_cast<std::size_t>(result);
    }
    return true;
}

void Socket::setNoDelay(bool enabled) noexcept {
    const int value = enabled ? 1 : 0;
    ::setsockopt(toNative(handle_), IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&value), sizeof(value));
}

void Socket::setReceiveTimeout(std::chrono::milliseconds timeout) noexcept {
#ifdef _WIN32
    const DWORD value = static_cast<DWORD>(timeout.count());
    ::setsockopt(toNative(handle_), SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&value), sizeof(value));
#else
    timeval value{};
    value.tv_sec = static_cast<decltype(value.tv_sec)>(timeout.count() / 1000);
    value.tv_usec = static_cast<decltype(value.tv_usec)>((timeout.count() % 1000) * 1000);
    ::setsockopt(handle_, SOL_SOCKET, SO_RCVTIMEO, &value, sizeof(value));
#endif
}

Socket Socket::connectTo(const std::string& host, std::uint16_t port) {
    const AddrInfoPtr addresses = resolve(host, port, false);
    std::string lastError = "no addresses";
    for (const addrinfo* info = addresses.get(); info != nullptr; info = info->ai_next) {
        Socket socket(static_cast<NativeSocket>(::socket(info->ai_family, info->ai_socktype, info->ai_protocol)));
        if (!socket.valid()) {
            lastError = lastSocketErrorMessage();
            continue;
        }
        if (::connect(toNative(socket.native()), info->ai_addr, static_cast<SockLen>(info->ai_addrlen)) == 0) {
            socket.setNoDelay(true);
            return socket;
        }
        lastError = lastSocketErrorMessage();
    }
    throw NetworkError("cannot connect to " + host + ":" + std::to_string(port) + ": " + lastError);
}

// ---------------------------------------------------------------------------
// TcpListener
// ---------------------------------------------------------------------------

TcpListener TcpListener::bindTo(const std::string& host, std::uint16_t port, int backlog) {
    const AddrInfoPtr addresses = resolve(host, port, true);
    std::string lastError = "no addresses";

    for (const addrinfo* info = addresses.get(); info != nullptr; info = info->ai_next) {
        Socket socket(static_cast<NativeSocket>(::socket(info->ai_family, info->ai_socktype, info->ai_protocol)));
        if (!socket.valid()) {
            lastError = lastSocketErrorMessage();
            continue;
        }

        const int one = 1;
#ifdef _WIN32
        // SO_REUSEADDR on Windows would allow another process to steal the port.
        ::setsockopt(toNative(socket.native()), SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                     reinterpret_cast<const char*>(&one), sizeof(one));
#else
        // Allows a quick restart while old connections linger in TIME_WAIT.
        ::setsockopt(socket.native(), SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#endif

        if (::bind(toNative(socket.native()), info->ai_addr, static_cast<SockLen>(info->ai_addrlen)) != 0) {
            lastError = lastSocketErrorMessage();
            continue;
        }
        if (::listen(toNative(socket.native()), backlog) != 0) {
            lastError = lastSocketErrorMessage();
            continue;
        }
        return TcpListener(std::move(socket));
    }

    throw NetworkError("cannot listen on " + host + ":" + std::to_string(port) + ": " + lastError);
}

std::optional<AcceptedConnection> TcpListener::accept(std::chrono::milliseconds timeout) {
    if (!socket_.valid()) {
        throw NetworkError("listener is closed");
    }

    PollFd descriptor{};
    descriptor.fd = toNative(socket_.native());
    descriptor.events = POLLIN;

    const int ready = pollSockets(&descriptor, 1, static_cast<int>(timeout.count()));
    if (ready == 0) {
        return std::nullopt;
    }
    if (ready < 0) {
        if (isInterrupted(lastError())) {
            return std::nullopt;
        }
        throw NetworkError("poll on listener failed: " + lastSocketErrorMessage());
    }

    sockaddr_storage address{};
    SockLen length = sizeof(address);
    const auto handle = ::accept(toNative(socket_.native()), reinterpret_cast<sockaddr*>(&address), &length);
    Socket client(static_cast<NativeSocket>(handle));
    if (!client.valid()) {
        // Transient failures (client reset before accept, fd exhaustion). Back
        // off briefly so a persistent condition does not become a busy loop.
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        return std::nullopt;
    }

    AcceptedConnection connection;
    connection.peerAddress = formatAddress(address, length);
    connection.peerIsLoopback = isLoopback(address);
    connection.socket = std::move(client);
    return connection;
}

std::uint16_t TcpListener::localPort() const {
    sockaddr_storage address{};
    SockLen length = sizeof(address);
    if (::getsockname(toNative(socket_.native()), reinterpret_cast<sockaddr*>(&address), &length) != 0) {
        throw NetworkError("getsockname failed: " + lastSocketErrorMessage());
    }
    if (address.ss_family == AF_INET6) {
        return ntohs(reinterpret_cast<const sockaddr_in6*>(&address)->sin6_port);
    }
    return ntohs(reinterpret_cast<const sockaddr_in*>(&address)->sin_port);
}

} // namespace vaderis::net
