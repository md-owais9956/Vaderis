#pragma once

#include <atomic>

#include "commands/command_context.hpp"
#include "core/config.hpp"
#include "core/logger.hpp"

namespace vaderis::server {

// Owns and wires every component for one server process:
// config -> snapshot load -> listener -> sweeper/auto-save -> serve -> graceful stop.
class Application {
public:
    Application(ServerConfig config, Logger& logger);

    // Runs until SIGINT/SIGTERM or the SHUTDOWN command. Returns the process exit code.
    int run();

    void requestStop(commands::ShutdownMode mode = commands::ShutdownMode::Default) noexcept;

private:
    void logSecurityWarnings() const;

    ServerConfig config_;
    Logger& logger_;
    std::atomic<bool> stopRequested_{false};
    std::atomic<commands::ShutdownMode> shutdownMode_{commands::ShutdownMode::Default};
};

} // namespace vaderis::server
