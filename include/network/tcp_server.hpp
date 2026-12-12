#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "core/logger.hpp"
#include "core/stats.hpp"
#include "network/socket.hpp"

namespace vaderis::net {

struct PeerInfo {
    std::uint64_t id = 0;
    std::string address;
    bool loopback = false;
};

// Protocol-agnostic per-connection logic. The TCP server knows nothing about
// RESP or the database: it moves bytes between the socket and this interface.
class ConnectionHandler {
public:
    virtual ~ConnectionHandler() = default;

    // Called once after accept. May append a greeting/denial to `out`.
    // Return false to close the connection after `out` is sent.
    virtual bool onOpen(std::string& out) = 0;

    // Called with each chunk of received bytes. Appends replies to `out`.
    // Return false to close the connection after `out` is sent.
    virtual bool onData(const char* data, std::size_t size, std::string& out) = 0;
};

using HandlerFactory = std::function<std::unique_ptr<ConnectionHandler>(const PeerInfo&)>;

struct TcpServerOptions {
    std::string host = "127.0.0.1";
    std::uint16_t port = 6379;
    std::size_t maxClients = 256;
    std::chrono::seconds idleTimeout{0};       // 0 = none
    std::string rejectionMessage;              // sent to clients refused by maxClients
    std::size_t readBufferSize = 16 * 1024;
    std::chrono::milliseconds acceptPollInterval{100};
    std::chrono::milliseconds clientPollInterval{250};  // bounds shutdown latency per client
};

// Thread-per-connection TCP server.
//
// The accepting thread (the caller of serve()) owns the listener and a
// registry of client threads. Finished client threads are joined ("reaped")
// on every accept cycle. Client threads wait for data with poll() in short
// slices and check a stop flag between them; on stop every client socket is
// also shut down (immediate on POSIX) and all threads are joined.
class TcpServer {
public:
    TcpServer(TcpServerOptions options, HandlerFactory factory, Logger& logger, ServerStats& stats);
    ~TcpServer();

    TcpServer(const TcpServer&) = delete;
    TcpServer& operator=(const TcpServer&) = delete;

    // Binds the listening socket. Throws NetworkError.
    void listen();
    std::uint16_t boundPort() const noexcept { return boundPort_; }

    // Accepts clients until shouldStop() returns true, then disconnects every
    // client and joins all client threads before returning.
    void serve(const std::function<bool()>& shouldStop);

    std::size_t activeClients() const noexcept { return active_.load(); }

private:
    struct Client {
        PeerInfo peer;
        Socket socket;
        std::thread thread;
        std::atomic<bool> finished{false};
    };

    void runClient(Client& client, std::unique_ptr<ConnectionHandler> handler);
    void reapFinished();
    void disconnectAll();

    TcpServerOptions options_;
    HandlerFactory factory_;
    Logger& logger_;
    ServerStats& stats_;

    std::optional<TcpListener> listener_;
    std::uint16_t boundPort_ = 0;
    std::uint64_t nextClientId_ = 1;

    std::mutex clientsMutex_;
    std::list<std::unique_ptr<Client>> clients_;
    std::atomic<std::size_t> active_{0};
    std::atomic<bool> stopping_{false};
};

} // namespace vaderis::net
