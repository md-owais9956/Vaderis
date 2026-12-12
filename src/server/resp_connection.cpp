#include "server/resp_connection.hpp"

namespace vaderis::server {
namespace {

protocol::ParserLimits limitsFrom(const ServerConfig& config) {
    protocol::ParserLimits limits;
    limits.maxBulkBytes = config.maxBulkBytes;
    limits.maxRequestBytes = config.maxRequestBytes;
    return limits;
}

} // namespace

RespConnection::RespConnection(commands::Dispatcher& dispatcher, commands::CommandEnvironment& env,
                               const net::PeerInfo& peer, Logger& logger)
    : dispatcher_(dispatcher),
      env_(env),
      logger_(logger),
      peerIsLoopback_(peer.loopback),
      parser_(limitsFrom(env.config)) {
    session_.clientId = peer.id;
    session_.peerAddress = peer.address;
    session_.authenticated = env.config.password.empty();
}

bool RespConnection::deniedByProtectedMode(const ServerConfig& config, bool peerIsLoopback) {
    return config.protectedMode && config.password.empty() && !peerIsLoopback;
}

bool RespConnection::onOpen(std::string& out) {
    if (deniedByProtectedMode(env_.config, peerIsLoopback_)) {
        logger_.warn("protected mode: refused non-loopback client " + session_.peerAddress);
        out.append(
            "-DENIED Vaderis is running in protected mode because no password is set. "
            "Set VADERIS_PASSWORD, or disable protected-mode only on a trusted private network.\r\n");
        return false;
    }
    return true;
}

bool RespConnection::onData(const char* data, std::size_t size, std::string& out) {
    parser_.feed(data, size);

    for (;;) {
        switch (parser_.next(args_)) {
        case protocol::ParseStatus::Incomplete:
            return true;

        case protocol::ParseStatus::Error:
            // After a framing error the byte stream cannot be resynchronised,
            // so reply once and close (same policy as Redis).
            ++env_.stats.protocolErrors;
            logger_.debug("client " + session_.peerAddress + ": " + parser_.errorMessage());
            protocol::RespWriter(out).error("ERR " + parser_.errorMessage());
            return false;

        case protocol::ParseStatus::Complete:
            dispatcher_.execute(session_, args_, out);
            if (session_.closeAfterReply) {
                return false;
            }
            break;
        }
    }
}

} // namespace vaderis::server
