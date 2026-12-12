#pragma once

#include <string>
#include <vector>

#include "commands/dispatcher.hpp"
#include "commands/session.hpp"
#include "core/logger.hpp"
#include "network/tcp_server.hpp"
#include "protocol/resp_parser.hpp"

namespace vaderis::server {

// Joins the network layer to the command layer for one client: bytes in ->
// RespParser -> Dispatcher -> RESP bytes out. Handles pipelining (several
// commands per read) and commands split across reads.
class RespConnection final : public net::ConnectionHandler {
public:
    RespConnection(commands::Dispatcher& dispatcher, commands::CommandEnvironment& env,
                   const net::PeerInfo& peer, Logger& logger);

    bool onOpen(std::string& out) override;
    bool onData(const char* data, std::size_t size, std::string& out) override;

    // Protected mode: without a password only loopback clients are accepted.
    static bool deniedByProtectedMode(const ServerConfig& config, bool peerIsLoopback);

private:
    commands::Dispatcher& dispatcher_;
    commands::CommandEnvironment& env_;
    Logger& logger_;
    bool peerIsLoopback_;
    protocol::RespParser parser_;
    commands::Session session_;
    std::vector<std::string> args_;
};

} // namespace vaderis::server
