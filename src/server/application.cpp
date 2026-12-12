#include "server/application.hpp"

#include <memory>
#include <utility>

#include "commands/dispatcher.hpp"
#include "core/shutdown_signal.hpp"
#include "core/stats.hpp"
#include "database/database.hpp"
#include "database/expiration_sweeper.hpp"
#include "network/socket.hpp"
#include "network/tcp_server.hpp"
#include "persistence/snapshot_manager.hpp"
#include "server/resp_connection.hpp"

namespace vaderis::server {

Application::Application(ServerConfig config, Logger& logger) : config_(std::move(config)), logger_(logger) {}

void Application::requestStop(commands::ShutdownMode mode) noexcept {
    shutdownMode_.store(mode);
    stopRequested_.store(true);
}

void Application::logSecurityWarnings() const {
    if (isLoopbackAddress(config_.bind)) {
        return;
    }
    if (!config_.password.empty()) {
        logger_.info("listening on a non-loopback address with AUTH enabled. Traffic is not encrypted: "
                     "restrict access with a firewall or tunnel (see docs/DEPLOYMENT.md)");
    } else if (config_.protectedMode) {
        logger_.warn("listening on " + config_.bind + " without a password: protected mode will refuse "
                     "every non-loopback client. Set VADERIS_PASSWORD to allow remote clients.");
    } else {
        logger_.warn("SECURITY WARNING: listening on " + config_.bind +
                     " with no password and protected mode disabled. Anyone who can reach this port "
                     "can read, modify and delete all data.");
    }
}

int Application::run() {
    const net::NetworkRuntime networkRuntime;
    const ClockFn clock = wallClockMillis;

    ServerStats stats;
    Database database(config_.databases);

    std::unique_ptr<persistence::SnapshotManager> snapshots;
    if (config_.persistence) {
        persistence::SnapshotOptions options;
        options.path = config_.snapshotPath;
        options.autoSaveInterval = std::chrono::seconds(config_.saveIntervalSeconds);
        options.autoSaveMinChanges = config_.saveMinChanges;
        snapshots = std::make_unique<persistence::SnapshotManager>(database, options, logger_, clock);
        try {
            snapshots->loadFromDisk();
        } catch (const std::exception& error) {
            // Refuse to start: serving an empty database and later saving it
            // would overwrite the only copy of the data.
            logger_.error("cannot load snapshot '" + config_.snapshotPath + "': " + error.what());
            logger_.error("refusing to start. Move or repair the file, or set a different snapshot-path.");
            return 2;
        }
    } else {
        logger_.info("persistence disabled: data will be lost when the server stops");
    }

    commands::CommandEnvironment env{database, config_, stats, clock, snapshots.get(),
                                     [this](commands::ShutdownMode mode) { requestStop(mode); }};
    commands::Dispatcher dispatcher(env);

    net::TcpServerOptions serverOptions;
    serverOptions.host = config_.bind;
    serverOptions.port = config_.port;
    serverOptions.maxClients = config_.maxClients;
    serverOptions.idleTimeout = std::chrono::seconds(config_.idleTimeoutSeconds);
    serverOptions.rejectionMessage = "-ERR max number of clients reached\r\n";

    net::TcpServer server(
        serverOptions,
        [&](const net::PeerInfo& peer) -> std::unique_ptr<net::ConnectionHandler> {
            return std::make_unique<RespConnection>(dispatcher, env, peer, logger_);
        },
        logger_, stats);

    try {
        server.listen();
    } catch (const net::NetworkError& error) {
        logger_.error(error.what());
        return 1;
    }
    stats.tcpPort.store(server.boundPort());

    ExpirationSweeper sweeper(database, std::chrono::milliseconds(config_.expireSweepIntervalMs), clock);
    sweeper.start();
    if (snapshots) {
        snapshots->startAutoSave();
    }

    logSecurityWarnings();
    logger_.info(std::string("Vaderis ") + VADERIS_VERSION + " ready: listening on " + config_.bind + ":" +
                 std::to_string(server.boundPort()) + " (max-clients " + std::to_string(config_.maxClients) +
                 ", databases " + std::to_string(config_.databases) + ", AUTH " +
                 (config_.password.empty() ? "off" : "on") + ")");

    server.serve([this] { return stopRequested_.load() || ShutdownSignal::requested(); });

    logger_.info("shutting down: all clients disconnected");
    sweeper.stop();

    int exitCode = 0;
    if (snapshots) {
        snapshots->stopAutoSave();
        const commands::ShutdownMode mode = shutdownMode_.load();
        const bool save = mode == commands::ShutdownMode::Save ||
                          (mode == commands::ShutdownMode::Default && config_.saveOnShutdown);
        if (save) {
            if (!snapshots->save().ok) {
                logger_.error("final snapshot failed; the previous snapshot file was left unchanged");
                exitCode = 1;
            }
        }
    }

    logger_.info("Vaderis stopped");
    return exitCode;
}

} // namespace vaderis::server
