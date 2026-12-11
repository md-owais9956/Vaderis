#include "network/tcp_server.hpp"

#include <system_error>
#include <utility>
#include <vector>

namespace vaderis::net {

TcpServer::TcpServer(TcpServerOptions options, HandlerFactory factory, Logger& logger, ServerStats& stats)
    : options_(std::move(options)), factory_(std::move(factory)), logger_(logger), stats_(stats) {}

TcpServer::~TcpServer() {
    // serve() normally leaves no clients behind; this covers exceptional exits.
    disconnectAll();
}

void TcpServer::listen() {
    listener_.emplace(TcpListener::bindTo(options_.host, options_.port));
    boundPort_ = listener_->localPort();
}

void TcpServer::serve(const std::function<bool()>& shouldStop) {
    if (!listener_) {
        throw NetworkError("TcpServer::serve() called before listen()");
    }

    while (!shouldStop()) {
        reapFinished();

        std::optional<AcceptedConnection> accepted;
        try {
            accepted = listener_->accept(options_.acceptPollInterval);
        } catch (const NetworkError& error) {
            logger_.error(std::string("accept loop failed: ") + error.what());
            break;
        }
        if (!accepted) {
            continue;
        }

        ++stats_.totalConnections;

        if (active_.load() >= options_.maxClients) {
            ++stats_.rejectedConnections;
            logger_.warn("rejecting " + accepted->peerAddress + ": max-clients (" +
                         std::to_string(options_.maxClients) + ") reached");
            if (!options_.rejectionMessage.empty()) {
                accepted->socket.sendAll(options_.rejectionMessage);
            }
            continue;  // socket closes when `accepted` goes out of scope
        }

        auto client = std::make_unique<Client>();
        client->peer.id = nextClientId_++;
        client->peer.address = accepted->peerAddress;
        client->peer.loopback = accepted->peerIsLoopback;
        client->socket = std::move(accepted->socket);
        client->socket.setNoDelay(true);

        std::unique_ptr<ConnectionHandler> handler;
        try {
            handler = factory_(client->peer);
        } catch (const std::exception& error) {
            logger_.error(std::string("cannot create connection handler: ") + error.what());
            continue;
        }

        Client& ref = *client;
        ++active_;
        ++stats_.connectedClients;
        try {
            std::lock_guard<std::mutex> lock(clientsMutex_);
            clients_.push_back(std::move(client));
            ref.thread = std::thread(&TcpServer::runClient, this, std::ref(ref), std::move(handler));
        } catch (const std::system_error& error) {
            // Thread creation failed (resource exhaustion): drop this client.
            logger_.error(std::string("cannot start client thread: ") + error.what());
            --active_;
            --stats_.connectedClients;
            ref.finished.store(true);
        }
        logger_.debug("client " + std::to_string(ref.peer.id) + " connected from " + ref.peer.address);
    }

    listener_->close();
    disconnectAll();
}

void TcpServer::runClient(Client& client, std::unique_ptr<ConnectionHandler> handler) {
    std::vector<char> buffer(options_.readBufferSize);
    std::string out;

    try {
        bool keepOpen = handler->onOpen(out);
        if (!out.empty() && !client.socket.sendAll(out)) {
            keepOpen = false;
        }

        auto lastActivity = std::chrono::steady_clock::now();
        while (keepOpen && !stopping_.load()) {
            // Wait in short slices instead of blocking in recv(): on Windows a
            // recv() blocked in another thread is not reliably woken by
            // shutdown(), so the stop flag must be polled.
            const Socket::WaitResult wait = client.socket.waitReadable(options_.clientPollInterval);
            if (wait == Socket::WaitResult::Error) {
                break;
            }
            if (wait == Socket::WaitResult::TimedOut) {
                if (options_.idleTimeout.count() > 0 &&
                    std::chrono::steady_clock::now() - lastActivity >= options_.idleTimeout) {
                    logger_.debug("client " + std::to_string(client.peer.id) + " idle timeout");
                    break;
                }
                continue;
            }

            const IoResult result = client.socket.receive(buffer.data(), buffer.size());
            if (result.status != IoResult::Status::Ok) {
                break;
            }
            lastActivity = std::chrono::steady_clock::now();

            out.clear();
            keepOpen = handler->onData(buffer.data(), result.bytes, out);
            if (!out.empty() && !client.socket.sendAll(out)) {
                break;
            }
            // Do not let one large reply pin memory for the rest of the connection.
            if (out.capacity() > 1024 * 1024) {
                std::string().swap(out);
            }
        }
    } catch (const std::exception& error) {
        logger_.error("client " + std::to_string(client.peer.id) + " failed: " + error.what());
    }

    // Send FIN now so the peer sees EOF promptly; the handle itself is closed
    // by the accepting thread after this thread has been joined.
    client.socket.shutdownBoth();
    --stats_.connectedClients;
    --active_;
    logger_.debug("client " + std::to_string(client.peer.id) + " disconnected");
    client.finished.store(true);
}

void TcpServer::reapFinished() {
    std::list<std::unique_ptr<Client>> finished;
    {
        std::lock_guard<std::mutex> lock(clientsMutex_);
        for (auto it = clients_.begin(); it != clients_.end();) {
            if ((*it)->finished.load()) {
                finished.push_back(std::move(*it));
                it = clients_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (auto& client : finished) {
        if (client->thread.joinable()) {
            client->thread.join();
        }
    }
}

void TcpServer::disconnectAll() {
    stopping_.store(true);
    std::list<std::unique_ptr<Client>> all;
    {
        std::lock_guard<std::mutex> lock(clientsMutex_);
        for (auto& client : clients_) {
            client->socket.shutdownBoth();
        }
        all.swap(clients_);
    }
    for (auto& client : all) {
        if (client->thread.joinable()) {
            client->thread.join();
        }
    }
}

} // namespace vaderis::net
